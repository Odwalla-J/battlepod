/* bcenc.h: pictures as block-compressed textures - BC1 (DXT1) for opaque ones, BC3 (DXT5) for the rest -
 * with their mip chains, in DDS files. Ultimate's HD pictures (d3d11\textures) take 4 bytes a texel on the
 * card as 32-bit BGRA: on a 1 GB card a map's pictures alone filled it (the pods' R5 430, 24 December 2026).
 * BC1 takes half a byte, BC3 one, and the card samples them as they are.
 *
 * The pictures are compressed ahead of time (texbc.exe, tools/texbc.c: d3d11\textures -> d3d11\textures-bc),
 * since the game makes its textures as it goes and an encoder at that moment would stutter; the shim reads
 * the DDS when there is one (r11tex.c). Header only, no state: included by both.
 *
 * Texels are 0xAARRGGBB words (BGRA bytes), as WIC's 32bppBGRA gives them. The encoder fits each 4x4 block's
 * colours along their principal axis, then refines the two end colours by least squares for the indices
 * chosen, keeping whichever of the two fits is closer; alpha (BC3) is the block's own range in eight steps. */
#ifndef BCENC_H
#define BCENC_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/* ------------------------------------------------ one block */

static inline int bc_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline uint16_t bc_565(float r, float g, float b)
{
	int R = bc_clamp((int)(r * 31.0f / 255.0f + 0.5f), 0, 31);
	int G = bc_clamp((int)(g * 63.0f / 255.0f + 0.5f), 0, 63);
	int B = bc_clamp((int)(b * 31.0f / 255.0f + 0.5f), 0, 31);
	return (uint16_t)((R << 11) | (G << 5) | B);
}

static inline void bc_565_rgb(uint16_t c, int rgb[3])
{
	int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
	rgb[0] = (r << 3) | (r >> 2);
	rgb[1] = (g << 2) | (g >> 4);
	rgb[2] = (b << 3) | (b >> 2);
}

/* The four colours two end colours give (four-colour mode: c0 > c1), and the best index for each texel;
 * the total squared error. */
static int bc_pick(const int px[16][3], uint16_t c0, uint16_t c1, uint32_t *idx)
{
	int pal[4][3], k, i, err = 0;
	bc_565_rgb(c0, pal[0]);
	bc_565_rgb(c1, pal[1]);
	for (k = 0; k < 3; k++) {
		pal[2][k] = (2 * pal[0][k] + pal[1][k] + 1) / 3;
		pal[3][k] = (pal[0][k] + 2 * pal[1][k] + 1) / 3;
	}
	*idx = 0;
	for (i = 0; i < 16; i++) {
		int best = 0, be = 1 << 30, j;
		for (j = 0; j < 4; j++) {
			int dr = px[i][0] - pal[j][0], dg = px[i][1] - pal[j][1], db = px[i][2] - pal[j][2];
			int e = dr * dr + dg * dg + db * db;
			if (e < be) { be = e; best = j; }
		}
		*idx |= (uint32_t)best << (2 * i);
		err += be;
	}
	return err;
}

/* End colours put in order for four-colour mode (c0 > c1), the indices turned to match. */
static void bc_order(uint16_t *c0, uint16_t *c1, uint32_t *idx)
{
	if (*c0 < *c1) {
		uint16_t t = *c0; *c0 = *c1; *c1 = t;
		*idx ^= 0x55555555u;	/* 0<->1, 2<->3 */
	} else if (*c0 == *c1) {
		*idx = 0;		/* one colour: every texel its first */
	}
}

/* The colour half of a block (BC1, and BC3's colours): 8 bytes. */
static void bc_color_block(const uint32_t *blk, uint8_t out[8])
{
	int px[16][3], i, k, it;
	float mean[3] = {0, 0, 0}, cov[6] = {0, 0, 0, 0, 0, 0}, axis[3], lo = 1e30f, hi = -1e30f;
	uint16_t c0, c1, r0, r1;
	uint32_t idx, ridx;
	int err, rerr;

	for (i = 0; i < 16; i++) {
		px[i][0] = (blk[i] >> 16) & 255;
		px[i][1] = (blk[i] >> 8) & 255;
		px[i][2] = blk[i] & 255;
		for (k = 0; k < 3; k++) mean[k] += px[i][k];
	}
	for (k = 0; k < 3; k++) mean[k] /= 16.0f;
	for (i = 0; i < 16; i++) {
		float d0 = px[i][0] - mean[0], d1 = px[i][1] - mean[1], d2 = px[i][2] - mean[2];
		cov[0] += d0 * d0; cov[1] += d0 * d1; cov[2] += d0 * d2;
		cov[3] += d1 * d1; cov[4] += d1 * d2; cov[5] += d2 * d2;
	}
	/* the principal axis, by power iteration from the colours' widest spread */
	axis[0] = cov[0]; axis[1] = cov[3]; axis[2] = cov[5];
	if (axis[0] + axis[1] + axis[2] < 1e-3f) { axis[0] = axis[1] = axis[2] = 1; }
	for (it = 0; it < 6; it++) {
		float a0 = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
		float a1 = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
		float a2 = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
		float m = a0 * a0 + a1 * a1 + a2 * a2;
		if (m < 1e-12f) break;
		m = 1.0f / sqrtf(m);
		axis[0] = a0 * m; axis[1] = a1 * m; axis[2] = a2 * m;
	}
	for (i = 0; i < 16; i++) {
		float t = (px[i][0] - mean[0]) * axis[0] + (px[i][1] - mean[1]) * axis[1] + (px[i][2] - mean[2]) * axis[2];
		if (t < lo) lo = t;
		if (t > hi) hi = t;
	}
	c0 = bc_565(mean[0] + axis[0] * hi, mean[1] + axis[1] * hi, mean[2] + axis[2] * hi);
	c1 = bc_565(mean[0] + axis[0] * lo, mean[1] + axis[1] * lo, mean[2] + axis[2] * lo);
	if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
	err = bc_pick(px, c0, c1, &idx);

	/* least squares for the end colours, given the indices; twice */
	r0 = c0; r1 = c1; ridx = idx;
	for (it = 0; it < 2 && c0 != c1; it++) {
		static const float w0[4] = {1, 0, 2.0f / 3, 1.0f / 3};
		float aa = 0, bb = 0, ab = 0, ax[3] = {0, 0, 0}, bx[3] = {0, 0, 0}, det, e0[3], e1[3];
		uint32_t ni;
		int ne;
		for (i = 0; i < 16; i++) {
			float a = w0[(ridx >> (2 * i)) & 3], b = 1 - a;
			aa += a * a; bb += b * b; ab += a * b;
			for (k = 0; k < 3; k++) { ax[k] += a * px[i][k]; bx[k] += b * px[i][k]; }
		}
		det = aa * bb - ab * ab;
		if (det < 1e-6f) break;
		for (k = 0; k < 3; k++) {
			e0[k] = (ax[k] * bb - bx[k] * ab) / det;
			e1[k] = (bx[k] * aa - ax[k] * ab) / det;
		}
		r0 = bc_565(e0[0], e0[1], e0[2]);
		r1 = bc_565(e1[0], e1[1], e1[2]);
		if (r0 < r1) { uint16_t t = r0; r0 = r1; r1 = t; }
		ne = bc_pick(px, r0, r1, &ni);
		if (r0 == r1) break;
		rerr = ne;
		if (rerr < err) { c0 = r0; c1 = r1; idx = ni; err = rerr; }
		ridx = ni;
	}
	bc_order(&c0, &c1, &idx);
	out[0] = c0 & 255; out[1] = c0 >> 8;
	out[2] = c1 & 255; out[3] = c1 >> 8;
	out[4] = idx & 255; out[5] = (idx >> 8) & 255; out[6] = (idx >> 16) & 255; out[7] = idx >> 24;
}

/* BC3's alpha half: the block's highest and lowest alpha, six steps between (eight-step mode). 8 bytes. */
static void bc_alpha_block(const uint32_t *blk, uint8_t out[8])
{
	int a[16], lo = 255, hi = 0, i, pal[8], k;
	uint64_t bits = 0;
	for (i = 0; i < 16; i++) {
		a[i] = blk[i] >> 24;
		if (a[i] < lo) lo = a[i];
		if (a[i] > hi) hi = a[i];
	}
	out[0] = (uint8_t)hi;
	out[1] = (uint8_t)lo;
	if (hi == lo) { memset(out + 2, 0, 6); return; }
	pal[0] = hi; pal[1] = lo;
	for (k = 1; k < 7; k++) pal[k + 1] = ((7 - k) * hi + k * lo + 3) / 7;
	for (i = 0; i < 16; i++) {
		int best = 0, be = 1 << 30;
		for (k = 0; k < 8; k++) {
			int e = abs(a[i] - pal[k]);
			if (e < be) { be = e; best = k; }
		}
		bits |= (uint64_t)best << (3 * i);
	}
	for (k = 0; k < 6; k++) out[2 + k] = (uint8_t)(bits >> (8 * k));
}

/* ------------------------------------------------ one level, and the mip chain */

/* A level's 4x4 blocks (edges repeated where a level is smaller than a block): BC1 8 bytes a block, BC3 16. */
static void bc_level(const uint32_t *px, unsigned w, unsigned h, int bc3, uint8_t *out)
{
	unsigned bx, by, x, y;
	uint32_t blk[16];
	for (by = 0; by < (h + 3) / 4; by++)
		for (bx = 0; bx < (w + 3) / 4; bx++) {
			for (y = 0; y < 4; y++)
				for (x = 0; x < 4; x++) {
					unsigned sx = bx * 4 + x, sy = by * 4 + y;
					if (sx >= w) sx = w - 1;
					if (sy >= h) sy = h - 1;
					blk[y * 4 + x] = px[(size_t)sy * w + sx];
				}
			if (bc3) { bc_alpha_block(blk, out); out += 8; }
			bc_color_block(blk, out);
			out += 8;
		}
}

static inline size_t bc_level_bytes(unsigned w, unsigned h, int bc3)
{
	return (size_t)((w + 3) / 4) * ((h + 3) / 4) * (bc3 ? 16 : 8);
}

static inline unsigned bc_levels(unsigned w, unsigned h)
{
	unsigned n = 1, s = w > h ? w : h;
	while (s > 1) { s >>= 1; n++; }
	return n;
}

/* The next level down: each texel the average of the 2x2 above it (as GenerateMips does, without gamma). */
static uint32_t *bc_halve(const uint32_t *px, unsigned w, unsigned h, unsigned *nw, unsigned *nh)
{
	unsigned W = w > 1 ? w / 2 : 1, H = h > 1 ? h / 2 : 1, x, y;
	uint32_t *o = malloc((size_t)W * H * 4);
	if (!o) return NULL;
	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++) {
			unsigned x0 = w > 1 ? 2 * x : 0, x1 = w > 1 ? 2 * x + 1 : 0, y0 = h > 1 ? 2 * y : 0, y1 = h > 1 ? 2 * y + 1 : 0;
			uint32_t p[4] = {px[(size_t)y0 * w + x0], px[(size_t)y0 * w + x1], px[(size_t)y1 * w + x0], px[(size_t)y1 * w + x1]};
			uint32_t v = 0;
			int s;
			for (s = 0; s < 32; s += 8)
				v |= (uint32_t)((((p[0] >> s) & 255) + ((p[1] >> s) & 255) + ((p[2] >> s) & 255) + ((p[3] >> s) & 255) + 2) / 4) << s;
			o[(size_t)y * W + x] = v;
		}
	*nw = W; *nh = H;
	return o;
}

/* Every texel opaque: BC1 does; else BC3. */
static int bc_needs_alpha(const uint32_t *px, unsigned w, unsigned h)
{
	size_t i, n = (size_t)w * h;
	for (i = 0; i < n; i++)
		if ((px[i] >> 24) != 255) return 1;
	return 0;
}

/* ------------------------------------------------ DDS files */

#define BC_DDS_HEADER 128

/* A picture as a DDS file: BC1 if opaque, BC3 if not, every mip level. 0 if written. */
__attribute__((unused)) static int bc_write_dds(const char *path, const uint32_t *px, unsigned w, unsigned h)
{
	uint32_t hd[32];
	unsigned levels = bc_levels(w, h), lv, cw = w, ch = h;
	int bc3 = bc_needs_alpha(px, w, h), rc = 0;
	const uint32_t *cur = px;
	uint32_t *own = NULL;
	uint8_t *buf;
	FILE *f;

	buf = malloc(bc_level_bytes(w, h, bc3));
	if (!buf) return -1;
	if (!(f = fopen(path, "wb"))) { free(buf); return -1; }
	memset(hd, 0, sizeof hd);
	hd[0] = 0x20534444;		/* "DDS " */
	hd[1] = 124;
	hd[2] = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000;	/* caps height width pixelformat mipmapcount linearsize */
	hd[3] = h;
	hd[4] = w;
	hd[5] = (uint32_t)bc_level_bytes(w, h, bc3);
	hd[7] = levels;
	hd[19] = 32;			/* the pixel format: its size, */
	hd[20] = 0x4;			/* a FourCC, */
	hd[21] = bc3 ? 0x35545844 : 0x31545844;	/* "DXT5" / "DXT1" */
	hd[27] = 0x1000 | 0x400000 | 0x8;	/* texture, mipmap, complex */
	if (fwrite(hd, 4, 32, f) != 32) rc = -1;
	for (lv = 0; lv < levels && !rc; lv++) {
		size_t n = bc_level_bytes(cw, ch, bc3);
		bc_level(cur, cw, ch, bc3, buf);
		if (fwrite(buf, 1, n, f) != n) rc = -1;
		if (lv + 1 < levels) {
			unsigned nw, nh;
			uint32_t *next = bc_halve(cur, cw, ch, &nw, &nh);
			free(own);
			own = next;
			if (!next) { rc = -1; break; }
			cur = next; cw = nw; ch = nh;
		}
	}
	free(own);
	free(buf);
	if (fclose(f)) rc = -1;
	if (rc) remove(path);
	return rc;
}

/* A DDS file as made by bc_write_dds: its size, levels and kind, and the blocks (malloc'd: header included,
 * data from BC_DDS_HEADER). NULL if it is not one. */
static uint8_t *bc_read_dds(const char *path, unsigned *w, unsigned *h, unsigned *levels, int *bc3, size_t *len)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b = NULL;
	long n;
	uint32_t hd[32];
	size_t need = 0;
	unsigned lv, cw, ch;

	if (!f) return NULL;
	if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < BC_DDS_HEADER || fseek(f, 0, SEEK_SET) || !(b = malloc((size_t)n))
	    || fread(b, 1, (size_t)n, f) != (size_t)n) {
		fclose(f); free(b); return NULL;
	}
	fclose(f);
	memcpy(hd, b, sizeof hd);
	if (hd[0] != 0x20534444 || hd[1] != 124 || !(hd[20] & 0x4) || (hd[21] != 0x31545844 && hd[21] != 0x35545844)) {
		free(b); return NULL;
	}
	*w = hd[4]; *h = hd[3]; *levels = hd[7] ? hd[7] : 1; *bc3 = hd[21] == 0x35545844;
	if (!*w || !*h || *w > 16384 || *h > 16384 || *levels > 15) { free(b); return NULL; }
	for (lv = 0, cw = *w, ch = *h; lv < *levels; lv++) {
		need += bc_level_bytes(cw, ch, *bc3);
		cw = cw > 1 ? cw / 2 : 1;
		ch = ch > 1 ? ch / 2 : 1;
	}
	if ((size_t)n < BC_DDS_HEADER + need) { free(b); return NULL; }
	*len = (size_t)n;
	return b;
}

#endif

/* The game's own GDI text (included by ddraw.c): MW4 writes some displays' text - the radar's pre-match
 * 'Mech readout among them - with ExtTextOutA, into DCs of its own (memory DCs over DIB sections) or of
 * DirectDraw surfaces (GetDC), and copies it with BitBlt/StretchBlt. Its imports from GDI32 are hooked here.
 *
 * [probe] text = 1: each call logged (the first 400): the DC (a memory DC's bitmap, or a surface's), where,
 * the string, its colours, background mode and font - to find what the radar's readout writes, and how. */

typedef BOOL (WINAPI *ExtTextOutA_t)(HDC, int, int, UINT, const RECT *, LPCSTR, UINT, const INT *);
typedef BOOL (WINAPI *BitBlt_t)(HDC, int, int, int, int, HDC, int, int, DWORD);
typedef BOOL (WINAPI *StretchBlt_t)(HDC, int, int, int, int, HDC, int, int, int, int, DWORD);
static ExtTextOutA_t o_ExtTextOutA;
static BitBlt_t o_BitBlt;
static StretchBlt_t o_StretchBlt;
static int g_gt_probe, g_gt_logged;

/* A DirectDraw surface's DC, as GetDC gave it (the radar probe's h_GetDC records them) */
static struct { HDC dc; void *s; } g_gt_sdc[32];
static int g_gt_nsdc;

static void gt_surface_dc(void *s, HDC dc)
{
	int i;
	for (i = 0; i < g_gt_nsdc; i++) if (g_gt_sdc[i].dc == dc || g_gt_sdc[i].s == s) { g_gt_sdc[i].dc = dc; g_gt_sdc[i].s = s; return; }
	if (g_gt_nsdc < 32) { g_gt_sdc[g_gt_nsdc].dc = dc; g_gt_sdc[g_gt_nsdc].s = s; g_gt_nsdc++; }
}

static void gt_dc(HDC dc, char *out, size_t n)
{
	int i;
	BITMAP b;
	HGDIOBJ bm;
	for (i = 0; i < g_gt_nsdc; i++)
		if (g_gt_sdc[i].dc == dc) { snprintf(out, n, "surface %p", g_gt_sdc[i].s); return; }
	if (GetObjectType(dc) == OBJ_MEMDC && (bm = GetCurrentObject(dc, OBJ_BITMAP)) && GetObjectA(bm, sizeof b, &b))
		snprintf(out, n, "mem %p %ldx%ld/%d", (void *)dc, b.bmWidth, b.bmHeight, b.bmBitsPixel);
	else
		snprintf(out, n, "dc %p type %lu", (void *)dc, (unsigned long)GetObjectType(dc));
}

/* ---- HD text ([d3d11] radar_text = N, default 4; 0: off - with the D3D11 renderer or its radar on).
 * The game's text is drawn from glyph atlases it makes at start: each character written with ExtTextOutA
 * into a 32-bit memory DC (Arial 15, 16 bold, 20 bold, 30), then made a texture (ARGB 4444). Each glyph
 * is recorded here (where, which character, which font). When the renderer first reads a texture of an
 * atlas's size, the atlas is drawn again here at 1x and compared with it: a match is that atlas. It is
 * then drawn N times the size, smooth, and turned into the texture's colours by the table the match gave
 * (how the game turned a glyph's brightness into colour and alpha) - the same texture, N times sharper;
 * the game's texture coordinates are fractions, so the larger one lines up as it is. */

#define GT_ATLAS 24
#define GT_GLYPHS 192
struct gt_glyph { short x, y; char c[4]; unsigned char n, font; };
struct gt_atlas {
	HGDIOBJ bm; int w, h, ng;
	struct gt_glyph g[GT_GLYPHS];
	BYTE *lo, *hi;				/* drawn again at 1x and at the scale: made when first matched, kept */
};
static struct gt_atlas g_gt_at[GT_ATLAS];
static int g_gt_nat, g_gt_next;		/* (full: the oldest made again - the game makes its atlases again with each device) */
static LOGFONTA g_gt_font[16];
static int g_gt_nfont;
static int g_gt_hd;			/* the scale (0: off) */

static void gt_record(HDC dc, int x, int y, LPCSTR s, UINT c)
{
	HGDIOBJ bm = GetCurrentObject(dc, OBJ_BITMAP);
	BITMAP b;
	LOGFONTA lf;
	struct gt_atlas *a = NULL;
	struct gt_glyph *g;
	int i, f;
	if (!bm || !GetObjectA(bm, sizeof b, &b) || b.bmBitsPixel != 32 || b.bmWidth > 1024 || b.bmHeight > 1024) return;
	memset(&lf, 0, sizeof lf);
	if (!GetObjectA(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf)) return;
	for (i = g_gt_nat - 1; i >= 0; i--)
		if (g_gt_at[i].bm == bm && g_gt_at[i].w == b.bmWidth && g_gt_at[i].h == b.bmHeight) { a = &g_gt_at[i]; break; }
	if (a && a->ng && a->g[0].x == x && a->g[0].y == y) a = NULL;	/* the first glyph's place again: a new atlas in the same bitmap */
	if (!a) {
		if (g_gt_nat < GT_ATLAS) a = &g_gt_at[g_gt_nat++];
		else { a = &g_gt_at[g_gt_next]; g_gt_next = (g_gt_next + 1) % GT_ATLAS; }
		free(a->lo); free(a->hi);
		memset(a, 0, sizeof *a);
		a->bm = bm; a->w = b.bmWidth; a->h = b.bmHeight;
	}
	if (a->ng == GT_GLYPHS) return;
	free(a->lo); free(a->hi); a->lo = a->hi = NULL;
	for (f = 0; f < g_gt_nfont && memcmp(&g_gt_font[f], &lf, sizeof lf); f++) ;
	if (f == g_gt_nfont) { if (f == 16) return; g_gt_font[g_gt_nfont++] = lf; }	/* (the game's four, over and over) */
	g = &a->g[a->ng++];
	g->x = (short)x; g->y = (short)y; g->n = (unsigned char)c; g->font = (unsigned char)f;
	memcpy(g->c, s, c);
}

/* The atlas drawn at scale k: each glyph's brightness (0..255), w*k x h*k, top down. NULL: no memory. */
static BYTE *gt_draw(const struct gt_atlas *a, int k)
{
	int W = a->w * k, H = a->h * k, i, f;
	BITMAPINFO bi;
	void *bits = NULL;
	HDC dc;
	HBITMAP bm;
	HGDIOBJ old;
	HFONT fonts[16] = { 0 };
	BYTE *out;
	memset(&bi, 0, sizeof bi);
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
	bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
	if (!(dc = CreateCompatibleDC(NULL))) return NULL;
	if (!(bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0)) || !bits) { DeleteDC(dc); return NULL; }
	old = SelectObject(dc, bm);
	memset(bits, 0, (size_t)W * H * 4);
	SetTextColor(dc, RGB(255, 255, 255));
	SetBkMode(dc, TRANSPARENT);
	SetTextAlign(dc, TA_LEFT | TA_TOP);
	for (i = 0; i < a->ng; i++) {
		const struct gt_glyph *g = &a->g[i];
		RECT clip;
		int j, right = a->w, bottom = a->h;
		if (!fonts[g->font]) {
			LOGFONTA lf = g_gt_font[g->font];
			lf.lfHeight *= k; lf.lfWidth *= k;
			lf.lfQuality = k > 1 ? ANTIALIASED_QUALITY : lf.lfQuality;
			fonts[g->font] = CreateFontIndirectA(&lf);
		}
		SelectObject(dc, fonts[g->font]);
		for (j = 0; j < a->ng; j++) {	/* its cell: to the next glyph along its row, and down to the next row */
			const struct gt_glyph *h = &a->g[j];
			if (h->y == g->y && h->x > g->x && h->x < right) right = h->x;
			if (h->y > g->y && h->y < bottom) bottom = h->y;
		}
		SetRect(&clip, g->x * k, g->y * k, right * k, bottom * k);
		ExtTextOutA(dc, g->x * k, g->y * k, ETO_CLIPPED, &clip, g->c, g->n, NULL);
	}
	GdiFlush();
	out = malloc((size_t)W * H);
	if (out)
		for (i = 0; i < W * H; i++) {
			const BYTE *p = (const BYTE *)bits + i * 4;
			out[i] = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
		}
	SelectObject(dc, old);
	DeleteObject(bm);
	DeleteDC(dc);
	for (f = 0; f < 16; f++) if (fonts[f]) DeleteObject(fonts[f]);
	return out;
}

/* A texture the renderer has just read (its pixels BGRA, the top level): one of the atlases? Then it is
 * made N times sharper, in its place (t->t, t->srv). 1: done. */
static int gt_atlas_hd(struct r11_tex *t, const uint32_t *px)
{
	int i, best = -1, besti = -1;
	static int told;
	if (g_gt_hd < 2 || !t->am || !px) return 0;
	if (!told++) {
		say("text: %d glyph atlases recorded, %d fonts", g_gt_nat, g_gt_nfont);
		for (i = 0; i < g_gt_nat; i++) say("text:   atlas %d: %dx%d, %d glyphs", i, g_gt_at[i].w, g_gt_at[i].h, g_gt_at[i].ng);
	}
	for (i = 0; i < g_gt_nat; i++) {
		struct gt_atlas *a = &g_gt_at[i];
		BYTE *lo, *hi;
		double sum[256][4];
		int cnt[256], n = a->w * a->h, on = 0, bad = 0, j, k, S = g_gt_hd;
		uint32_t lut[256];
		uint32_t *big;
		D3D11_TEXTURE2D_DESC td;
		D3D11_SHADER_RESOURCE_VIEW_DESC sv;
		HRESULT hr;
		if (a->w != (int)t->w || a->h != (int)t->h || a->ng < 8) continue;
		if (!a->lo && !(a->lo = gt_draw(a, 1))) continue;
		lo = a->lo;
		for (j = 0; j < n; j++) {	/* the same glyphs? (on: bright in ours, opaque in theirs) */
			int ours = lo[j] >= 128, theirs = (px[j] >> 24) >= 128;
			on += ours || theirs;
			bad += ours != theirs;
		}
		if (on >= 100 && (best < 0 || bad * 1000 / on < best)) { best = bad * 1000 / on; besti = i; }
		if (on < 100 || bad * 4 > on) continue;	/* (the right one: ~10% - the edges, alpha in 4 bits; a wrong one ~90%) */
		/* how the game coloured a glyph: brightness -> its texel, averaged, the gaps filled in between */
		memset(sum, 0, sizeof sum); memset(cnt, 0, sizeof cnt);
		for (j = 0; j < n; j++) {
			uint32_t p = px[j];
			for (k = 0; k < 4; k++) sum[lo[j]][k] += (p >> (8 * k)) & 255;
			cnt[lo[j]]++;
		}
		{
			int last = -1;
			for (j = 0; j < 256; j++) {
				if (!cnt[j]) continue;
				lut[j] = 0;
				for (k = 0; k < 4; k++) lut[j] |= (uint32_t)(sum[j][k] / cnt[j] + 0.5) << (8 * k);
				if (last >= 0 && j - last > 1) {
					int m;
					for (m = last + 1; m < j; m++) {
						uint32_t v = 0;
						for (k = 0; k < 4; k++) {
							double x0 = (lut[last] >> (8 * k)) & 255, x1 = (lut[j] >> (8 * k)) & 255;
							v |= (uint32_t)(x0 + (x1 - x0) * (m - last) / (j - last) + 0.5) << (8 * k);
						}
						lut[m] = v;
					}
				}
				if (last < 0) for (k = 0; k < j; k++) lut[k] = lut[j];
				last = j;
			}
			if (last < 0) continue;
			for (j = last + 1; j < 256; j++) lut[j] = lut[last];
		}
		if (!a->hi && !(a->hi = gt_draw(a, S))) continue;
		hi = a->hi;
		if (!(big = malloc((size_t)a->w * S * a->h * S * 4))) continue;
		for (j = 0; j < a->w * S * a->h * S; j++) big[j] = lut[hi[j]];
		memset(&td, 0, sizeof td);
		td.Width = a->w * S; td.Height = a->h * S; td.MipLevels = 0; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		r11_tex_free(t);
		hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &t->t);
		memset(&sv, 0, sizeof sv);
		sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = (UINT)-1;
		if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->t, &sv, &t->srv);
		if (SUCCEEDED(hr)) {
			ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)t->t, 0, NULL, big, a->w * S * 4, 0);
			ID3D11DeviceContext_GenerateMips(R.ctx, t->srv);
		}
		free(big);
		if (FAILED(hr)) { r11_tex_free(t); say("text: an HD atlas not made (%08lX)", (unsigned long)hr); return 0; }
		{
			static int nd;
			if (nd++ < 12) say("text: atlas %dx%d (%d glyphs, %s %ld) drawn %dx (%d of %d pixels differed)", a->w, a->h, a->ng,
		    g_gt_font[a->g[0].font].lfFaceName, g_gt_font[a->g[0].font].lfHeight, S, bad, on);
		}
		return 1;
	}
	if (best >= 0) {
		static void *seen[24];
		static int ns;
		int q;
		for (q = 0; q < ns && seen[q] != t->s; q++) ;
		if (q == ns && ns < 4) { seen[ns++] = t->s; say("text: texture %p %lux%lu: no atlas (the nearest, %d, %d.%d%% of its pixels differ)", (void *)t->s, t->w, t->h, besti, best / 10, best % 10); }
	}
	return 0;
}

static BOOL WINAPI i_ExtTextOutA(HDC dc, int x, int y, UINT opt, const RECT *r, LPCSTR s, UINT c, const INT *dx)
{
	if (g_gt_hd && s && c >= 1 && c <= 4 && !dx && GetObjectType(dc) == OBJ_MEMDC && GetTextAlign(dc) == 0)
		gt_record(dc, x, y, s, c);
	if (g_gt_probe && g_gt_logged < 400) {
		LOGFONTA lf;
		char d[64];
		memset(&lf, 0, sizeof lf);
		GetObjectA(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf);
		gt_dc(dc, d, sizeof d);
		g_gt_logged++;
		say("text: %s at %d,%d opts %X rect %ld,%ld-%ld,%ld \"%.*s\" colour %06lX bk %s %06lX align %X font \"%s\" h %ld w %ld q %d dx %s",
		    d, x, y, opt, r ? r->left : -1, r ? r->top : -1, r ? r->right : -1, r ? r->bottom : -1, (int)(c < 80 ? c : 80), s ? s : "",
		    (unsigned long)GetTextColor(dc), GetBkMode(dc) == OPAQUE ? "opaque" : "clear", (unsigned long)GetBkColor(dc),
		    GetTextAlign(dc), lf.lfFaceName, lf.lfHeight, lf.lfWeight, lf.lfQuality, dx ? "yes" : "no");
	}
	return o_ExtTextOutA(dc, x, y, opt, r, s, c, dx);
}

static BOOL WINAPI i_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop)
{
	if (g_gt_probe && g_gt_logged < 400) {
		char a[64], b[64];
		gt_dc(d, a, sizeof a); gt_dc(s, b, sizeof b);
		g_gt_logged++;
		say("text: BitBlt into %s [%d,%d %dx%d] from %s [%d,%d] rop %08lX", a, x, y, w, h, b, sx, sy, (unsigned long)rop);
	}
	return o_BitBlt(d, x, y, w, h, s, sx, sy, rop);
}

static BOOL WINAPI i_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop)
{
	if (g_gt_probe && g_gt_logged < 400) {
		char a[64], b[64];
		gt_dc(d, a, sizeof a); gt_dc(s, b, sizeof b);
		g_gt_logged++;
		say("text: StretchBlt into %s [%d,%d %dx%d] from %s [%d,%d %dx%d] rop %08lX", a, x, y, w, h, b, sx, sy, sw, sh, (unsigned long)rop);
	}
	return o_StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
}

static void gdi_text_install(void)
{
	g_gt_probe = cfg_int("probe", "text", 0);
	if (cfg_int("d3d11", "enable", 0) || cfg_int("d3d11", "radar", 0)) {
		g_gt_hd = cfg_int("d3d11", "radar_text", 4);
		if (g_gt_hd < 2 || g_gt_hd > 8) g_gt_hd = 0;
	}
	if (!g_gt_probe && !g_gt_hd) return;
	iat_hook("GDI32.dll", "ExtTextOutA", i_ExtTextOutA, (void **)&o_ExtTextOutA);
	iat_hook("GDI32.dll", "BitBlt", i_BitBlt, (void **)&o_BitBlt);
	iat_hook("GDI32.dll", "StretchBlt", i_StretchBlt, (void **)&o_StretchBlt);
	say("text: the game's GDI text watched (%s)", g_gt_hd ? "its glyph atlases drawn again sharper: [d3d11] radar_text" : "[probe] text");
}

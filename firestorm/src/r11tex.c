/* r11tex.c: the game's textures out as pictures, and pictures in their place.
 *
 * Included by r11.c. A texture is named by what it holds: a 64-bit FNV-1a
 * hash of its top level as read (0xAARRGGBB) and its size, e.g.
 * 3f2a...c1_256x256. With [d3d11] texture_dump = 1 every texture the main
 * view uses is saved once as d3d11\dump\<name>.png in the game's folder.
 * A picture d3d11\textures\<name>.png (or .jpg, .bmp, .tif - anything
 * Windows Imaging Component reads) is drawn instead of that texture, at its
 * own size, mipmapped on the card: draw over a dumped picture, at any size,
 * and save it under the textures folder. The folder is read once, when the
 * main view's device is made.
 *
 * A picture compressed ahead of time - d3d11\textures-bc\<name>.dds, BC1 or BC3
 * with its mip levels (texbc.exe, bcenc.h) - is drawn instead of the picture
 * itself: a sixth of the card's memory, and no decoding or mipmapping as the
 * game loads ([d3d11] textures_bc names the folder; empty: pictures only). */

#include <wincodec.h>
#include "bcenc.h"

static IWICImagingFactory *g_wic;

static int r11_wic(void)
{
	HRESULT hr;
	if (g_wic) return 1;
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);	/* S_FALSE or RPC_E_CHANGED_MODE: COM is there already */
	hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&g_wic);
	if (FAILED(hr)) {
		say("d3d11: no Windows Imaging Component (%08lX): no texture pictures", (unsigned long)hr);
		g_wic = NULL;
		return 0;
	}
	return 1;
}

static void r11_tex_name(char *out, size_t n, const uint32_t *px, DWORD w, DWORD h)
{
	uint64_t x = 1469598103934665603ULL;
	const uint8_t *b = (const uint8_t *)px;
	size_t i, len = (size_t)w * h * 4;
	for (i = 0; i < len; i++) { x ^= b[i]; x *= 1099511628211ULL; }
	snprintf(out, n, "%08lx%08lx_%lux%lu", (unsigned long)(x >> 32), (unsigned long)(x & 0xFFFFFFFF),
		 (unsigned long)w, (unsigned long)h);
}

/* ------------------------------------------------ the pictures there are */

#define R11_PICS 32768	/* (9,054 on 5 December: the list had stopped at 8,192) */
static struct { char name[48]; char ext[8]; } g_pics[R11_PICS];
static int g_npics, g_pics_read;
static char g_picdir[MAX_PATH], g_bcdir[MAX_PATH];

static int r11_pic_cmp(const void *a, const void *b)
{
	return _stricmp((const char *)a, (const char *)b);	/* (the name is the struct's first member) */
}

static void r11_pics_read(void)
{
	char pat[MAX_PATH], dir[MAX_PATH];
	WIN32_FIND_DATAA f;
	HANDLE h;

	g_pics_read = 1;
	cfg_str("d3d11", "textures_bc", "d3d11\\textures-bc", dir, sizeof dir);
	if (!dir[0]) g_bcdir[0] = 0;
	else if (dir[1] == ':') snprintf(g_bcdir, sizeof g_bcdir, "%s\\", dir);
	else snprintf(g_bcdir, sizeof g_bcdir, "%s%s\\", g_dir, dir);
	cfg_str("d3d11", "textures", "d3d11\\textures", dir, sizeof dir);
	if (dir[0] && dir[1] == ':') snprintf(g_picdir, sizeof g_picdir, "%s\\", dir);
	else snprintf(g_picdir, sizeof g_picdir, "%s%s\\", g_dir, dir);
	snprintf(pat, sizeof pat, "%s*.*", g_picdir);
	h = FindFirstFileA(pat, &f);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		const char *dot = strrchr(f.cFileName, '.');
		size_t nl;
		if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !dot || g_npics == R11_PICS) continue;
		nl = (size_t)(dot - f.cFileName);
		if (nl >= sizeof g_pics[0].name || strlen(dot) >= sizeof g_pics[0].ext) continue;
		memcpy(g_pics[g_npics].name, f.cFileName, nl);
		g_pics[g_npics].name[nl] = 0;
		strcpy(g_pics[g_npics].ext, dot);
		g_npics++;
	} while (FindNextFileA(h, &f));
	FindClose(h);
	qsort(g_pics, g_npics, sizeof g_pics[0], r11_pic_cmp);	/* looked up by halves: thousands of them */
	say("d3d11: %d texture pictures in %s", g_npics, g_picdir);
}

static int r11_pic_for(const char *name, char *path, size_t n)
{
	int lo = 0, hi;
	if (!g_pics_read) r11_pics_read();
	hi = g_npics - 1;
	while (lo <= hi) {
		int i = (lo + hi) / 2, c = _stricmp(g_pics[i].name, name);
		if (!c) {
			snprintf(path, n, "%s%s%s", g_picdir, g_pics[i].name, g_pics[i].ext);
			return 1;
		}
		if (c < 0) lo = i + 1; else hi = i - 1;
	}
	return 0;
}

/* ------------------------------------------------ reading and writing */

/* A picture as 32-bit BGRA, malloc'd; NULL if it cannot be read. */
static uint32_t *r11_pic_load(const char *path, UINT *w, UINT *h)
{
	IWICBitmapDecoder *dec = NULL;
	IWICBitmapFrameDecode *fr = NULL;
	IWICFormatConverter *cv = NULL;
	uint32_t *px = NULL;
	WCHAR wp[MAX_PATH];
	HRESULT hr;

	if (!r11_wic()) return NULL;
	MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH);
	hr = IWICImagingFactory_CreateDecoderFromFilename(g_wic, wp, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
	if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(dec, 0, &fr);
	if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(g_wic, &cv);
	if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppBGRA,
							       WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom);
	if (SUCCEEDED(hr)) hr = IWICFormatConverter_GetSize(cv, w, h);
	if (SUCCEEDED(hr) && *w && *h && *w <= 16384 && *h <= 16384 && (px = malloc((size_t)*w * *h * 4))) {
		hr = IWICFormatConverter_CopyPixels(cv, NULL, *w * 4, *w * *h * 4, (BYTE *)px);
		if (FAILED(hr)) { free(px); px = NULL; }
	}
	if (cv) IWICFormatConverter_Release(cv);
	if (fr) IWICBitmapFrameDecode_Release(fr);
	if (dec) IWICBitmapDecoder_Release(dec);
	if (!px) say("d3d11: %s could not be read (%08lX)", path, (unsigned long)hr);
	return px;
}

static void r11_pic_save(const char *path, const uint32_t *px, UINT w, UINT h)
{
	IWICStream *st = NULL;
	IWICBitmapEncoder *enc = NULL;
	IWICBitmapFrameEncode *fr = NULL;
	IPropertyBag2 *props = NULL;
	WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
	WCHAR wp[MAX_PATH];
	HRESULT hr;

	if (!r11_wic()) return;
	MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH);
	hr = IWICImagingFactory_CreateStream(g_wic, &st);
	if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromFilename(st, wp, GENERIC_WRITE);
	if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateEncoder(g_wic, &GUID_ContainerFormatPng, NULL, &enc);
	if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache);
	if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(enc, &fr, &props);
	if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(fr, props);
	if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetSize(fr, w, h);
	if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetPixelFormat(fr, &fmt);
	if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_WritePixels(fr, h, w * 4, w * h * 4, (BYTE *)px);
	if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(fr);
	if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(enc);
	if (props) IPropertyBag2_Release(props);
	if (fr) IWICBitmapFrameEncode_Release(fr);
	if (enc) IWICBitmapEncoder_Release(enc);
	if (st) IWICStream_Release(st);
	if (FAILED(hr)) say("d3d11: %s not written (%08lX)", path, (unsigned long)hr);
}

/* Save a texture once under the dump folder. */
static void r11_tex_dump(const char *name, const uint32_t *px, DWORD w, DWORD h)
{
	static int on = -1;
	char path[MAX_PATH];
	if (on < 0) {
		on = cfg_int("d3d11", "texture_dump", 0);
		if (on) {
			snprintf(path, sizeof path, "%sd3d11", g_dir);
			CreateDirectoryA(path, NULL);
			snprintf(path, sizeof path, "%sd3d11\\dump", g_dir);
			CreateDirectoryA(path, NULL);
			say("d3d11: textures are saved in %s", path);
		}
	}
	if (!on) return;
	snprintf(path, sizeof path, "%sd3d11\\dump\\%s.png", g_dir, name);
	if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
	r11_pic_save(path, px, w, h);
}

/* Small pictures, kept on the card once made: the game rewrites some textures over and over with a few
 * contents (an effect's frames: 64x64 fire, smoke), and each would be read from disk again (Grassland:
 * 1,164 reads in 150 s, a stutter in every explosion). Up to 256x256, 1024 of them (256 MB at most). */
#define R11_PIC_CACHE 1024
static struct { char name[40]; ID3D11Texture2D *t; ID3D11ShaderResourceView *srv; } g_pic_cache[R11_PIC_CACHE];
static int g_npic_cache;

/* The picture's compressed copy (d3d11\textures-bc\<name>.dds) as the texture: its blocks and levels as
 * they are, made once and never changed. 1 if made. */
static int r11_tex_from_dds(struct r11_tex *t, const char *name, char *path, size_t n)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_SUBRESOURCE_DATA init[15];
	unsigned w, h, levels, lv, cw, ch;
	int bc3;
	size_t len, off = BC_DDS_HEADER;
	uint8_t *b;
	HRESULT hr;

	if (!g_bcdir[0]) return 0;
	snprintf(path, n, "%s%s.dds", g_bcdir, name);
	if (!(b = bc_read_dds(path, &w, &h, &levels, &bc3, &len))) return 0;
	for (lv = 0, cw = w, ch = h; lv < levels; lv++) {
		init[lv].pSysMem = b + off;
		init[lv].SysMemPitch = ((cw + 3) / 4) * (bc3 ? 16 : 8);
		init[lv].SysMemSlicePitch = 0;
		off += bc_level_bytes(cw, ch, bc3);
		cw = cw > 1 ? cw / 2 : 1;
		ch = ch > 1 ? ch / 2 : 1;
	}
	memset(&td, 0, sizeof td);
	td.Width = w;
	td.Height = h;
	td.MipLevels = levels;
	td.ArraySize = 1;
	td.Format = bc3 ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_BC1_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	r11_tex_free(t);
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, init, &t->t);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->t, NULL, &t->srv);
	free(b);
	if (FAILED(hr)) {
		say("d3d11: %s: no %s texture of %ux%u (%08lX) - the picture instead", path, bc3 ? "BC3" : "BC1", w, h, (unsigned long)hr);
		r11_tex_free(t);
		return 0;
	}
	R.hd_made++;
	R.hd_bc++;
	R.hd_mb += (len - BC_DDS_HEADER) / 1048576.0;
	say("d3d11: texture %s (%lux%lu) drawn as %s, %ux%u %s", name, (unsigned long)t->w, (unsigned long)t->h, path, w, h,
	    bc3 ? "BC3" : "BC1");
	return 1;
}

/* A picture in a texture's place: its compressed copy if there is one (above), else a texture of its size
 * with every mipmap level, made on the card. 1 if it took the texture's place. */
static int r11_tex_replace(struct r11_tex *t, const char *name)
{
	char path[MAX_PATH];
	D3D11_TEXTURE2D_DESC td;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	uint32_t *px;
	UINT w, h;
	HRESULT hr;
	int k;

	for (k = 0; k < g_npic_cache; k++)
		if (!strcmp(g_pic_cache[k].name, name)) {	/* made before: the same again */
			r11_tex_free(t);
			t->t = g_pic_cache[k].t; ID3D11Texture2D_AddRef(t->t);
			t->srv = g_pic_cache[k].srv; ID3D11ShaderResourceView_AddRef(t->srv);
			return 1;
		}
	if (!r11_pic_for(name, path, sizeof path)) return 0;
	if (r11_tex_from_dds(t, name, path, sizeof path)) goto made;
	r11_pic_for(name, path, sizeof path);		/* (the path again: the DDS's was tried in it) */
	if (!(px = r11_pic_load(path, &w, &h))) return 0;
	memset(&td, 0, sizeof td);
	td.Width = w;
	td.Height = h;
	td.MipLevels = 0;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	r11_tex_free(t);
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &t->t);
	memset(&sv, 0, sizeof sv);
	sv.Format = td.Format;
	sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	sv.Texture2D.MipLevels = (UINT)-1;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->t, &sv, &t->srv);
	if (SUCCEEDED(hr)) {
		ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)t->t, 0, NULL, px, w * 4, 0);
		ID3D11DeviceContext_GenerateMips(R.ctx, t->srv);
		R.hd_made++;
		R.hd_mb += w * h * 4 * 4.0 / 3 / 1048576.0;
		say("d3d11: texture %s (%lux%lu) drawn as %s, %ux%u", name, (unsigned long)t->w, (unsigned long)t->h, path, w, h);
	} else {
		say("d3d11: %s: no texture of %ux%u (%08lX)", path, w, h, (unsigned long)hr);
		r11_tex_free(t);
	}
	free(px);
	if (!t->srv) return 0;
made:
	{	/* small ones kept: the effects that rewrite a texture with a few contents would read them again */
		D3D11_TEXTURE2D_DESC d;
		ID3D11Texture2D_GetDesc(t->t, &d);
		if (d.Width * d.Height <= 256 * 256 && g_npic_cache < R11_PIC_CACHE && strlen(name) < sizeof g_pic_cache[0].name) {
			strcpy(g_pic_cache[g_npic_cache].name, name);
			g_pic_cache[g_npic_cache].t = t->t; ID3D11Texture2D_AddRef(t->t);
			g_pic_cache[g_npic_cache].srv = t->srv; ID3D11ShaderResourceView_AddRef(t->srv);
			g_npic_cache++;
		}
	}
	return 1;
}

/* The ground's detail ([d3d11] ground_detail): the materials' grain from d3d11\detail (tools\detail_prep.py),
 * one texture array, mipmapped on the card; detail.txt lists them in order, each with its average colour. */
static void r11_detail_init(void)
{
	char dir[MAX_PATH], path[MAX_PATH], line[256], file[64];
	D3D11_TEXTURE2D_DESC td;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	uint32_t *px[8];
	UINT w = 0, h = 0, pw, ph;
	float rgb[3];
	int n = 0, k;
	FILE *f;
	HRESULT hr;

	R.det_n = 0;
	if (!R.det_strength) return;
	cfg_str("d3d11", "ground_detail_dir", "d3d11\\detail", path, sizeof path);
	if (path[0] && path[1] == ':') snprintf(dir, sizeof dir, "%s\\", path);
	else snprintf(dir, sizeof dir, "%s%s\\", g_dir, path);
	snprintf(path, sizeof path, "%sdetail.txt", dir);
	if (!(f = fopen(path, "r"))) { say("d3d11: no ground detail (%s not found)", path); return; }
	while (n < 8 && fgets(line, sizeof line, f)) {
		if (sscanf(line, "%63s %f %f %f", file, &rgb[0], &rgb[1], &rgb[2]) != 4) continue;
		snprintf(path, sizeof path, "%s%s", dir, file);
		if (!(px[n] = r11_pic_load(path, &pw, &ph))) { say("d3d11: ground detail: %s unreadable", path); continue; }
		if (n && (pw != w || ph != h)) { say("d3d11: ground detail: %s is %ux%u, not %ux%u", path, pw, ph, w, h); free(px[n]); continue; }
		w = pw; h = ph;
		R.det_ref[n][0] = rgb[0]; R.det_ref[n][1] = rgb[1]; R.det_ref[n][2] = rgb[2]; R.det_ref[n][3] = 1;
		n++;
	}
	fclose(f);
	if (!n) return;
	memset(&td, 0, sizeof td);
	td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = n;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.det_tex);
	if (SUCCEEDED(hr)) {
		UINT mips = 1, s = w > h ? w : h;
		while (s > 1) { s >>= 1; mips++; }
		memset(&sv, 0, sizeof sv);
		sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
		sv.Texture2DArray.MipLevels = (UINT)-1; sv.Texture2DArray.ArraySize = n;
		hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.det_tex, &sv, &R.det_srv);
		if (SUCCEEDED(hr)) {
			for (k = 0; k < n; k++)
				ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)R.det_tex, k * mips, NULL, px[k], w * 4, 0);
			ID3D11DeviceContext_GenerateMips(R.ctx, R.det_srv);
			R.det_n = n;
			say("d3d11: ground detail: %d materials of %ux%u from %s, strength %.2f, out to %.0f m, %.1f and %.1f m tiles",
			    n, w, h, dir, R.det_strength, R.det_fade, R.det_size, R.det_size * 2.5f);
		}
	}
	if (FAILED(hr)) say("d3d11: no ground detail texture (%08lX)", (unsigned long)hr);
	for (k = 0; k < n; k++) free(px[k]);
}

/* The water's ripples ([d3d11] water_ripples, default d3d11\water\ocean.bin): mw4hook's FFT ocean - a 72-byte
 * header ("MW4O", 1; per cascade: metres a tile, seconds a loop, frames, texels a side; ...) then the waves'
 * cascade (frames x n x n x RGBA16F displacement) and the ripples' (frames x n x n x RG8 slopes). The
 * ripples' frames go into one texture array, mipmapped on the card. */
static void r11_ripples_init(void)
{
	char path[MAX_PATH], p[MAX_PATH];
	unsigned char hdr[72];
	float h[16];
	FILE *f;
	BYTE *px = NULL;
	long skip;
	int n, frames, k;
	D3D11_TEXTURE2D_DESC td;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	HRESULT hr;

	R.wr_strength = cfg_int("d3d11", "water_ripples", 100) / 100.0f;
	if (R.wr_strength <= 0) return;
	cfg_str("d3d11", "water_ripples_file", "d3d11\\water\\ocean.bin", p, sizeof p);
	if (p[0] && p[1] == ':') snprintf(path, sizeof path, "%s", p);
	else snprintf(path, sizeof path, "%s%s", g_dir, p);
	if (!(f = fopen(path, "rb"))) { say("d3d11: water: no ripples (%s not found)", path); return; }
	if (fread(hdr, 1, 72, f) != 72 || memcmp(hdr, "MW4O", 4)) { fclose(f); say("d3d11: water: %s is not an MW4O ocean", path); return; }
	memcpy(h, hdr + 8, sizeof h);
	n = (int)h[11]; frames = (int)h[10];
	skip = (long)h[2] * (long)h[3] * (long)h[3] * 8;	/* the waves' cascade: not used (our water is the game's, flat) */
	if (n < 16 || n > 1024 || frames < 1 || frames > 512 || h[8] <= 0 || h[9] <= 0 || skip <= 0 || fseek(f, 72 + skip, SEEK_SET)
	    || !(px = malloc((size_t)frames * n * n * 2)) || fread(px, (size_t)n * n * 2, frames, f) != (size_t)frames) {
		fclose(f); free(px); say("d3d11: water: %s unreadable", path); return;
	}
	fclose(f);
	memset(&td, 0, sizeof td);
	td.Width = td.Height = n; td.MipLevels = 0; td.ArraySize = frames;
	td.Format = DXGI_FORMAT_R8G8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.wr_tex);
	memset(&sv, 0, sizeof sv);
	sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	sv.Texture2DArray.MipLevels = (UINT)-1; sv.Texture2DArray.ArraySize = frames;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.wr_tex, &sv, &R.wr_srv);
	if (SUCCEEDED(hr)) {
		UINT mips = 1, s = n;
		while (s > 1) { s >>= 1; mips++; }
		for (k = 0; k < frames; k++)
			ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)R.wr_tex, k * mips, NULL, px + (size_t)k * n * n * 2, n * 2, 0);
		ID3D11DeviceContext_GenerateMips(R.ctx, R.wr_srv);
		R.wr_tile = h[8]; R.wr_period = h[9]; R.wr_frames = frames;
		R.wr_strength *= h[12] > 0 && h[12] < 4 ? h[12] : 0.33f;	/* its slopes' scale */
		say("d3d11: water: ripples from %s: %d frames of %dx%d over %.0f m, a %.0f s loop", path, frames, n, n, h[8], h[9]);
	} else say("d3d11: water: no ripples texture (%08lX)", (unsigned long)hr);
	free(px);
}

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
 * main view's device is made. */

#include <wincodec.h>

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

#define R11_PICS 8192
static struct { char name[48]; char ext[8]; } g_pics[R11_PICS];
static int g_npics, g_pics_read;
static char g_picdir[MAX_PATH];

static void r11_pics_read(void)
{
	char pat[MAX_PATH], dir[MAX_PATH];
	WIN32_FIND_DATAA f;
	HANDLE h;

	g_pics_read = 1;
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
	say("d3d11: %d texture pictures in %s", g_npics, g_picdir);
}

static int r11_pic_for(const char *name, char *path, size_t n)
{
	int i;
	if (!g_pics_read) r11_pics_read();
	for (i = 0; i < g_npics; i++)
		if (!_stricmp(g_pics[i].name, name)) {
			snprintf(path, n, "%s%s%s", g_picdir, g_pics[i].name, g_pics[i].ext);
			return 1;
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

/* A picture in a texture's place: a texture of its size with every mipmap
 * level, made on the card. 1 if it took the texture's place. */
static int r11_tex_replace(struct r11_tex *t, const char *name)
{
	char path[MAX_PATH];
	D3D11_TEXTURE2D_DESC td;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	uint32_t *px;
	UINT w, h;
	HRESULT hr;

	if (!r11_pic_for(name, path, sizeof path)) return 0;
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
		say("d3d11: texture %s (%lux%lu) drawn as %s, %ux%u", name, (unsigned long)t->w, (unsigned long)t->h, path, w, h);
	} else {
		say("d3d11: %s: no texture of %ux%u (%08lX)", path, w, h, (unsigned long)hr);
		r11_tex_free(t);
	}
	free(px);
	return t->srv != NULL;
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
			    n, w, h, dir, R.det_strength, R.det_fade, R.det_size, R.det_size * 2.7f);
		}
	}
	if (FAILED(hr)) say("d3d11: no ground detail texture (%08lX)", (unsigned long)hr);
	for (k = 0; k < n; k++) free(px[k]);
}

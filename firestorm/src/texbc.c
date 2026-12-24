/* texbc.exe: Ultimate's HD pictures compressed for the card ahead of time (bcenc.h).
 *
 *   texbc <pictures folder> <out folder> [threads]      e.g. texbc d3d11\textures d3d11\textures-bc
 *
 * Each picture (anything Windows Imaging Component reads: the pack's .png and .jpg) becomes <name>.dds
 * in the out folder: BC1 if every texel is opaque, else BC3, with every mip level. A DDS already newer
 * than its picture is left; one that no longer has a picture is left too (the shim only looks one up by a
 * picture's name). The shim draws the DDS in the picture's place when [d3d11] textures_bc has it. */
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <stdio.h>
#include "bcenc.h"

static char g_in[MAX_PATH], g_out[MAX_PATH];
static char (*g_names)[MAX_PATH];
static int g_n;
static volatile LONG g_next, g_done, g_made, g_bc1, g_bc3, g_failed, g_kept;
static volatile LONG64 g_bytes_in, g_bytes_out;

static uint32_t *load(IWICImagingFactory *wic, const char *path, UINT *w, UINT *h)
{
	IWICBitmapDecoder *dec = NULL;
	IWICBitmapFrameDecode *fr = NULL;
	IWICFormatConverter *cv = NULL;
	uint32_t *px = NULL;
	WCHAR wp[MAX_PATH];
	HRESULT hr;
	MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH);
	hr = IWICImagingFactory_CreateDecoderFromFilename(wic, wp, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
	if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(dec, 0, &fr);
	if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(wic, &cv);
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
	return px;
}

static ULONGLONG mtime(const char *p)
{
	WIN32_FILE_ATTRIBUTE_DATA a;
	if (!GetFileAttributesExA(p, GetFileExInfoStandard, &a)) return 0;
	return ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

static DWORD WINAPI worker(LPVOID arg)
{
	IWICImagingFactory *wic = NULL;
	char src[MAX_PATH], dst[MAX_PATH], base[MAX_PATH];
	(void)arg;
	CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic))) {
		fprintf(stderr, "no Windows Imaging Component\n");
		return 1;
	}
	for (;;) {
		LONG i = InterlockedIncrement(&g_next) - 1;
		char *dot;
		uint32_t *px;
		UINT w, h;
		if (i >= g_n) break;
		snprintf(src, sizeof src, "%s\\%s", g_in, g_names[i]);
		snprintf(base, sizeof base, "%s", g_names[i]);
		if ((dot = strrchr(base, '.'))) *dot = 0;
		snprintf(dst, sizeof dst, "%s\\%s.dds", g_out, base);
		if (mtime(dst) && mtime(dst) >= mtime(src)) { InterlockedIncrement(&g_kept); goto next; }
		if (!(px = load(wic, src, &w, &h))) {
			fprintf(stderr, "%s: not readable\n", src);
			InterlockedIncrement(&g_failed);
			goto next;
		}
		if (bc_write_dds(dst, px, w, h)) {
			fprintf(stderr, "%s: not written\n", dst);
			InterlockedIncrement(&g_failed);
		} else {
			unsigned rw, rh, rl;
			int bc3;
			size_t len;
			uint8_t *b = bc_read_dds(dst, &rw, &rh, &rl, &bc3, &len);	/* as the shim will read it */
			if (!b || rw != w || rh != h) {
				fprintf(stderr, "%s: does not read back\n", dst);
				InterlockedIncrement(&g_failed);
				remove(dst);
			} else {
				InterlockedIncrement(&g_made);
				InterlockedIncrement(bc3 ? &g_bc3 : &g_bc1);
				InterlockedAdd64(&g_bytes_in, (LONG64)w * h * 4 * 4 / 3);
				InterlockedAdd64(&g_bytes_out, (LONG64)len);
			}
			free(b);
		}
		free(px);
	next:
		{
			LONG d = InterlockedIncrement(&g_done);
			if (d % 500 == 0) printf("  %ld of %d\n", d, g_n), fflush(stdout);
		}
	}
	IWICImagingFactory_Release(wic);
	CoUninitialize();
	return 0;
}

int main(int argc, char **argv)
{
	WIN32_FIND_DATAA f;
	HANDLE fh, th[64];
	char pat[MAX_PATH];
	int threads, cap = 1024, k;
	SYSTEM_INFO si;
	DWORD t0 = GetTickCount();

	if (argc < 3) {
		fprintf(stderr, "usage: texbc <pictures folder> <out folder> [threads]\n");
		return 2;
	}
	snprintf(g_in, sizeof g_in, "%s", argv[1]);
	snprintf(g_out, sizeof g_out, "%s", argv[2]);
	GetSystemInfo(&si);
	threads = argc > 3 ? atoi(argv[3]) : (int)si.dwNumberOfProcessors;
	if (threads < 1) threads = 1;
	if (threads > 64) threads = 64;
	CreateDirectoryA(g_out, NULL);
	g_names = malloc(sizeof *g_names * cap);
	snprintf(pat, sizeof pat, "%s\\*.*", g_in);
	fh = FindFirstFileA(pat, &f);
	if (fh == INVALID_HANDLE_VALUE) { fprintf(stderr, "no pictures in %s\n", g_in); return 1; }
	do {
		const char *dot = strrchr(f.cFileName, '.');
		if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !dot) continue;
		if (_stricmp(dot, ".png") && _stricmp(dot, ".jpg") && _stricmp(dot, ".jpeg") && _stricmp(dot, ".bmp")
		    && _stricmp(dot, ".tif") && _stricmp(dot, ".tiff")) continue;
		if (g_n == cap) g_names = realloc(g_names, sizeof *g_names * (cap *= 2));
		snprintf(g_names[g_n++], MAX_PATH, "%s", f.cFileName);
	} while (FindNextFileA(fh, &f));
	FindClose(fh);
	printf("texbc: %d pictures in %s -> %s, %d threads\n", g_n, g_in, g_out, threads);
	for (k = 0; k < threads; k++) th[k] = CreateThread(NULL, 0, worker, NULL, 0, NULL);
	WaitForMultipleObjects(threads, th, TRUE, INFINITE);
	printf("texbc: %ld made (%ld BC1, %ld BC3), %ld already done, %ld failed, in %.1f s; "
	       "on the card %.0f MB instead of %.0f MB\n", g_made, g_bc1, g_bc3, g_kept, g_failed,
	       (GetTickCount() - t0) / 1000.0, g_bytes_out / 1048576.0, g_bytes_in / 1048576.0);
	return g_failed ? 1 : 0;
}

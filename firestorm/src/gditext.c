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

static BOOL WINAPI i_ExtTextOutA(HDC dc, int x, int y, UINT opt, const RECT *r, LPCSTR s, UINT c, const INT *dx)
{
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
	if (!g_gt_probe) return;
	iat_hook("GDI32.dll", "ExtTextOutA", i_ExtTextOutA, (void **)&o_ExtTextOutA);
	iat_hook("GDI32.dll", "BitBlt", i_BitBlt, (void **)&o_BitBlt);
	iat_hook("GDI32.dll", "StretchBlt", i_StretchBlt, (void **)&o_StretchBlt);
	say("text: the game's GDI text watched ([probe] text)");
}

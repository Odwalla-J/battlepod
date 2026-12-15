/* rp4shim: the pod's other screens - the five MFDs, the radar - in windows,
 * and the MFDs streamed to hardware, as the Firestorm shim has them
 * (../firestorm/src/ddraw.c, from which this is taken). Red Planet 4 runs
 * the same Tesla cockpit: an MFD card of two 640x480 heads (1280x480), each
 * head's red, green and blue channels a monochrome MFD - L:R, L:G, L:B,
 * R:R, R:G - and the radar on a 640x480 of its own, on its side. The game
 * draws them on monitors of their own (dinput8.c gives it virtual ones);
 * each frame of those is read back at Present and drawn here.
 *
 * Settings, as Firestorm's shim.ini names them: [mfd] tiles, tint, layout
 * (windows | wall), show_surface; [mfd1]..[mfd5], [radar], [mfd_wall],
 * [mfd_surface]: x, y, w, h, monitor, borderless, show; [radar] rotate;
 * [rio] mfd1..mfd5, radar_top, radar_bottom (the soft keys' buttons);
 * [stream] enable, port (9110), displays, tile, stats, max_fps. */
#include <winsock2.h>
#include "../../firestorm/src/mfdstream.h"

struct dev { uint32_t *rgb; DWORD w, h; HWND hwnd; };
static int g_one_monitor;		/* no second monitor: the windows share the game's */

/* ------------------------------------------------ the windows */

#define WM_FS_CREATE (WM_APP + 1)
static int mfd_click_at(HWND w, int x, int y);
static int radar_button_at(HWND w, int x, int y);
static HWND g_ctl;
static HWND g_radar_win;
static HANDLE g_uiready;

struct winreq { const char *title, *section; int x, y, w, h; HWND out; };

struct monfind { int want, n; RECT r; };
static BOOL CALLBACK monitor_cb(HMONITOR m, HDC dc, LPRECT rc, LPARAM lp)
{
	struct monfind *f = (struct monfind *)lp;
	MONITORINFO mi = { sizeof mi };
	GetMonitorInfoA(m, &mi);
	if (mi.dwFlags & MONITORINFOF_PRIMARY) return TRUE;
	if (++f->n == f->want) { f->r = mi.rcMonitor; return FALSE; }
	return TRUE;
}
/* Monitor n: 1 the primary, 2.. the others in Windows' order. */
static void monitor_rect(int n, RECT *r)
{
	struct monfind f;
	memset(&f, 0, sizeof f);
	f.want = n;
	f.n = 1;
	SetRect(&f.r, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
	if (n > 1) EnumDisplayMonitors(NULL, NULL, monitor_cb, (LPARAM)&f);
	*r = f.r;
}

static LRESULT CALLBACK win_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
	switch (m) {
	case WM_CLOSE: return 0;			/* the game owns their lifetime */
	case WM_ERASEBKGND: return 1;
	case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
	case WM_LBUTTONDOWN: case WM_LBUTTONUP: {
		static int held = -1;
		int id = m != WM_LBUTTONDOWN ? held
			 : w == g_radar_win ? radar_button_at(w, (short)LOWORD(lp), (short)HIWORD(lp))
			 : mfd_click_at(w, (short)LOWORD(lp), (short)HIWORD(lp));
		if (id >= 0) rio_button(id, m == WM_LBUTTONDOWN);
		held = m == WM_LBUTTONDOWN ? id : -1;
		return 0;
	}
	case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(w, &ps); EndPaint(w, &ps); return 0; }
	}
	return DefWindowProcA(w, m, wp, lp);
}

static LRESULT CALLBACK ctl_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
	if (m == WM_FS_CREATE) {
		struct winreq *r = (struct winreq *)lp;
		int borderless = cfg_int(r->section, "borderless", 0);
		DWORD style = borderless ? WS_POPUP : (WS_OVERLAPPED | WS_CAPTION | WS_THICKFRAME);
		DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
		/* On the game's own monitor they stay above its view ([section]
		 * topmost = 0 leaves them in the ordinary order). */
		if (cfg_int(r->section, "topmost", g_one_monitor)) ex |= WS_EX_TOPMOST;
		RECT rc;
		int x = cfg_int(r->section, "x", r->x), y = cfg_int(r->section, "y", r->y);
		int cw = cfg_int(r->section, "w", r->w), ch = cfg_int(r->section, "h", r->h);
		int mon = cfg_int(r->section, "monitor", 0);

		if (mon > 0) {		/* [section] monitor = n: all of monitor n, no border */
			RECT mr;
			monitor_rect(mon, &mr);
			x = mr.left; y = mr.top; cw = mr.right - mr.left; ch = mr.bottom - mr.top;
			style = WS_POPUP;
		}
		SetRect(&rc, 0, 0, cw, ch);
		AdjustWindowRectEx(&rc, style, FALSE, ex);
		r->out = CreateWindowExA(ex, "RP4ShimWindow", r->title, style, x, y, rc.right - rc.left,
					 rc.bottom - rc.top, NULL, NULL, GetModuleHandleA(NULL), NULL);
		if (r->out) ShowWindow(r->out, SW_SHOWNOACTIVATE);
		return 0;
	}
	return DefWindowProcA(w, m, wp, lp);
}

static DWORD WINAPI ui_main(LPVOID p)
{
	WNDCLASSA wc = { 0 };
	MSG msg;

	wc.lpfnWndProc = win_proc;
	wc.hInstance = GetModuleHandleA(NULL);
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
	wc.lpszClassName = "RP4ShimWindow";
	RegisterClassA(&wc);
	wc.lpfnWndProc = ctl_proc;
	wc.lpszClassName = "RP4ShimControl";
	RegisterClassA(&wc);
	g_ctl = CreateWindowExA(0, "RP4ShimControl", "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
	SetEvent(g_uiready);
	while (GetMessageA(&msg, NULL, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageA(&msg);
	}
	return 0;
}

/* Where the windows go when rp4shim.ini does not say: the second monitor if
 * there is one, else the primary's right-hand side. */
static RECT g_area;
static int g_have_area;
static BOOL CALLBACK mon_cb(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
	MONITORINFO mi = { sizeof mi };
	GetMonitorInfoA(m, &mi);
	if (!(mi.dwFlags & MONITORINFOF_PRIMARY) && !g_have_area) { g_area = mi.rcWork; g_have_area = 1; }
	return TRUE;
}
static void layout_area(void)
{
	if (g_have_area) return;
	EnumDisplayMonitors(NULL, NULL, mon_cb, 0);
	if (!g_have_area) {
		SystemParametersInfoA(SPI_GETWORKAREA, 0, &g_area, 0);
		g_one_monitor = 1;
		g_area.left = g_area.right - 1000 > g_area.left ? g_area.right - 1000 : g_area.left;
		g_have_area = 1;
	}
}

static HWND make_window(const char *title, const char *section, int dx, int dy, int w, int h)
{
	struct winreq r;

	if (!cfg_int(section, "show", 1)) {
		say("window \"%s\" [%s] off (show = 0)", title, section);
		return NULL;
	}
	if (!g_ctl) {
		g_uiready = CreateEventA(NULL, TRUE, FALSE, NULL);
		CreateThread(NULL, 0, ui_main, NULL, 0, NULL);
		WaitForSingleObject(g_uiready, 5000);
	}
	layout_area();
	r.title = title; r.section = section;
	r.x = g_area.left + dx; r.y = g_area.top + dy; r.w = w; r.h = h; r.out = NULL;
	SendMessageA(g_ctl, WM_FS_CREATE, 0, (LPARAM)&r);
	say("window \"%s\" [%s] -> %p", title, section, (void *)r.out);
	return r.out;
}

/* ------------------------------------------------ drawing */

static void draw_rgb_in(HWND w, const RECT *to, const uint32_t *px, int sw, int sh,
			int x0, int y0, int cw, int ch)
{
	BITMAPINFO bi;
	RECT rc;
	HDC dc;

	if (!w || !px) return;
	memset(&bi, 0, sizeof bi);
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = sw;
	bi.bmiHeader.biHeight = -sh;			/* top-down */
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	if (to) rc = *to;
	else GetClientRect(w, &rc);
	dc = GetDC(w);
	SetStretchBltMode(dc, COLORONCOLOR);
	StretchDIBits(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
		      x0, sh - y0 - ch, cw, ch, px, &bi, DIB_RGB_COLORS, SRCCOPY);
	ReleaseDC(w, dc);
}

static void draw_rgb(HWND w, const uint32_t *px, int sw, int sh, int x0, int y0, int cw, int ch)
{
	draw_rgb_in(w, NULL, px, sw, sh, x0, y0, cw, ch);
}

/* The largest part of a window of a w x h picture's shape, centred. */
static void view_box(HWND hw, DWORD w, DWORD h, RECT *r)
{
	GetClientRect(hw, r);
	if (w && h && r->right > 0 && r->bottom > 0) {
		int bw = r->right, bh = r->bottom;
		if (bw * (int)h > bh * (int)w) bw = bh * (int)w / (int)h;
		else bh = bw * (int)h / (int)w;
		SetRect(r, (r->right - bw) / 2, (r->bottom - bh) / 2, (r->right - bw) / 2 + bw, (r->bottom - bh) / 2 + bh);
	}
}

static void draw_view(HWND hw, const uint32_t *px, DWORD w, DWORD h)
{
	RECT box, rc;

	if (!hw || !px) return;
	view_box(hw, w, h, &box);
	GetClientRect(hw, &rc);
	if (box.left > 0 || box.top > 0) {
		HDC dc = GetDC(hw);
		HBRUSH k = (HBRUSH)GetStockObject(BLACK_BRUSH);
		RECT b;
		SetRect(&b, 0, 0, rc.right, box.top);			FillRect(dc, &b, k);
		SetRect(&b, 0, box.bottom, rc.right, rc.bottom);	FillRect(dc, &b, k);
		SetRect(&b, 0, box.top, box.left, box.bottom);		FillRect(dc, &b, k);
		SetRect(&b, box.right, box.top, rc.right, box.bottom);	FillRect(dc, &b, k);
		ReleaseDC(hw, dc);
	}
	draw_rgb_in(hw, &box, px, w, h, 0, 0, w, h);
}

/* ------------------------------------------------ the MFDs */

#define MFD_TILES 6
static struct { int head, chan; HWND hwnd; } g_tile[MFD_TILES];
static int g_ntiles = -1;
static HWND g_mfd_whole;
static int g_wall_cols, g_wall_rows;
static RGBQUAD g_tint[256];

static void tile_rect(int i, RECT *r)
{
	GetClientRect(g_tile[i].hwnd, r);
	if (g_wall_cols) {
		int cw = r->right / g_wall_cols, ch = r->bottom / g_wall_rows;
		SetRect(r, (i % g_wall_cols) * cw, (i / g_wall_cols) * ch,
			(i % g_wall_cols + 1) * cw, (i / g_wall_cols + 1) * ch);
	}
}

static void mfd_setup(void)
{
	char buf[256], *t;
	int i, tr, tg, tb;

	if (g_ntiles >= 0) return;
	g_ntiles = 0;
	cfg_str("mfd", "tiles", "L:R,L:G,L:B,R:R,R:G", buf, sizeof buf);
	for (t = strtok(buf, ", "); t && g_ntiles < MFD_TILES; t = strtok(NULL, ", ")) {
		if (strlen(t) < 3) continue;
		g_tile[g_ntiles].head = (t[0] == 'R' || t[0] == 'r');
		g_tile[g_ntiles].chan = strchr("RrGgBb", t[2]) ? (int)(strchr("RGB", toupper(t[2])) - "RGB") : 3;
		g_ntiles++;
	}
	cfg_str("mfd", "tint", "FFFFFF", buf, sizeof buf);
	sscanf(buf, "%2x%2x%2x", &tr, &tg, &tb);
	for (i = 0; i < 256; i++) {
		g_tint[i].rgbRed = (BYTE)(i * tr / 255);
		g_tint[i].rgbGreen = (BYTE)(i * tg / 255);
		g_tint[i].rgbBlue = (BYTE)(i * tb / 255);
	}
	cfg_str("mfd", "layout", "windows", buf, sizeof buf);
	if (!_stricmp(buf, "wall")) {
		HWND wall;
		g_wall_cols = cfg_int("mfd_wall", "cols", g_ntiles);
		if (g_wall_cols < 1) g_wall_cols = 1;
		g_wall_rows = (g_ntiles + g_wall_cols - 1) / g_wall_cols;
		wall = make_window("MFDs", "mfd_wall", 0, 0, g_wall_cols * 320, g_wall_rows * 240);
		for (i = 0; i < g_ntiles; i++) g_tile[i].hwnd = wall;
	} else
		for (i = 0; i < g_ntiles; i++) {
			char title[32], sec[16];
			sprintf(title, "MFD %d", i + 1);
			sprintf(sec, "mfd%d", i + 1);
			g_tile[i].hwnd = make_window(title, sec, (i % 3) * 330, (i / 3) * 280, 320, 240);
		}
	if (cfg_int("mfd", "show_surface", 0))
		g_mfd_whole = make_window("MFD surface (1280x480, as the card saw it)", "mfd_surface", 0, 560, 640, 240);
}

static void mfd_present(struct dev *d)
{
	static uint8_t *grey;
	static struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bi;
	int i, x, y, half = (int)d->w / 2;

	mfd_setup();
	if (g_mfd_whole) draw_rgb(g_mfd_whole, d->rgb, d->w, d->h, 0, 0, d->w, d->h);
	if (!grey) grey = malloc((size_t)half * d->h);
	if (!grey) return;
	bi.h.biSize = sizeof bi.h;
	bi.h.biWidth = half;
	bi.h.biHeight = -(LONG)d->h;
	bi.h.biPlanes = 1;
	bi.h.biBitCount = 8;
	bi.h.biClrUsed = 256;
	memcpy(bi.pal, g_tint, sizeof g_tint);
	for (i = 0; i < g_ntiles; i++) {
		RECT rc;
		HDC dc;
		int shift = 16 - 8 * g_tile[i].chan;

		if (!g_tile[i].hwnd) continue;
		tile_rect(i, &rc);
		if (g_tile[i].chan == 3) {
			draw_rgb_in(g_tile[i].hwnd, &rc, d->rgb, d->w, d->h, g_tile[i].head * half, 0, half, d->h);
			continue;
		}
		for (y = 0; y < (int)d->h; y++) {
			const uint32_t *s = d->rgb + y * d->w + g_tile[i].head * half;
			uint8_t *o = grey + y * half;
			for (x = 0; x < half; x++) o[x] = (uint8_t)(s[x] >> shift);
		}
		dc = GetDC(g_tile[i].hwnd);
		SetStretchBltMode(dc, COLORONCOLOR);
		StretchDIBits(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, 0, 0, half, d->h, grey,
			      (BITMAPINFO *)&bi, DIB_RGB_COLORS, SRCCOPY);
		ReleaseDC(g_tile[i].hwnd, dc);
	}
}

/* The soft keys: four labels above and four below each MFD, the buttons of
 * the board behind it ([rio] mfd1..mfd5 = base: top row base+7..base+4,
 * bottom base+3..base+0); the radar's six above (0x18-0x1D) and below
 * (0x10-0x15). The same boards, and ids, as Firestorm's. */
static int mfd_button_index(int tile, int top, int col)
{
	static const int def[5] = { 0x28, 0x20, 0x30, 0x08, 0x00 };
	char k[8];
	int base;

	if (tile < 0 || tile >= 5 || col < 0 || col > 3) return -1;
	sprintf(k, "mfd%d", tile + 1);
	base = cfg_int("rio", k, def[tile]);
	return top ? base + 7 - col : base + 3 - col;
}

static int mfd_click_at(HWND w, int x, int y)
{
	int i;

	for (i = 0; i < g_ntiles && i < 5; i++) {
		RECT rc;
		int tw, th, col, top;
		POINT p = { x, y };

		if (g_tile[i].hwnd != w) continue;
		tile_rect(i, &rc);
		if (!PtInRect(&rc, p)) continue;
		tw = rc.right - rc.left; th = rc.bottom - rc.top;
		if (tw <= 0 || th <= 0) return -1;
		y -= rc.top; x -= rc.left;
		if (y < th * 48 / 480) top = 1;
		else if (y > th * 432 / 480) top = 0;
		else return -1;
		col = x * 4 / tw;
		return mfd_button_index(i, top, col);
	}
	return -1;
}

/* ------------------------------------------------ the radar */

static int radar_rotation(void)
{
	static int r = -1;
	if (r < 0) {
		r = cfg_int("radar", "rotate", 0);
		if (r != 90 && r != 270) r = 0;
	}
	return r;
}

static int radar_button_index(int top, int col)
{
	if (col < 0 || col > 5) return -1;
	return (top ? cfg_int("rio", "radar_top", 0x18) : cfg_int("rio", "radar_bottom", 0x10)) + col;
}

static int radar_button_at(HWND w, int x, int y)
{
	RECT rc;
	int u, v;

	view_box(w, radar_rotation() ? 480 : 640, radar_rotation() ? 640 : 480, &rc);
	if (rc.right <= rc.left || rc.bottom <= rc.top) return -1;
	x -= rc.left; y -= rc.top;
	if (x < 0 || y < 0 || x >= rc.right - rc.left || y >= rc.bottom - rc.top) return -1;
	u = x * 1000 / (rc.right - rc.left);
	v = y * 1000 / (rc.bottom - rc.top);
	if (radar_rotation() == 90) { int t = u; u = v; v = 999 - t; }
	else if (radar_rotation() == 270) { int t = u; u = 999 - v; v = t; }
	if (v < 1000 * 80 / 480) return radar_button_index(1, u * 6 / 1000);
	if (v > 1000 * 405 / 480) return radar_button_index(0, u * 6 / 1000);
	return -1;
}

static void radar_present(struct dev *d)
{
	static uint32_t *rot;
	static size_t have;
	DWORD x, y, w = d->w, h = d->h;

	if (!g_radar_win) g_radar_win = make_window("Radar", "radar", 660, 280, 320, 240);
	if (!radar_rotation()) { draw_view(g_radar_win, d->rgb, w, h); return; }
	if (have < (size_t)w * h) {
		free(rot);
		rot = malloc((size_t)w * h * 4);
		have = rot ? (size_t)w * h : 0;
	}
	if (!rot) return;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			uint32_t px = d->rgb[y * w + x];
			if (radar_rotation() == 90) rot[x * h + (h - 1 - y)] = px;
			else rot[(w - 1 - x) * h + y] = px;
		}
	draw_view(g_radar_win, rot, h, w);
}

/* ------------------------------------------------ the MFD stream
 *
 * [stream] enable = 1: the MFD pictures on a local TCP port (9110) for the
 * launcher's bridge.py to take to the cockpit's MFD modules, exactly as the
 * Firestorm shim serves them (docs/MFD_STREAMING_PROTOCOL.md). */
#define ST_MAX MFD_TILES
static struct {
	int on;
	CRITICAL_SECTION cs;
	HANDLE wake;
	uint32_t *stage, *spare;
	DWORD w, h;
	int fresh;
	uint32_t t_us;
	volatile LONG client;
	int n;
	struct { int head, chan, on, want_key; } d[ST_MAX];
} g_st = { -1 };
static SOCKET g_st_cli = INVALID_SOCKET;
static uint8_t g_st_seq;
static uint8_t g_st_wire[2 * (MS_HEADER + MS_MAX_BODY) + 16];

static uint32_t qpc_us(void)
{
	static LARGE_INTEGER f;
	LARGE_INTEGER c;
	if (!f.QuadPart) QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&c);
	return (uint32_t)((c.QuadPart / f.QuadPart) * 1000000 + (c.QuadPart % f.QuadPart) * 1000000 / f.QuadPart);
}
static void st_drop(const char *why)
{
	if (g_st_cli == INVALID_SOCKET) return;
	InterlockedExchange(&g_st.client, 0);
	closesocket(g_st_cli);
	g_st_cli = INVALID_SOCKET;
	say("MFD stream: the client went (%s)", why);
}
static void st_send(uint8_t type, const uint8_t *payload, int len)
{
	int n = mp_pack(type, ++g_st_seq, payload, len, g_st_wire), at = 0;
	while (g_st_cli != INVALID_SOCKET && at < n) {
		int k = send(g_st_cli, (const char *)g_st_wire + at, n - at, 0);
		if (k <= 0) { st_drop("send failed"); return; }
		at += k;
	}
}
static void st_emit(void *ctx, const uint8_t *payload, int len) { st_send(MP_FRAME, payload, len); }
static void st_hello(int w, int h)
{
	uint8_t p[96];
	const char *cls = "mfd-source", *fw = "rp4-shim", *uid = "redplanet4-pod";
	int n = 0, k;
	p[n++] = 0;
	k = (int)strlen(cls); p[n++] = (uint8_t)k; memcpy(p + n, cls, k); n += k;
	k = (int)strlen(uid); p[n++] = (uint8_t)k; memcpy(p + n, uid, k); n += k;
	k = (int)strlen(fw); p[n++] = (uint8_t)k; memcpy(p + n, fw, k); n += k;
	p[n++] = 0; p[n++] = 0; p[n++] = 0;
	p[n++] = (uint8_t)(w >> 8); p[n++] = (uint8_t)w;
	p[n++] = (uint8_t)(h >> 8); p[n++] = (uint8_t)h;
	p[n++] = 3;
	st_send(MP_HELLO, p, n);
}
static int st_read(uint8_t *buf, int *have, int cap)
{
	u_long avail = 0;
	uint8_t msg[64];
	int k, z;
	if (ioctlsocket(g_st_cli, FIONREAD, &avail) || !avail) return 0;
	k = recv(g_st_cli, (char *)buf + *have, cap - *have, 0);
	if (k <= 0) { st_drop("closed"); return -1; }
	*have += k;
	for (;;) {
		for (z = 0; z < *have && buf[z]; z++)
			;
		if (z == *have) {
			if (*have == cap) *have = 0;
			return 0;
		}
		k = z ? mp_unpack(buf, z, msg, sizeof msg) : -1;
		if (k >= 2 && msg[0] == MP_HELLO_Q) st_hello(g_st.w / 2, g_st.h);
		else if (k >= 3 && msg[0] == MP_SYNC && msg[2] >= 1 && msg[2] <= g_st.n) g_st.d[msg[2] - 1].want_key = 1;
		memmove(buf, buf + z + 1, *have - z - 1);
		*have -= z + 1;
	}
}
static DWORD WINAPI stream_main(LPVOID p)
{
	static struct ms_enc enc[ST_MAX];
	static uint8_t rx[512];
	int port = cfg_int("stream", "port", 9110), tile = cfg_int("stream", "tile", 16);
	int max_fps = cfg_int("stream", "max_fps", 0);
	int i, rxn = 0;
	uint8_t *grey = NULL;
	uint32_t stream_id = 0, last_us = 0;
	SOCKET lis;
	struct sockaddr_in a;
	WSADATA wsa;

	WSAStartup(MAKEWORD(2, 2), &wsa);
	lis = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((u_short)port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (lis == INVALID_SOCKET || bind(lis, (struct sockaddr *)&a, sizeof a) || listen(lis, 1)) {
		say("MFD stream: port %d is taken; not streaming", port);
		return 0;
	}
	say("MFD stream: tcp://127.0.0.1:%d, %d display(s), %dx%d tiles", port, g_st.n, tile, tile);
	for (;;) {
		int have_frame = 0;
		uint32_t t_us = 0;
		if (g_st_cli == INVALID_SOCKET) {
			int one = 1, sb = 256 * 1024;
			SOCKET c = accept(lis, NULL, NULL);
			if (c == INVALID_SOCKET) { Sleep(100); continue; }
			setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
			setsockopt(c, SOL_SOCKET, SO_SNDBUF, (const char *)&sb, sizeof sb);
			stream_id = stream_id * 2654435761u + GetTickCount() + (GetCurrentProcessId() << 16) + 1;
			for (i = 0; i < g_st.n; i++) {
				ms_free(&enc[i]);
				ms_init(&enc[i], i + 1, 0, 0, tile, stream_id);
				g_st.d[i].want_key = 0;
			}
			g_st_cli = c;
			rxn = 0;
			InterlockedExchange(&g_st.client, 1);
			say("MFD stream: a client; stream %08lX", (unsigned long)stream_id);
			continue;
		}
		WaitForSingleObject(g_st.wake, 50);
		if (st_read(rx, &rxn, sizeof rx) < 0) continue;
		EnterCriticalSection(&g_st.cs);
		if (g_st.fresh && (!max_fps || (uint32_t)(g_st.t_us - last_us) >= 1000000u / max_fps)) {
			uint32_t *s = g_st.stage;
			g_st.stage = g_st.spare;
			g_st.spare = s;
			g_st.fresh = 0;
			t_us = last_us = g_st.t_us;
			have_frame = 1;
		}
		LeaveCriticalSection(&g_st.cs);
		if (have_frame) {
			int half = (int)g_st.w / 2, hh = (int)g_st.h, x, y;
			if (!grey) grey = malloc((size_t)half * hh);
			for (i = 0; i < g_st.n && grey && g_st_cli != INVALID_SOCKET; i++) {
				int shift = 16 - 8 * g_st.d[i].chan;
				if (!g_st.d[i].on) continue;
				if (enc[i].w != half || enc[i].h != hh) {
					ms_free(&enc[i]);
					ms_init(&enc[i], i + 1, half, hh, tile, stream_id);
				}
				for (y = 0; y < hh; y++) {
					const uint32_t *src = g_st.spare + y * g_st.w + g_st.d[i].head * half;
					uint8_t *o = grey + y * half;
					for (x = 0; x < half; x++) o[x] = (uint8_t)(src[x] >> shift);
				}
				ms_update(&enc[i], grey, t_us, st_emit, NULL);
			}
		}
		for (i = 0; i < g_st.n && g_st_cli != INVALID_SOCKET; i++)
			if (g_st.d[i].want_key) {
				g_st.d[i].want_key = 0;
				ms_key(&enc[i], qpc_us(), st_emit, NULL);
			}
	}
	return 0;
}
static void stream_start(void)
{
	char buf[256], *t;
	int n = 0;
	g_st.on = cfg_int("stream", "enable", 0);
	if (!g_st.on) return;
	cfg_str("mfd", "tiles", "L:R,L:G,L:B,R:R,R:G", buf, sizeof buf);
	for (t = strtok(buf, ", "); t && n < ST_MAX; t = strtok(NULL, ", ")) {
		if (strlen(t) < 3) continue;
		g_st.d[n].head = (t[0] == 'R' || t[0] == 'r');
		g_st.d[n].chan = strchr("RrGgBb", t[2]) ? (int)(strchr("RGB", toupper(t[2])) - "RGB") : 3;
		n++;
	}
	g_st.n = n;
	cfg_str("stream", "displays", "1,2,3,4,5,6", buf, sizeof buf);
	for (t = strtok(buf, ", "); t; t = strtok(NULL, ", ")) {
		int k = atoi(t);
		if (k >= 1 && k <= n) g_st.d[k - 1].on = g_st.d[k - 1].chan != 3;
	}
	InitializeCriticalSection(&g_st.cs);
	g_st.wake = CreateEventA(NULL, FALSE, FALSE, NULL);
	CreateThread(NULL, 0, stream_main, NULL, 0, NULL);
}
static void stream_offer(struct dev *d)
{
	if (g_st.on < 0) stream_start();
	if (!g_st.on || !g_st.client || !d->rgb) return;
	EnterCriticalSection(&g_st.cs);
	if (!g_st.stage) {
		g_st.stage = malloc((size_t)d->w * d->h * 4);
		g_st.spare = malloc((size_t)d->w * d->h * 4);
		g_st.w = d->w;
		g_st.h = d->h;
	}
	if (g_st.stage && g_st.spare && g_st.w == d->w && g_st.h == d->h) {
		memcpy(g_st.stage, d->rgb, (size_t)d->w * d->h * 4);
		g_st.fresh = 1;
		g_st.t_us = qpc_us();
	}
	LeaveCriticalSection(&g_st.cs);
	SetEvent(g_st.wake);
}

/* ------------------------------------------------ the plasma sign
 *
 * The pod's 128x32 dot plasma sign on L4PLASMA's port (COM2). Firestorm
 * writes it text and boxes; Red Planet 4 sends whole bitmap rows:
 *	1B 47 n				(once, at the start)
 *	1B 50 x y wh wl h <w*h bytes>	(x, y in dots; w bytes a row, each
 *					 bit a dot, the high bit leftmost)
 * Drawn in a window as Firestorm's is ([plasma] show, x, y, w, h), and
 * passed to a real sign - [plasma] device = auto (an rp2040-plasma board),
 * COMn, or 0 - as the rectangles (1B 78) its firmware draws. */
#define PL_W 128
#define PL_H 32
static uint8_t g_pl[PL_H][PL_W];
static CRITICAL_SECTION g_pl_lock;
static volatile LONG g_pl_dirty;
static HWND g_plasma_win;
static HANDLE g_pl_dev = INVALID_HANDLE_VALUE;

static HANDLE pl_dev_try(const char *port)
{
	char path[32];
	COMMTIMEOUTS to = { 0 };
	DCB dcb = { 0 };
	HANDLE h;
	snprintf(path, sizeof path, "\\\\.\\%s", port);
	h = o_CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE) return h;
	dcb.DCBlength = sizeof dcb;
	if (GetCommState(h, &dcb)) {
		BuildCommDCBA("9600,n,8,1", &dcb);
		dcb.fDtrControl = DTR_CONTROL_ENABLE;
		SetCommState(h, &dcb);
	}
	to.WriteTotalTimeoutConstant = 250;
	SetCommTimeouts(h, &to);
	say("plasma: the sign on %s", port);
	return h;
}
static HANDLE pl_dev_find(void)
{
	HKEY k, ik;
	char inst[128], sub[160], port[16];
	DWORD i, n, t;
	HANDLE h = INVALID_HANDLE_VALUE;
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_1209&PID_0004&MI_00",
			  0, KEY_READ, &k))
		return h;
	for (i = 0; h == INVALID_HANDLE_VALUE; i++) {
		n = sizeof inst;
		if (RegEnumKeyExA(k, i, inst, &n, NULL, NULL, NULL, NULL)) break;
		snprintf(sub, sizeof sub, "%s\\Device Parameters", inst);
		if (RegOpenKeyExA(k, sub, 0, KEY_READ, &ik)) continue;
		memset(port, 0, sizeof port);
		n = sizeof port - 1;
		if (!RegQueryValueExA(ik, "PortName", NULL, &t, (BYTE *)port, &n) && t == REG_SZ)
			h = pl_dev_try(port);
		RegCloseKey(ik);
	}
	RegCloseKey(k);
	return h;
}
static void pl_dev_send(const uint8_t *b, DWORD n)
{
	DWORD w;
	if (g_pl_dev == INVALID_HANDLE_VALUE || !n) return;
	if (!o_WriteFile(g_pl_dev, b, n, &w, NULL) || w != n) {
		say("plasma: the sign stopped answering");
		CloseHandle(g_pl_dev);
		g_pl_dev = INVALID_HANDLE_VALUE;
	}
}
/* Row y as the real sign draws it: cleared, then each run of lit dots. */
static int pl_dev_row(uint8_t *out, int y)
{
	int k = 0, x, x0;
	out[k++] = 0x1B; out[k++] = 0x78; out[k++] = 0;
	out[k++] = 0; out[k++] = (uint8_t)y; out[k++] = PL_W - 1; out[k++] = (uint8_t)y;
	for (x = 0; x < PL_W; x++) {
		if (!g_pl[y][x]) continue;
		for (x0 = x; x + 1 < PL_W && g_pl[y][x + 1]; x++)
			;
		out[k++] = 0x1B; out[k++] = 0x78; out[k++] = 1;
		out[k++] = (uint8_t)x0; out[k++] = (uint8_t)y; out[k++] = (uint8_t)x; out[k++] = (uint8_t)y;
	}
	return k;
}
/* Find the sign if it is missing (every 3 s), and if found, send it the
 * sign as it stands. */
static void pl_dev_poll(void)
{
	static char dev[16] = "?";
	static DWORD last;
	static uint8_t out[2 + PL_H * 7 * (PL_W / 2 + 1)];
	int k = 0, y;
	if (g_pl_dev != INVALID_HANDLE_VALUE || GetTickCount() - last < 3000) return;
	last = GetTickCount();
	if (dev[0] == '?') cfg_str("plasma", "device", "auto", dev, sizeof dev);
	if (!dev[0] || !strcmp(dev, "0")) return;
	g_pl_dev = _stricmp(dev, "auto") ? pl_dev_try(dev) : pl_dev_find();
	if (g_pl_dev == INVALID_HANDLE_VALUE) return;
	out[k++] = 0x1B; out[k++] = 0x40;
	EnterCriticalSection(&g_pl_lock);
	for (y = 0; y < PL_H; y++) k += pl_dev_row(out + k, y);
	LeaveCriticalSection(&g_pl_lock);
	pl_dev_send(out, k);
}

/* The bytes the game writes, a command at a time (they may be split across
 * writes). */
static void plasma_feed(const uint8_t *b, DWORD n)
{
	static uint8_t cmd[8 + 4096];
	static int have, need;
	static uint8_t out[PL_H * 7 * (PL_W / 2 + 1)];
	int k = 0;
	DWORD i;

	EnterCriticalSection(&g_pl_lock);
	for (i = 0; i < n; i++) {
		uint8_t c = b[i];
		if (!have) {
			if (c == 0x1B) { cmd[have++] = c; need = 2; }
			continue;
		}
		if (have < (int)sizeof cmd) cmd[have] = c;
		have++;
		if (have == 2)
			switch (c) {
			case 0x40: need = 2; break;
			case 0x47: need = 3; break;
			case 0x50: need = 7; break;
			default: say("plasma: unknown command 1B %02X", c); have = 0; continue;
			}
		if (have == 7 && cmd[1] == 0x50) need = 7 + (cmd[4] << 8 | cmd[5]) * cmd[6];
		if (have < need) continue;
		if (cmd[1] == 0x40) memset(g_pl, 0, sizeof g_pl);
		else if (cmd[1] == 0x50 && need <= (int)sizeof cmd) {
			int x0 = cmd[2], y0 = cmd[3], wb = cmd[4] << 8 | cmd[5], h = cmd[6], x, y;
			for (y = 0; y < h; y++) {
				if (y0 + y >= PL_H) break;
				for (x = 0; x < wb * 8; x++)
					if (x0 + x < PL_W)
						g_pl[y0 + y][x0 + x] = cmd[7 + y * wb + x / 8] >> (7 - x % 8) & 1;
				if (g_pl_dev != INVALID_HANDLE_VALUE && k + 7 * (PL_W / 2 + 1) <= (int)sizeof out)
					k += pl_dev_row(out + k, y0 + y);
			}
		}
		have = 0;
	}
	LeaveCriticalSection(&g_pl_lock);
	pl_dev_send(out, k);
	InterlockedExchange(&g_pl_dirty, 1);
}

/* Lit dots orange, unlit ones a faint glow, as on the glass - Firestorm's. */
static void plasma_draw(void)
{
	enum { S = 6 };
	static uint32_t px[PL_H * S][PL_W * S];
	static DWORD last;
	int x, y, i, j;

	if (!g_plasma_win) return;
	pl_dev_poll();
	if (!InterlockedExchange(&g_pl_dirty, 0) && GetTickCount() - last < 1000) return;
	last = GetTickCount();
	EnterCriticalSection(&g_pl_lock);
	for (y = 0; y < PL_H; y++)
		for (x = 0; x < PL_W; x++) {
			uint32_t on = g_pl[y][x] ? 0xFF7A1A : 0x2A0E04;
			for (j = 0; j < S; j++)
				for (i = 0; i < S; i++) {
					int dx = 2 * i - (S - 1), dy = 2 * j - (S - 1);
					px[y * S + j][x * S + i] = dx * dx + dy * dy <= (S - 1) * (S - 1) ? on : 0;
				}
		}
	LeaveCriticalSection(&g_pl_lock);
	draw_rgb(g_plasma_win, &px[0][0], PL_W * S, PL_H * S, 0, 0, PL_W * S, PL_H * S);
}

static void plasma_open(void)
{
	static int done;
	if (done) return;
	done = 1;
	InitializeCriticalSection(&g_pl_lock);
	g_plasma_win = make_window("Plasma sign", "plasma", 0, 560, PL_W * 4, PL_H * 4);
	InterlockedExchange(&g_pl_dirty, 1);
}

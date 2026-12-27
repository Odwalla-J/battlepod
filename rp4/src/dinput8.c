/* rp4shim: a dinput8.dll for Red Planet 4.11 (rpl4opt.exe, 2012).
 *
 * The game imports DirectInput8Create, so a dinput8.dll beside it is loaded
 * first: this one forwards that to Windows' own and, as it loads, points the
 * game's serial-port imports at the functions below. They are a Tesla pod's
 * Remote I/O board - the stick, throttle, pedals and every button - which
 * the game reads on a COM port (L4CONTROLS=RIO, RIO:COMn for another port
 * than COM1). The same board, and nearly the same driver, as Firestorm's
 * MW4.exe (../firestorm/src/ddraw.c); what differs is read off rpl4opt.exe:
 *
 *   a message: an opcode with the top bit set, its payload in 7-bit bytes,
 *   then a checksum - the 7-bit sum of everything before it. Payloads,
 *   opcodes 0x80-0x8E: 0 0 0 1 2 2 2 10 1 1 2 2 1 1 1 (table 0x5048E8).
 *
 *   game to board:  80     check request: the board goes into its test
 *                          mode (8C 01) and back out (8C 00); the game
 *                          waits for each, in turn (RIO ctor 0x453C40)
 *                   81     version request: 86 major minor
 *                   82     poll; 83 00 after a reset by DTR
 *                   84 id level   a lamp
 *   board to game:  87 + 10  throttle, left pedal, right pedal, stick Y,
 *                            stick X: 14-bit two's complement, low seven
 *                            bits first (handler 0x453780). The game
 *                            calibrates them as 0..800, 0..470, 0..470,
 *                            -97..108 and -96..96 - from the first reading
 *                            of each, which it takes as rest (0x453340):
 *                            the throttle shut, the pedals up, the stick
 *                            centred, as the board sends them from the start.
 *                            The throttle counts DOWN as it opens (800 shut).
 *                   88 id / 89 id   a button down / up. The stick's are
 *                            0x40 (trigger) and 0x45-0x47, the ones the
 *                            racer's own mapper takes (VTVRIOMapper); the
 *                            rest go to the cockpit at large.
 *                   FC / FD  acknowledge / refuse the game's message. The
 *                            game acknowledges ours with TransmitCommChar.
 *
 * rp4shim.ini beside the game: [joy] binds axes and buttons of USB
 * controllers (named as the battlepod cockpit names them), [keys] buttons
 * to keys; rp4shim.log says what happened. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

static char g_dir[MAX_PATH], g_ini[MAX_PATH];
static FILE *g_log;
static CRITICAL_SECTION g_log_lock;

static void say(const char *fmt, ...)
{
	va_list a;
	SYSTEMTIME t;

	if (!g_log) return;
	EnterCriticalSection(&g_log_lock);
	GetLocalTime(&t);
	fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	va_start(a, fmt);
	vfprintf(g_log, fmt, a);
	va_end(a);
	fputc('\n', g_log);
	fflush(g_log);
	LeaveCriticalSection(&g_log_lock);
}

static int cfg_int(const char *sec, const char *key, int def)
{
	return (int)GetPrivateProfileIntA(sec, key, def, g_ini);
}

static void cfg_str(const char *sec, const char *key, const char *def, char *out, int n)
{
	GetPrivateProfileStringA(sec, key, def, out, (DWORD)n, g_ini);
}

/* ------------------------------------------------ DirectInput, forwarded */

typedef HRESULT (WINAPI *DI8C_t)(HINSTANCE, DWORD, const void *, LPVOID *, void *);
static DI8C_t o_DirectInput8Create;

HRESULT WINAPI s_DirectInput8Create(HINSTANCE h, DWORD v, const void *r, LPVOID *o, void *u)
{
	if (!o_DirectInput8Create) {
		char p[MAX_PATH];
		HMODULE m;
		GetSystemDirectoryA(p, sizeof p);
		strcat(p, "\\dinput8.dll");
		m = LoadLibraryA(p);
		o_DirectInput8Create = m ? (DI8C_t)GetProcAddress(m, "DirectInput8Create") : NULL;
		if (!o_DirectInput8Create) return E_FAIL;
	}
	return o_DirectInput8Create(h, v, r, o, u);
}

/* ------------------------------------------------ the board's line */

#define RIO_Q 8192
static HANDLE g_rio_h;			/* the "port" the game holds: an event of ours */
static HANDLE g_sink_h;			/* any other COM port it opens (the plasma sign) */
static CRITICAL_SECTION g_rio_lock;
static uint8_t g_q[RIO_Q];
static int g_head, g_tail;
static LPOVERLAPPED g_wait_ov;
static LPDWORD g_wait_mask;
static volatile LONG g_test_at;		/* when to leave test mode (tick), 0: no */
static volatile LONG g_running;

static int q_count(void) { return (g_tail - g_head + RIO_Q) % RIO_Q; }

static void rio_push(const uint8_t *b, int n)
{
	int i;

	EnterCriticalSection(&g_rio_lock);
	for (i = 0; i < n; i++) {
		int nt = (g_tail + 1) % RIO_Q;
		if (nt == g_head) break;
		g_q[g_tail] = b[i];
		g_tail = nt;
	}
	if (g_wait_ov && q_count()) {
		if (g_wait_mask) *g_wait_mask = EV_RXCHAR;
		g_wait_ov->Internal = 0;
		g_wait_ov->InternalHigh = 0;
		SetEvent(g_wait_ov->hEvent);
		g_wait_ov = NULL;
		g_wait_mask = NULL;
	}
	LeaveCriticalSection(&g_rio_lock);
}

static void rio_packet(uint8_t op, const uint8_t *d, int n)
{
	uint8_t b[16];
	int i, sum = op & 0x7F;

	b[0] = op;
	for (i = 0; i < n; i++) {
		b[1 + i] = d[i] & 0x7F;
		sum += b[1 + i];
	}
	b[1 + n] = (uint8_t)(sum & 0x7F);
	rio_push(b, n + 2);
}

static void rio_button(int id, int down)
{
	uint8_t d = (uint8_t)id;

	rio_packet(down ? 0x88 : 0x89, &d, 1);
	say("button %02X %s", id, down ? "down" : "up");
}

static void rio_analog(const int v[5])
{
	uint8_t d[10];
	int i;

	for (i = 0; i < 5; i++) {
		int x = v[i] & 0x3FFF;
		d[2 * i] = (uint8_t)(x & 0x7F);
		d[2 * i + 1] = (uint8_t)(x >> 7);
	}
	rio_packet(0x87, d, 10);
}

static int g_lamp[128];

/* What the game sent the board: one message per write. */
static void rio_from_game(const uint8_t *b, DWORD n)
{
	static int logged;

	if (n == 1 && b[0] >= 0xFC) return;			/* its ack of ours */
	if (!n || b[0] < 0x80) return;
	{
		uint8_t ack = 0xFC;
		rio_push(&ack, 1);
	}
	switch (b[0]) {
	case 0x80:			/* check: into test mode, out again shortly */
		{
			uint8_t on = 1;
			rio_packet(0x8C, &on, 1);
			InterlockedExchange(&g_test_at, (LONG)(GetTickCount() + 300) | 1);
			say("game: check request; board in test mode");
		}
		break;
	case 0x81:
		{
			uint8_t v[2] = { (uint8_t)cfg_int("rio", "version_major", 3),
					 (uint8_t)cfg_int("rio", "version_minor", 0) };
			rio_packet(0x86, v, 2);
			say("game: version request; answered %d.%d", v[0], v[1]);
		}
		break;
	case 0x82:
		break;
	case 0x84:
		if (n >= 3) {
			int id = b[1] & 0x7F;
			if (g_lamp[id] != b[2] + 1) say("lamp %02X = %d", id, b[2]);
			g_lamp[id] = b[2] + 1;
		}
		break;
	default:
		if (logged++ < 500) {
			char line[80];
			int k = 0;
			DWORD i;
			for (i = 0; i < n && k < 70; i++) k += sprintf(line + k, " %02X", b[i]);
			say("game:%s", line);
		}
	}
}

/* ------------------------------------------------ USB controllers (winmm) */

#define JMAX 16
struct jref { char dev[48]; int what, neg, idx; };
static struct jdev {
	int ok;
	WORD vid, pid;
	char name[64];
	DWORD lo[6], hi[6];
	JOYINFOEX st;
} g_jd[JMAX];

static void jref_parse(struct jref *r, const char *s)
{
	static const char *hats[] = { "hatup", "hatdown", "hatleft", "hatright" };
	const char *dot;
	int i;

	memset(r, 0, sizeof *r);
	r->idx = -1;
	while (*s == ' ') s++;
	if (*s == '-') { r->neg = 1; s++; }
	if (!*s || !_stricmp(s, "none") || !(dot = strrchr(s, '.'))) return;
	snprintf(r->dev, sizeof r->dev, "%.*s", (int)(dot - s), s);
	dot++;
	if (dot[0] && !dot[1] && strchr("XYZRUVxyzruv", dot[0]))
		r->what = (int)(strchr("XYZRUV", toupper((unsigned char)dot[0])) - "XYZRUV");
	else if ((dot[0] == 'B' || dot[0] == 'b') && atoi(dot + 1) >= 1 && atoi(dot + 1) <= 32)
		r->what = 100 + atoi(dot + 1);
	else {
		for (i = 0; i < 4; i++) if (!_stricmp(dot, hats[i])) r->what = 201 + i;
		if (!r->what) r->dev[0] = 0;
	}
}

static int jdev_find(const char *dev)
{
	unsigned v, p;
	int i, k;

	if (!dev[0]) return -1;
	if (dev[0] == '#') return (i = atoi(dev + 1)) >= 0 && i < JMAX && g_jd[i].ok ? i : -1;
	if (sscanf(dev, "%x:%x", &v, &p) == 2 && strlen(dev) == 9) {
		for (i = 0; i < JMAX; i++) if (g_jd[i].ok && g_jd[i].vid == v && g_jd[i].pid == p) return i;
		return -1;
	}
	for (i = 0; i < JMAX; i++) {
		char a[64], b[48];
		if (!g_jd[i].ok) continue;
		for (k = 0; g_jd[i].name[k] && k < 63; k++) a[k] = (char)tolower((unsigned char)g_jd[i].name[k]);
		a[k] = 0;
		for (k = 0; dev[k] && k < 47; k++) b[k] = (char)tolower((unsigned char)dev[k]);
		b[k] = 0;
		if (strstr(a, b)) return i;
	}
	return -1;
}

static void jdev_name(struct jdev *d, int id)
{
	static const char *base = "System\\CurrentControlSet\\Control\\MediaProperties\\PrivateProperties\\Joystick\\OEM\\";
	char key[200];
	DWORD n = sizeof d->name;
	HKEY h;

	snprintf(d->name, sizeof d->name, "controller %d", id);
	snprintf(key, sizeof key, "%sVID_%04X&PID_%04X", base, d->vid, d->pid);
	if (RegOpenKeyExA(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) == ERROR_SUCCESS ||
	    RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &h) == ERROR_SUCCESS) {
		if (RegQueryValueExA(h, "OEMName", NULL, NULL, (BYTE *)d->name, &n) != ERROR_SUCCESS)
			snprintf(d->name, sizeof d->name, "controller %d", id);
		RegCloseKey(h);
	}
}

static void joy_scan(void)
{
	UINT n = joyGetNumDevs(), id;

	for (id = 0; id < JMAX; id++) {
		struct jdev *d = &g_jd[id];
		JOYCAPSA c;
		JOYINFOEX st;
		int was = d->ok;

		memset(&st, 0, sizeof st);
		st.dwSize = sizeof st;
		st.dwFlags = JOY_RETURNALL;
		d->ok = id < n && joyGetDevCapsA(id, &c, sizeof c) == JOYERR_NOERROR &&
			joyGetPosEx(id, &st) == JOYERR_NOERROR;
		if (!d->ok) continue;
		if (!was || d->vid != c.wMid || d->pid != c.wPid) {
			d->vid = c.wMid;
			d->pid = c.wPid;
			jdev_name(d, (int)id);
			say("joystick %u: %04X:%04X \"%s\"", id, d->vid, d->pid, d->name);
		}
		d->lo[0] = c.wXmin; d->hi[0] = c.wXmax; d->lo[1] = c.wYmin; d->hi[1] = c.wYmax;
		d->lo[2] = c.wZmin; d->hi[2] = c.wZmax; d->lo[3] = c.wRmin; d->hi[3] = c.wRmax;
		d->lo[4] = c.wUmin; d->hi[4] = c.wUmax; d->lo[5] = c.wVmin; d->hi[5] = c.wVmax;
	}
}

/* An axis from 0 (its low end) to 1000; -1 if it is not there. */
static int joy_axis(const struct jref *r)
{
	const struct jdev *d;
	DWORD v, lo, hi;
	int x;

	if (r->idx < 0 || r->what > 5 || !(d = &g_jd[r->idx])->ok) return -1;
	v = (&d->st.dwXpos)[r->what];
	lo = d->lo[r->what];
	hi = d->hi[r->what];
	if (hi <= lo) return -1;
	x = v <= lo ? 0 : v >= hi ? 1000 : (int)((v - lo) * 1000.0 / (hi - lo));
	return r->neg ? 1000 - x : x;
}

static int joy_held(const struct jref *r)
{
	const struct jdev *d;
	DWORD pov;

	if (r->idx < 0 || !(d = &g_jd[r->idx])->ok) return 0;
	if (r->what > 100 && r->what <= 132) return (d->st.dwButtons >> (r->what - 101)) & 1;
	pov = d->st.dwPOV;
	if (r->what < 201 || pov > 35900) return 0;
	switch (r->what) {
	case 201: return pov >= 31500 || pov <= 4500;
	case 202: return pov >= 13500 && pov <= 22500;
	case 203: return pov >= 22500 && pov <= 31500;
	default:  return pov >= 4500 && pov <= 13500;
	}
}

/* ------------------------------------------------ a program at the controls
 *
 * [bot] port=N: this copy of the game is a CPU racer's. A program sends its
 * controls by UDP to [net] address:N - "RP4C", the five axes 0..1000 (the
 * throttle open at 1000, the stick at rest at 500) as ints, then 16 bytes, a
 * bit for each board button - and the keyboard and controllers are left to
 * the player's own copy. Nothing for a second: everything let go. */
static int g_bot;
static volatile LONG g_bot_v[5];
static volatile uint8_t g_bot_b[16];
static volatile DWORD g_bot_at;
static struct in_addr g_net_ip;			/* [net] address, 0: none */

static DWORD WINAPI bot_main(LPVOID p)
{
	WSADATA w;
	SOCKET s;
	struct sockaddr_in a;
	struct { char tag[4]; int32_t v[5]; uint8_t b[16]; } m;
	int i;

	WSAStartup(0x202, &w);
	s = socket(AF_INET, SOCK_DGRAM, 0);
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((u_short)g_bot);
	a.sin_addr.s_addr = g_net_ip.s_addr ? g_net_ip.s_addr : htonl(INADDR_LOOPBACK);
	if (bind(s, (struct sockaddr *)&a, sizeof a)) { say("bot: cannot listen on %d (%d)", g_bot, WSAGetLastError()); return 0; }
	say("bot: controls from a program on port %d", g_bot);
	for (;;) {
		int n = recv(s, (char *)&m, sizeof m, 0);
		if (n != sizeof m || memcmp(m.tag, "RP4C", 4)) { if (n < 0) Sleep(5); continue; }
		for (i = 0; i < 5; i++) g_bot_v[i] = m.v[i] < 0 ? 0 : m.v[i] > 1000 ? 1000 : m.v[i];
		for (i = 0; i < 16; i++) g_bot_b[i] = m.b[i];
		g_bot_at = GetTickCount();
	}
}

/* ------------------------------------------------ the controls */

/* The five axes, in the board's order, and their ranges as the game
 * calibrates them. */
enum { A_THROTTLE, A_PEDAL_L, A_PEDAL_R, A_STICK_Y, A_STICK_X, A_N };
static const char *const A_KEY[A_N] = { "throttle", "pedal_left", "pedal_right", "stick_y", "stick_x" };
static const char *const A_DEF[A_N] = { "Firestorm Throttle.X", "", "", "Firestorm Stick.Y", "Firestorm Stick.X" };
static const int A_LO[A_N] = { 0, 0, 0, -97, -96 };
static const int A_HI[A_N] = { 800, 470, 470, 108, 96 };
static struct jref g_jaxis[A_N];
static int g_inv[A_N];			/* [invert] throttle=1 and so on */

/* Buttons: a board id each, bound to a key and/or a controller button.
 * [keys] id = key name, [joy] b<id> = CONTROLLER.Bn - ids in hex. */
#define NBTN 128
static struct jref g_jbtn[NBTN];
static int g_kbtn[NBTN];		/* a virtual key, 0: none */
static int g_held[NBTN];

static const struct { const char *name; int vk; } KEYNAMES[] = {
	{ "Space", VK_SPACE }, { "Enter", VK_RETURN }, { "Tab", VK_TAB }, { "Shift", VK_SHIFT },
	{ "Ctrl", VK_CONTROL }, { "Alt", VK_MENU }, { "Up", VK_UP }, { "Down", VK_DOWN },
	{ "Left", VK_LEFT }, { "Right", VK_RIGHT }, { "PageUp", VK_PRIOR }, { "PageDown", VK_NEXT },
	{ "Home", VK_HOME }, { "End", VK_END }, { "Insert", VK_INSERT }, { "Delete", VK_DELETE },
	{ "Backspace", VK_BACK }, { "Comma", VK_OEM_COMMA }, { "Period", VK_OEM_PERIOD },
	{ "Slash", VK_OEM_2 }, { "Semicolon", VK_OEM_1 }, { "Minus", VK_OEM_MINUS }, { "Equals", VK_OEM_PLUS },
};

static int vk_named(const char *s)
{
	size_t i;

	while (*s == ' ') s++;
	if (!*s) return 0;
	if (!s[1] && isalnum((unsigned char)s[0])) return toupper((unsigned char)s[0]);
	if ((s[0] == 'F' || s[0] == 'f') && atoi(s + 1) >= 1 && atoi(s + 1) <= 24) return VK_F1 + atoi(s + 1) - 1;
	for (i = 0; i < sizeof KEYNAMES / sizeof *KEYNAMES; i++)
		if (!_stricmp(s, KEYNAMES[i].name)) return KEYNAMES[i].vk;
	return 0;
}

/* Defaults, from the racer's mapper (VTVRIOMapper ctor 0x49B5A0, whose
 * channel k is board button k/0x20 - 0x0E) and the controls' channel table
 * (0x504CE0): the stick's trigger, pinky and thumbs; its hat to look; the
 * throttle's button reverse thrust; the two toggles 36/37; the control
 * modes 33/32/31/30 (0-3); and the radar's top six (18-1D). */
static const struct { int id; const char *key, *joy; } BTN_DEF[] = {
	{ 0x40, "Space", "Firestorm Stick.B1" },	/* trigger */
	{ 0x45, "1", "Firestorm Stick.B2" },		/* pinky */
	{ 0x46, "2", "Firestorm Stick.B3" },		/* thumb, low */
	{ 0x47, "3", "Firestorm Stick.B4" },		/* thumb, high */
	{ 0x44, "J", "Firestorm Stick.HatLeft" },	/* look left */
	{ 0x43, "L", "Firestorm Stick.HatRight" },	/* look right */
	{ 0x42, "I", "Firestorm Stick.HatUp" },		/* look up */
	{ 0x41, "K", "Firestorm Stick.HatDown" },	/* look behind */
	{ 0x3F, "R", "Firestorm Throttle.B1" },		/* reverse thrust */
	{ 0x37, "C", "" }, { 0x36, "V", "" },		/* lift cut, side slip */
	{ 0x33, "F5", "" }, { 0x32, "F6", "" }, { 0x31, "F7", "" }, { 0x30, "F8", "" },	/* modes 0-3 */
	{ 0x18, "4", "" }, { 0x19, "5", "" }, { 0x1A, "6", "" }, { 0x1B, "7", "" }, { 0x1C, "8", "" }, { 0x1D, "9", "" },
};

static void controls_load(void)
{
	char buf[96], k[16];
	int a, i;

	for (a = 0; a < A_N; a++) {
		cfg_str("joy", A_KEY[a], A_DEF[a], buf, sizeof buf);
		jref_parse(&g_jaxis[a], buf);
		g_inv[a] = cfg_int("invert", A_KEY[a], 0);
	}
	for (i = 0; i < NBTN; i++) {
		const char *dk = "", *dj = "";
		size_t d;
		for (d = 0; d < sizeof BTN_DEF / sizeof *BTN_DEF; d++)
			if (BTN_DEF[d].id == i) { dk = BTN_DEF[d].key; dj = BTN_DEF[d].joy; }
		sprintf(k, "%02X", i);
		cfg_str("keys", k, dk, buf, sizeof buf);
		g_kbtn[i] = vk_named(buf);
		sprintf(k, "b%02X", i);
		cfg_str("joy", k, dj, buf, sizeof buf);
		jref_parse(&g_jbtn[i], buf);
	}
}

static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static int focused(void)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &pid);
	return pid == GetCurrentProcessId();
}

/* [rio] trace=1: the racer's control mapper (VTVRIOMapper, vtable
 * 0x4DAA84), found in the heap, and the attributes it publishes (table
 * 0x4D6280: name, offset) - what the board's values became. */
static BYTE *mapper_find(void)
{
	MEMORY_BASIC_INFORMATION mi;
	BYTE *a = (BYTE *)0x10000;

	while (VirtualQuery(a, &mi, sizeof mi) == sizeof mi) {
		if (mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE && mi.Protect == PAGE_READWRITE) {
			DWORD *w = (DWORD *)mi.BaseAddress, n = (DWORD)(mi.RegionSize / 4), i;
			for (i = 0; i < n; i++) if (w[i] == 0x004DAA84) return (BYTE *)&w[i];
		}
		a = (BYTE *)mi.BaseAddress + mi.RegionSize;
		if ((DWORD)a >= 0x7FFE0000) break;
	}
	return NULL;
}

static void mapper_trace(void)
{
	static BYTE *m;
	static DWORD looked;
	static char was[400];
	char line[400];
	DWORD now = GetTickCount();

	static DWORD since;
	if (!since) since = now;
	if (!m) {
		if (now - since < 20000 || now - looked < 2000) return;	/* (once the race is loaded) */
		looked = now;
		if (!(m = mapper_find())) return;
		say("mapper at %p", m);
	}
	if (*(DWORD *)m != 0x004DAA84) { m = NULL; return; }
	snprintf(line, sizeof line, "stick %.2f %.2f throttle %.2f pedals %.2f rev %d lift %d slip %d power %.2f %.2f %.2f angvel %.2f %.2f %.2f mode %d match %d revEng %d liftEng %d",
		 *(float *)(m + 0xE2), *(float *)(m + 0xE6), *(float *)(m + 0xEA), *(float *)(m + 0xEE),
		 *(int *)(m + 0xF2), *(int *)(m + 0xF6), *(int *)(m + 0xFA),
		 *(float *)(m + 0x10E), *(float *)(m + 0x112), *(float *)(m + 0x116),
		 *(float *)(m + 0x11A), *(float *)(m + 0x11E), *(float *)(m + 0x122),
		 *(int *)(m + 0x15A), *(int *)(m + 0x15E), *(int *)(m + 0x152), *(int *)(m + 0x156));
	{	/* the board object's calibrated five (controls manager +0xC90) */
		DWORD app = *(volatile DWORD *)0x519ED4, cm = app ? *(DWORD *)(app + 0x3C) : 0, rio = cm ? *(DWORD *)(cm + 0xC90) : 0;
		if (rio) snprintf(line + strlen(line), sizeof line - strlen(line), " | rio %.2f %.2f %.2f %.2f %.2f",
				  *(float *)(rio + 0x1067), *(float *)(rio + 0x106B), *(float *)(rio + 0x106F),
				  *(float *)(rio + 0x1073), *(float *)(rio + 0x1077));
		if (rio) {	/* the throttle's calibrator (+0x10AB): seen, offset, lo, hi, ?, dead, max, min */
			int *c = *(int **)(rio + 0x10AB);
			if (c) snprintf(line + strlen(line), sizeof line - strlen(line), " | cal %d %d %d %d %d %d %d %d",
					c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8]);
		}
	}
	if (strcmp(line, was)) { strcpy(was, line); say("%s", line); }
}

static DWORD WINAPI rio_main(LPVOID p)
{
	DWORD scanned = 0, last = GetTickCount();
	int dead = cfg_int("joy", "deadzone", 4) * 10;
	int kthrottle = 0;			/* the keys' throttle, 0..1000 */
	int cfg_ramp = cfg_int("keys", "throttle_ms", 400);	/* shut to open on W: 0.4 s */
	if (cfg_ramp < 50) cfg_ramp = 50;
	int i, a;

	controls_load();
	for (;;) {
		int v[A_N], f = focused();
		DWORD now = GetTickCount();
		LONG t = g_test_at;

		/* (every 10 ms: the board's report is the input's delay - the game
		 * reads it each frame, 17 ms at 60 a second) */
		Sleep(10);
		if (!g_running) continue;
		if (t && (LONG)(now - (DWORD)t) >= 0) {
			uint8_t off = 0;
			InterlockedExchange(&g_test_at, 0);
			rio_packet(0x8C, &off, 1);
			say("board out of test mode");
		}
		if (g_bot) f = 0;
		if (!g_bot && (!scanned || now - scanned > 2000)) {
			joy_scan();
			for (a = 0; a < A_N; a++) g_jaxis[a].idx = jdev_find(g_jaxis[a].dev);
			for (i = 0; i < NBTN; i++) g_jbtn[i].idx = jdev_find(g_jbtn[i].dev);
			scanned = now;
		}
		for (i = 0; i < JMAX; i++) {
			if (!g_jd[i].ok) continue;
			g_jd[i].st.dwSize = sizeof g_jd[i].st;
			g_jd[i].st.dwFlags = JOY_RETURNALL;
			if (joyGetPosEx((UINT)i, &g_jd[i].st) != JOYERR_NOERROR) g_jd[i].ok = 0;
		}

		/* The keys: W/S open and close the throttle (X shuts it), A/D the
		 * stick left and right, the arrows up and down, Q/E the pedals. */
		if (f) {
			int step = (int)(now - last) * 1000 / cfg_ramp;	/* end to end in [keys] throttle_ms */
			if (key('W')) kthrottle += step;
			if (key('S')) kthrottle -= step;
			if (key('X')) kthrottle = 0;
			if (kthrottle < 0) kthrottle = 0;
			if (kthrottle > 1000) kthrottle = 1000;
		}
		last = now;
		for (a = 0; a < A_N; a++) {
			int x = joy_axis(&g_jaxis[a]), u;	/* 0..1000, -1: none */
			if (a == A_THROTTLE) {
				u = x >= 0 ? (x <= dead ? 0 : (x - dead) * 1000 / (1000 - dead)) : 0;
				if (kthrottle > u) u = kthrottle;
			} else if (a == A_PEDAL_L || a == A_PEDAL_R) {
				u = x >= 0 ? x : 0;
				if (f && key(a == A_PEDAL_L ? 'Q' : 'E')) u = 1000;
			} else {
				int c = x >= 0 ? x * 2 - 1000 : 0;	/* -1000..1000 */
				if (c > -dead && c < dead) c = 0;
				if (f && a == A_STICK_X) { if (key('A')) c = -1000; if (key('D')) c = 1000; }
				if (f && a == A_STICK_Y) { if (key(VK_UP)) c = -1000; if (key(VK_DOWN)) c = 1000; }
				u = (c + 1000) / 2;
			}
			if (g_bot) u = now - g_bot_at < 1000 ? (int)g_bot_v[a] : a >= A_STICK_Y ? 500 : 0;
			/* The lever counts down as it opens: the game negates it
			 * (the throttle's calibrator, 0x453340, moved its zero up
			 * as our count rose, and the throttle stayed shut). Shut is
			 * the top of its travel - sent first, so it is rest. */
			if (a == A_THROTTLE) u = 1000 - u;
			if (g_inv[a]) u = 1000 - u;
			v[a] = A_LO[a] + u * (A_HI[a] - A_LO[a]) / 1000;
		}
		/* Only on a change, or every 500 ms (the game resets a board silent
		 * for 2.8 s): it reads the line into a buffer of its own, which a
		 * report every 10 ms filled while it loaded the gauge screens -
		 * "RX Buffer Full @ 2!", and it stopped. */
		{
			static int sent[A_N] = { -99999 };
			static DWORD sent_at;
			if (memcmp(sent, v, sizeof sent) || now - sent_at >= 500) {
				rio_analog(v);
				memcpy(sent, v, sizeof sent);
				sent_at = now;
			}
		}
		if (cfg_int("rio", "trace", 0)) mapper_trace();
		{	/* (what the board says, when it changes) */
			static int was[A_N] = { -9999 };
			if (memcmp(was, v, sizeof was)) {
				memcpy(was, v, sizeof was);
				say("analog: throttle %d, pedals %d %d, stick Y %d X %d", v[0], v[1], v[2], v[3], v[4]);
			}
		}
		for (i = 0; i < NBTN; i++) {
			int h = (f && g_kbtn[i] && key(g_kbtn[i])) || joy_held(&g_jbtn[i]);
			if (g_bot) h = now - g_bot_at < 1000 && (g_bot_b[i / 8] >> (i % 8) & 1);
			if (h != g_held[i]) { g_held[i] = h; rio_button(i, h); }
		}
	}
	return 0;
}

/* ------------------------------------------------ the game's serial calls */

#define OURS(h) ((h) && ((h) == g_rio_h || (h) == g_sink_h))
#define SINK(h) ((h) && (h) == g_sink_h)

typedef HANDLE (WINAPI *CFA_t)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef BOOL (WINAPI *RF_t)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI *WF_t)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI *GOR_t)(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);
typedef BOOL (WINAPI *WCE_t)(HANDLE, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI *HDW_t)(HANDLE, DWORD);
typedef BOOL (WINAPI *HDCB_t)(HANDLE, LPDCB);
typedef BOOL (WINAPI *HCT_t)(HANDLE, LPCOMMTIMEOUTS);
typedef BOOL (WINAPI *TCC_t)(HANDLE, char);
typedef BOOL (WINAPI *CH_t)(HANDLE);
static CFA_t o_CreateFileA; static RF_t o_ReadFile; static WF_t o_WriteFile;
static void plasma_feed(const uint8_t *b, DWORD n);
static void plasma_open(void);
static GOR_t o_GetOverlappedResult; static WCE_t o_WaitCommEvent;
static HDW_t o_SetCommMask, o_PurgeComm, o_EscapeCommFunction;
static HDCB_t o_SetCommState; static HCT_t o_SetCommTimeouts; static TCC_t o_TransmitCommChar;
static CH_t o_CloseHandle;

static int com_port(const char *f)
{
	const char *p = f;
	if (!f) return 0;
	if (!strncmp(p, "\\\\.\\", 4)) p += 4;
	return (p[0] == 'C' || p[0] == 'c') && (p[1] == 'O' || p[1] == 'o') &&
	       (p[2] == 'M' || p[2] == 'm') && isdigit((unsigned char)p[3]) ? atoi(p + 3) : 0;
}

static HANDLE WINAPI i_CreateFileA(LPCSTR f, DWORD acc, DWORD sh, LPSECURITY_ATTRIBUTES sa,
				   DWORD cd, DWORD fl, HANDLE t)
{
	int port = com_port(f);

	if (!port || !cfg_int("rio", "enabled", 1)) return o_CreateFileA(f, acc, sh, sa, cd, fl, t);
	if (port == cfg_int("rio", "port", 1)) {
		if (!g_rio_h) {
			g_rio_h = CreateEventA(NULL, TRUE, FALSE, NULL);
			CreateThread(NULL, 0, rio_main, NULL, 0, NULL);
		}
		InterlockedExchange(&g_running, 1);
		say("the game opened %s: the board answers", f);
		return g_rio_h;
	}
	if (!g_sink_h) g_sink_h = CreateEventA(NULL, TRUE, FALSE, NULL);
	plasma_open();
	say("the game opened %s: the plasma sign (L4PLASMA); the virtual sign answers", f);
	return g_sink_h;
}

static BOOL WINAPI i_ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov)
{
	DWORD k = 0;

	if (!OURS(h)) return o_ReadFile(h, buf, n, got, ov);
	if (!SINK(h)) {
		EnterCriticalSection(&g_rio_lock);
		while (k < n && q_count()) {
			((uint8_t *)buf)[k++] = g_q[g_head];
			g_head = (g_head + 1) % RIO_Q;
		}
		LeaveCriticalSection(&g_rio_lock);
	}
	if (got) *got = k;
	if (ov) { ov->Internal = 0; ov->InternalHigh = k; SetEvent(ov->hEvent); }
	return TRUE;
}

static BOOL WINAPI i_WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD put, LPOVERLAPPED ov)
{
	if (!OURS(h)) return o_WriteFile(h, buf, n, put, ov);
	if (!SINK(h)) rio_from_game(buf, n);
	else {
		plasma_feed(buf, n);
		if (cfg_int("plasma", "trace", 0)) {
		char hex[3 * 48 + 1];
		DWORD i;
		int k = 0;
		for (i = 0; i < n && i < 48; i++) k += sprintf(hex + k, " %02X", ((const uint8_t *)buf)[i]);
		say("[plasma] %lu:%s", (unsigned long)n, hex);
		}
	}
	if (put) *put = n;
	if (ov) { ov->Internal = 0; ov->InternalHigh = n; SetEvent(ov->hEvent); }
	return TRUE;
}

static BOOL WINAPI i_GetOverlappedResult(HANDLE h, LPOVERLAPPED ov, LPDWORD n, BOOL wait)
{
	if (!OURS(h)) return o_GetOverlappedResult(h, ov, n, wait);
	if (n) *n = ov ? (DWORD)ov->InternalHigh : 0;
	return TRUE;
}

static BOOL WINAPI i_WaitCommEvent(HANDLE h, LPDWORD mask, LPOVERLAPPED ov)
{
	if (!OURS(h)) return o_WaitCommEvent(h, mask, ov);
	if (SINK(h)) {
		if (ov) { SetLastError(ERROR_IO_PENDING); return FALSE; }	/* nothing, ever */
		if (mask) *mask = 0;
		return TRUE;
	}
	EnterCriticalSection(&g_rio_lock);
	if (ov) ResetEvent(ov->hEvent);
	if (q_count() || !ov) {
		if (mask) *mask = EV_RXCHAR;
		if (ov) { ov->Internal = 0; ov->InternalHigh = 0; SetEvent(ov->hEvent); }
		LeaveCriticalSection(&g_rio_lock);
		return TRUE;
	}
	g_wait_ov = ov;
	g_wait_mask = mask;
	LeaveCriticalSection(&g_rio_lock);
	SetLastError(ERROR_IO_PENDING);
	return FALSE;
}

/* A pending WaitCommEvent completes (mask 0) when the mask changes; the
 * game's reader relies on it to stop. */
static BOOL WINAPI i_SetCommMask(HANDLE h, DWORD m)
{
	if (!OURS(h)) return o_SetCommMask(h, m);
	if (h == g_rio_h) {
		EnterCriticalSection(&g_rio_lock);
		if (g_wait_ov) {
			if (g_wait_mask) *g_wait_mask = 0;
			g_wait_ov->Internal = 0;
			g_wait_ov->InternalHigh = 0;
			SetEvent(g_wait_ov->hEvent);
			g_wait_ov = NULL;
			g_wait_mask = NULL;
		}
		LeaveCriticalSection(&g_rio_lock);
	}
	return TRUE;
}

static BOOL WINAPI i_PurgeComm(HANDLE h, DWORD f) { return OURS(h) ? TRUE : o_PurgeComm(h, f); }
static BOOL WINAPI i_EscapeCommFunction(HANDLE h, DWORD f)
{
	if (!OURS(h)) return o_EscapeCommFunction(h, f);
	if (h == g_rio_h && f == CLRDTR) say("the game reset the board (DTR)");
	return TRUE;
}
static BOOL WINAPI i_SetCommState(HANDLE h, LPDCB d) { return OURS(h) ? TRUE : o_SetCommState(h, d); }
static BOOL WINAPI i_SetCommTimeouts(HANDLE h, LPCOMMTIMEOUTS t) { return OURS(h) ? TRUE : o_SetCommTimeouts(h, t); }
static BOOL WINAPI i_TransmitCommChar(HANDLE h, char c) { return OURS(h) ? TRUE : o_TransmitCommChar(h, c); }
static BOOL WINAPI i_CloseHandle(HANDLE h)
{
	if (!OURS(h)) return o_CloseHandle(h);
	if (h == g_rio_h) { InterlockedExchange(&g_running, 0); say("the game closed the board's port"); }
	return TRUE;
}

#include "displays.h"

/* ------------------------------------------------ frame timing
 *
 * [view] fps=1: the game's frames, counted at IDirect3DDevice9::Present
 * (vtable slot 17, reached through IDirect3D9::CreateDevice, slot 16), and
 * every 5 s the rate and the longest gap between two frames. */
#define VMON_BASE 0x7E570000u
static UINT g_real_adapters;
static int g_vmons, g_vw = 640, g_vh = 480;
static int g_vsz[8][2];			/* each virtual monitor's size: [displays] sizes */
#define VW(k) (g_vsz[k][0] ? g_vsz[k][0] : g_vw)
#define VH(k) (g_vsz[k][1] ? g_vsz[k][1] : g_vh)
#define VAD(a) ((a) >= g_real_adapters && (a) < g_real_adapters + (UINT)g_vmons)
#define REAL(a) (VAD(a) ? 0 : (a))
typedef void *(WINAPI *D3DC9_t)(UINT);
typedef HRESULT (WINAPI *CDEV_t)(void *, UINT, int, HWND, DWORD, void *, void **);
typedef HRESULT (WINAPI *PRES_t)(void *, const RECT *, const RECT *, HWND, const void *);
static D3DC9_t o_Direct3DCreate9;
static int cfg_fps;
typedef HRESULT (WINAPI *CASC_t)(void *, void *, void **);
static CASC_t o_CreateAdditionalSwapChain;
static void pp_say(const char *what, const void *pp)
{
	const DWORD *p = (const DWORD *)pp;
	if (p) say("%s: %lux%lu format %lu, window %08lX, windowed %lu, swap %lu", what,
		   (unsigned long)p[0], (unsigned long)p[1], (unsigned long)p[2], (unsigned long)p[7],
		   (unsigned long)p[8], (unsigned long)p[6]);
}
static HRESULT WINAPI i_CreateAdditionalSwapChain(void *dev, void *pp, void **sc)
{
	pp_say("Direct3D 9 additional swap chain", pp);
	return o_CreateAdditionalSwapChain(dev, pp, sc);
}
static CDEV_t o_CreateDevice;
static PRES_t o_Present;

/* The devices on the virtual monitors, and what each one is: the radar's
 * 640x480, the MFD card's 1280x480. */
#define VDEV_MAX 4
static struct vdev { void *dev; int mfd; void *sys; struct dev d; } g_vdev[VDEV_MAX];
typedef ULONG (WINAPI *REL_t)(void *);
typedef HRESULT (WINAPI *GBB_t)(void *, UINT, UINT, int, void **);
typedef HRESULT (WINAPI *GRTD_t)(void *, void *, void *);
typedef HRESULT (WINAPI *COPS_t)(void *, UINT, UINT, int, int, void **, void *);
typedef HRESULT (WINAPI *LR_t)(void *, void *, const RECT *, DWORD);
typedef HRESULT (WINAPI *UR_t)(void *);
#define VT(o, i) ((*(void ***)(o))[i])

/* A virtual monitor's frame, read back: its back buffer to system memory
 * (GetRenderTargetData), then to 32-bit pixels - X8R8G8B8, as the game's
 * devices are. */
static void vdev_capture(struct vdev *v)
{
	void *bb = NULL;
	struct { int pitch; void *bits; } lr;
	DWORD y;

	if (((GBB_t)VT(v->dev, 18))(v->dev, 0, 0, 0, &bb) != 0 || !bb) return;
	if (!v->sys && ((COPS_t)VT(v->dev, 36))(v->dev, v->d.w, v->d.h, 22, 2, &v->sys, NULL) != 0) v->sys = NULL;
	if (v->sys && ((GRTD_t)VT(v->dev, 32))(v->dev, bb, v->sys) == 0 &&
	    ((LR_t)VT(v->sys, 13))(v->sys, &lr, NULL, 0x10 /* READONLY */) == 0) {
		if (!v->d.rgb) v->d.rgb = malloc((size_t)v->d.w * v->d.h * 4);
		if (v->d.rgb)
			for (y = 0; y < v->d.h; y++)
				memcpy(v->d.rgb + y * v->d.w, (uint8_t *)lr.bits + (size_t)y * lr.pitch, v->d.w * 4);
		((UR_t)VT(v->sys, 14))(v->sys);
	}
	((REL_t)VT(bb, 2))(bb);
	if (!v->d.rgb) return;
	if (v->mfd) { mfd_present(&v->d); stream_offer(&v->d); }
	else radar_present(&v->d);
}

static HRESULT WINAPI i_Present(void *dev, const RECT *a, const RECT *b, HWND w, const void *r)
{
	static LARGE_INTEGER f, last, since;
	static unsigned n;
	static double worst;
	LARGE_INTEGER now;
	HRESULT hr;
	int i;

	for (i = 0; i < VDEV_MAX; i++)
		if (g_vdev[i].dev == dev) {
			vdev_capture(&g_vdev[i]);
			return o_Present(dev, a, b, w, r);
		}
	hr = o_Present(dev, a, b, w, r);
	plasma_draw();
	if (!cfg_fps) return hr;

	QueryPerformanceCounter(&now);
	if (!f.QuadPart) { QueryPerformanceFrequency(&f); since = last = now; return hr; }
	{
		double gap = (double)(now.QuadPart - last.QuadPart) * 1000.0 / f.QuadPart;
		if (gap > worst) worst = gap;
	}
	last = now;
	n++;
	if (now.QuadPart - since.QuadPart >= 5 * f.QuadPart) {
		double secs = (double)(now.QuadPart - since.QuadPart) / f.QuadPart;
		say("frames: %.1f a second, longest gap %.0f ms", n / secs, worst);
		n = 0; worst = 0; since = now;
	}
	return hr;
}

static void vt_patch(void *obj, int slot, void *hook, void **orig)
{
	void **vt = *(void ***)obj;
	DWORD old;
	if (vt[slot] == hook) return;
	*orig = vt[slot];
	VirtualProtect(&vt[slot], sizeof(void *), PAGE_READWRITE, &old);
	vt[slot] = hook;
	VirtualProtect(&vt[slot], sizeof(void *), old, &old);
}

/* [view] draw=0: nothing is drawn (a CPU racer's copy, which nobody sees):
 * the draws and clears answered as done. (Direct3D's null device, NULLREF,
 * the game does not survive.) */
static HRESULT WINAPI n_Clear(void *d, DWORD n, const void *r, DWORD f, DWORD c, float z, DWORD s) { return 0; }
static HRESULT WINAPI n_DrawPrimitive(void *d, int t, UINT a, UINT n) { return 0; }
static HRESULT WINAPI n_DrawIndexedPrimitive(void *d, int t, INT b, UINT m, UINT v, UINT s, UINT n) { return 0; }
static HRESULT WINAPI n_DrawPrimitiveUP(void *d, int t, UINT n, const void *v, UINT s) { return 0; }
static HRESULT WINAPI n_DrawIndexedPrimitiveUP(void *d, int t, UINT m, UINT v, UINT n, const void *i, int f, const void *p, UINT s) { return 0; }

static DWORD q_window(const void *pp) { return ((const DWORD *)pp)[7]; }
static HRESULT WINAPI i_CreateDevice(void *d3d, UINT ad, int type, HWND w, DWORD fl, void *pp, void **dev)
{
	HRESULT hr = -1;
	UINT asked = ad;
	int draw = cfg_int("view", "draw", 1);
	if (VAD(ad)) ad = 0;
	if (pp && !draw) { ((DWORD *)pp)[0] = 64; ((DWORD *)pp)[1] = 48; }
	if (pp && cfg_int("displays", "windowed", 1)) {	/* (every screen a window of the desktop) */
		DWORD *q = (DWORD *)pp;
		if (!q[8]) {
			q[8] = 1; q[12] = 0; q[2] = 0;
			say("Direct3D 9: adapter %u's full screen made a window", asked);
			/* The main view at the desktop's size rather than the
			 * 800x600 it asked for ([displays] main_size = 0 keeps it). */
			if (!VAD(asked) && cfg_int("displays", "main_size", 1)) {
				q[0] = GetSystemMetrics(SM_CXSCREEN);
				q[1] = GetSystemMetrics(SM_CYSCREEN);
			}
		}
	}
	pp_say(asked == ad ? "  asked" : "  asked (virtual adapter)", pp);
	{
		char t[128] = "";
		RECT r = { 0 };
		if (w) { GetWindowTextA(w, t, sizeof t); GetWindowRect(w, &r); }
		say("  for adapter %u: window %p '%s' at %ld,%ld %ldx%ld", asked, (void *)w, t, r.left, r.top, r.right - r.left, r.bottom - r.top);
	}
	/* The game asks for software vertex processing (0x20): every vertex
	 * transformed on the CPU, a 2012 pod's choice. [view] hwvp=1 (the
	 * default) asks the card (0x40), and falls back if it will not. */
	if ((fl & 0x20) && cfg_int("view", "hwvp", 1)) {
		hr = o_CreateDevice(d3d, ad, type, w, (fl & ~0x20u) | 0x40, pp, dev);
		if (hr == 0) { fl = (fl & ~0x20u) | 0x40; say("Direct3D 9: hardware vertex processing"); }
		else say("Direct3D 9: hardware vertex processing refused (%08lX); the game's own", (unsigned long)hr);
	}
	if (hr != 0) hr = o_CreateDevice(d3d, ad, type, w, fl, pp, dev);
	if (hr == 0 && dev && *dev) {
		DWORD interval = pp ? *(DWORD *)((BYTE *)pp + 52) : 0;	/* PresentationInterval */
		say("Direct3D 9 device on adapter %u: behaviour %08lX, present interval %08lX", ad, (unsigned long)fl, (unsigned long)interval);
		pp_say("  its back buffer", pp);
		vt_patch(*dev, 13, (void *)i_CreateAdditionalSwapChain, (void **)&o_CreateAdditionalSwapChain);
		cfg_fps = cfg_int("view", "fps", 0);
		if (VAD(asked) && pp) {		/* a pod screen: its frames to our windows */
			int k;
			for (k = 0; k < VDEV_MAX && g_vdev[k].dev; k++)
				;
			if (k < VDEV_MAX) {
				const DWORD *q = (const DWORD *)pp;
				g_vdev[k].dev = *dev;
				g_vdev[k].d.w = q[0]; g_vdev[k].d.h = q[1];
				g_vdev[k].mfd = q[0] >= 1000;
				say("  -> the %s (%lux%lu)", g_vdev[k].mfd ? "MFDs" : "radar", (unsigned long)q[0], (unsigned long)q[1]);
			}
			{	/* the game's own window for it is not shown: ours are */
				HWND gw = (HWND)(ULONG_PTR)q_window(pp);
				if (gw) ShowWindow(gw, SW_HIDE);
			}
		}
		if (!draw) {
			void *was;
			vt_patch(*dev, 43, (void *)n_Clear, &was);
			vt_patch(*dev, 81, (void *)n_DrawPrimitive, &was);
			vt_patch(*dev, 82, (void *)n_DrawIndexedPrimitive, &was);
			vt_patch(*dev, 83, (void *)n_DrawPrimitiveUP, &was);
			vt_patch(*dev, 84, (void *)n_DrawIndexedPrimitiveUP, &was);
			say("  nothing is drawn on it");
		}
		vt_patch(*dev, 17, (void *)i_Present, (void **)&o_Present);
	}
	return hr;
}

/* ---- [displays] virtual=N: the pod's other screens, as monitors that are
 * not there. The game gives its gauges (the secondary screen, the MFDs) a
 * monitor each only when it is not windowed and has three or more
 * (0x466AB0), from IDirect3D9's adapters (GetAdapterCount, GetAdapterMonitor)
 * and GetMonitorInfoW. Adapters past the real ones are these: each answered
 * as the real first adapter, its monitor a made-up one to the right of the
 * desktop, [displays] w x h (640 x 480). */
typedef UINT (WINAPI *GAC_t)(void *);
typedef HRESULT (WINAPI *GAI_t)(void *, UINT, DWORD, void *);
typedef UINT (WINAPI *GAMC_t)(void *, UINT, int);
typedef HRESULT (WINAPI *EAM_t)(void *, UINT, int, UINT, void *);
typedef HRESULT (WINAPI *GADM_t)(void *, UINT, void *);
typedef HRESULT (WINAPI *CDT_t)(void *, UINT, int, int, int, BOOL);
typedef HRESULT (WINAPI *CDF_t)(void *, UINT, int, int, DWORD, int, int);
typedef HRESULT (WINAPI *CDMS_t)(void *, UINT, int, int, BOOL, int, DWORD *);
typedef HRESULT (WINAPI *CDSM_t)(void *, UINT, int, int, int, int);
typedef HRESULT (WINAPI *CDFC_t)(void *, UINT, int, int, int);
typedef HRESULT (WINAPI *GDC_t)(void *, UINT, int, void *);
typedef HMONITOR (WINAPI *GAMo_t)(void *, UINT);
static GAC_t o_GetAdapterCount; static GAI_t o_GetAdapterIdentifier; static GAMC_t o_GetAdapterModeCount;
static EAM_t o_EnumAdapterModes; static GADM_t o_GetAdapterDisplayMode; static CDT_t o_CheckDeviceType;
static CDF_t o_CheckDeviceFormat; static CDMS_t o_CheckDeviceMultiSampleType; static CDSM_t o_CheckDepthStencilMatch;
static CDFC_t o_CheckDeviceFormatConversion; static GDC_t o_GetDeviceCaps; static GAMo_t o_GetAdapterMonitor;
static UINT WINAPI i_GetAdapterCount(void *d) { g_real_adapters = o_GetAdapterCount(d); return g_real_adapters + g_vmons; }
static HRESULT WINAPI i_GetAdapterIdentifier(void *d, UINT a, DWORD f, void *id) { return o_GetAdapterIdentifier(d, REAL(a), f, id); }
static UINT WINAPI i_GetAdapterModeCount(void *d, UINT a, int fmt) { return VAD(a) ? 1 : o_GetAdapterModeCount(d, a, fmt); }
static HRESULT WINAPI i_EnumAdapterModes(void *d, UINT a, int fmt, UINT m, void *mode)
{
	if (!VAD(a)) return o_EnumAdapterModes(d, a, fmt, m, mode);
	((UINT *)mode)[0] = VW(a - g_real_adapters); ((UINT *)mode)[1] = VH(a - g_real_adapters); ((UINT *)mode)[2] = 60; ((UINT *)mode)[3] = fmt;
	return 0;
}
static HRESULT WINAPI i_GetAdapterDisplayMode(void *d, UINT a, void *mode)
{
	HRESULT hr = o_GetAdapterDisplayMode(d, REAL(a), mode);
	if (VAD(a) && hr == 0) { ((UINT *)mode)[0] = VW(a - g_real_adapters); ((UINT *)mode)[1] = VH(a - g_real_adapters); }
	return hr;
}
static HRESULT WINAPI i_CheckDeviceType(void *d, UINT a, int t, int f1, int f2, BOOL w) { return o_CheckDeviceType(d, REAL(a), t, f1, f2, w); }
static HRESULT WINAPI i_CheckDeviceFormat(void *d, UINT a, int t, int f, DWORD u, int r, int c) { return o_CheckDeviceFormat(d, REAL(a), t, f, u, r, c); }
static HRESULT WINAPI i_CheckDeviceMultiSampleType(void *d, UINT a, int t, int f, BOOL w, int m, DWORD *q) { return o_CheckDeviceMultiSampleType(d, REAL(a), t, f, w, m, q); }
static HRESULT WINAPI i_CheckDepthStencilMatch(void *d, UINT a, int t, int f1, int f2, int f3) { return o_CheckDepthStencilMatch(d, REAL(a), t, f1, f2, f3); }
static HRESULT WINAPI i_CheckDeviceFormatConversion(void *d, UINT a, int t, int f1, int f2) { return o_CheckDeviceFormatConversion(d, REAL(a), t, f1, f2); }
static HRESULT WINAPI i_GetDeviceCaps(void *d, UINT a, int t, void *caps)
{
	HRESULT hr = o_GetDeviceCaps(d, REAL(a), t, caps);
	if (hr == 0 && VAD(a)) { ((UINT *)caps)[0x4C / 4] = a; ((UINT *)caps)[0x48 / 4] = a; ((UINT *)caps)[0x44 / 4] = 0; }
	return hr;
}
static HMONITOR WINAPI i_GetAdapterMonitor(void *d, UINT a)
{
	return VAD(a) ? (HMONITOR)(ULONG_PTR)(VMON_BASE + (a - g_real_adapters)) : o_GetAdapterMonitor(d, a);
}

typedef BOOL (WINAPI *GMIW_t)(HMONITOR, LPMONITORINFO);
static GMIW_t o_GetMonitorInfoW;
static BOOL WINAPI i_GetMonitorInfoW(HMONITOR m, LPMONITORINFO mi)
{
	ULONG_PTR k = (ULONG_PTR)m - VMON_BASE;
	if (k < (ULONG_PTR)g_vmons && mi) {
		int x = GetSystemMetrics(SM_CXSCREEN), j;
		for (j = 0; j < (int)k; j++) x += VW(j);
		SetRect(&mi->rcMonitor, x, 0, x + VW(k), VH(k));
		mi->rcWork = mi->rcMonitor;
		mi->dwFlags = 0;
		if (mi->cbSize >= sizeof(MONITORINFOEXW)) swprintf(((MONITORINFOEXW *)mi)->szDevice, 32, L"\\\\.\\RP4VIRTUAL%d", (int)k + 1);
		return TRUE;
	}
	return o_GetMonitorInfoW(m, mi);
}

static void *WINAPI i_Direct3DCreate9(UINT v)
{
	void *d3d = o_Direct3DCreate9(v);
	if (d3d) vt_patch(d3d, 16, (void *)i_CreateDevice, (void **)&o_CreateDevice);
	if (d3d && g_vmons) {
		vt_patch(d3d, 4, (void *)i_GetAdapterCount, (void **)&o_GetAdapterCount);
		vt_patch(d3d, 5, (void *)i_GetAdapterIdentifier, (void **)&o_GetAdapterIdentifier);
		vt_patch(d3d, 6, (void *)i_GetAdapterModeCount, (void **)&o_GetAdapterModeCount);
		vt_patch(d3d, 7, (void *)i_EnumAdapterModes, (void **)&o_EnumAdapterModes);
		vt_patch(d3d, 8, (void *)i_GetAdapterDisplayMode, (void **)&o_GetAdapterDisplayMode);
		vt_patch(d3d, 9, (void *)i_CheckDeviceType, (void **)&o_CheckDeviceType);
		vt_patch(d3d, 10, (void *)i_CheckDeviceFormat, (void **)&o_CheckDeviceFormat);
		vt_patch(d3d, 11, (void *)i_CheckDeviceMultiSampleType, (void **)&o_CheckDeviceMultiSampleType);
		vt_patch(d3d, 12, (void *)i_CheckDepthStencilMatch, (void **)&o_CheckDepthStencilMatch);
		vt_patch(d3d, 13, (void *)i_CheckDeviceFormatConversion, (void **)&o_CheckDeviceFormatConversion);
		vt_patch(d3d, 14, (void *)i_GetDeviceCaps, (void **)&o_GetDeviceCaps);
		vt_patch(d3d, 15, (void *)i_GetAdapterMonitor, (void **)&o_GetAdapterMonitor);
		g_real_adapters = o_GetAdapterCount(d3d);
	}
	return d3d;
}

/* ------------------------------------------------ several copies on one PC
 *
 * [net] address=A: this copy is the pod at A. The game listens on every
 * address (1501 for the console, 1502 for the other racers) and finds itself
 * in the egg by the PC's own addresses, so a second copy could neither
 * listen nor know which racer is its own. With this it listens on A alone,
 * calls the others from A - they know a caller by its address - and is told
 * the PC has no address but A.
 *
 * CPU racers and real pods: the console's PC runs the CPU racers' copies, at
 * 127.0.0.11 and on, which is how the egg names them on every pod. They come
 * last in it, and the game has the later racers call the earlier, so no pod
 * ever has to call one. A call from 127.0.0.(10+k) to another PC goes out
 * from port CPU_PORT + 64k and on; every pod's copy of this file takes a
 * caller from such a port for the racer at 127.0.0.(10+k). */
#define CPU_PORT 21000
#define CPU_MAX 16
#define LOCAL(ip) ((ntohl(ip) >> 8) == 0x7F0000)		/* 127.0.0.x */
typedef int (WINAPI *BIND_t)(SOCKET, const struct sockaddr *, int);
typedef struct hostent *(WINAPI *GHBN_t)(const char *);
static BIND_t o_bind, o_connect;
typedef int (WINAPI *GPN_t)(SOCKET, struct sockaddr *, int *);
static GPN_t o_getpeername;
static GHBN_t o_gethostbyname;

static int WINAPI i_bind(SOCKET s, const struct sockaddr *a, int n)
{
	struct sockaddr_in b = *(const struct sockaddr_in *)a;
	int r;

	if (b.sin_addr.s_addr == INADDR_ANY) b.sin_addr = g_net_ip;
	r = o_bind(s, (struct sockaddr *)&b, sizeof b);
	say("net: listening on %s:%d: %s", inet_ntoa(b.sin_addr), ntohs(b.sin_port), r ? "refused" : "ok");
	return r;
}

static int WINAPI i_connect(SOCKET s, const struct sockaddr *a, int n)
{
	struct sockaddr_in b;
	const struct sockaddr_in *to = (const struct sockaddr_in *)a;
	int r;

	memset(&b, 0, sizeof b);
	b.sin_family = AF_INET;
	if (LOCAL(g_net_ip.s_addr) && !LOCAL(to->sin_addr.s_addr)) {	/* (a CPU racer, a pod) */
		/* A port just used to call the same pod stays taken for minutes, and the
		 * race would not start: each race has 8 of its own ([net] turn, counted
		 * by the console), and a call ends without holding its port. */
		static int next = -1;
		struct linger off = { 1, 0 };
		int k = (int)(ntohl(g_net_ip.s_addr) & 0xFF) - 10, i;
		if (next < 0) next = 8 * (cfg_int("net", "turn", (int)(GetTickCount() / 1000)) & 7);
		setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&off, sizeof off);
		for (i = 0; i < 64; i++) {
			b.sin_port = htons((u_short)(CPU_PORT + 64 * k + next++ % 64));
			if (!o_bind(s, (struct sockaddr *)&b, sizeof b)) break;
		}
	} else {
		b.sin_addr = g_net_ip;
		o_bind(s, (struct sockaddr *)&b, sizeof b);
	}
	r = o_connect(s, a, n);
	{ int e = WSAGetLastError();
	  say("net: calling %s:%d: %d", inet_ntoa(to->sin_addr), ntohs(to->sin_port), r ? e : 0);
	  WSASetLastError(e); }
	return r;
}

static int WINAPI i_getpeername(SOCKET s, struct sockaddr *a, int *n)
{
	int r = o_getpeername(s, a, n);
	struct sockaddr_in *f = (struct sockaddr_in *)a;
	int k = r ? 0 : (ntohs(f->sin_port) - CPU_PORT) / 64;

	if (k >= 1 && k <= CPU_MAX && !(LOCAL(f->sin_addr.s_addr) && f->sin_addr.s_addr != htonl(INADDR_LOOPBACK))) {
		say("net: %s:%d is CPU racer %d", inet_ntoa(f->sin_addr), ntohs(f->sin_port), k);
		f->sin_addr.s_addr = htonl(0x7F00000A + k);
	}
	return r;
}

static struct hostent *WINAPI i_gethostbyname(const char *name)
{
	static char *list[2] = { (char *)&g_net_ip, NULL }, *none[1] = { NULL };
	static struct hostent h = { (char *)"rp4", none, AF_INET, 4, list };
	return &h;
}

/* [view] hide=1: no window, no cursor, no sound - a CPU racer's copy.
 * [sound] mute=1: the sound alone. */
typedef HWND (WINAPI *CWEW_t)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef BOOL (WINAPI *SW_t)(HWND, int);
typedef BOOL (WINAPI *SCP_t)(int, int);
typedef int (WINAPI *SC_t)(BOOL);
typedef char (__cdecl *MCC_t)(void *);
static CWEW_t o_CreateWindowExW; static SW_t o_ShowWindow; static SCP_t o_SetCursorPos; static SC_t o_ShowCursor;
static MCC_t o_alcMakeContextCurrent;
static HWND WINAPI i_CreateWindowExW(DWORD ex, LPCWSTR c, LPCWSTR t, DWORD st, int x, int y, int w, int h, HWND p, HMENU m, HINSTANCE i, LPVOID l)
{
	return o_CreateWindowExW(ex | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c, t, st & ~WS_VISIBLE, x, y, w, h, p, m, i, l);
}
static BOOL WINAPI i_ShowWindow(HWND w, int how) { return o_ShowWindow(w, SW_HIDE); }
static BOOL WINAPI i_SetCursorPos(int x, int y) { return TRUE; }
static int WINAPI i_ShowCursor(BOOL on) { return on ? 1 : -1; }
static char __cdecl i_alcMakeContextCurrent(void *ctx)
{
	char r = o_alcMakeContextCurrent(ctx);
	void (__cdecl *gain)(int, float) = (void *)GetProcAddress(GetModuleHandleA("OpenAL32.dll"), "alListenerf");
	if (ctx && gain) { gain(0x100A, 0.0f); say("sound: muted"); }
	return r;
}

/* Point one import of the game's executable at our function. */
static void iat_hook(const char *dll, const char *fn, void *hook, void **orig)
{
	BYTE *base = (BYTE *)GetModuleHandleA(NULL);
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
	IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dd->VirtualAddress);

	for (; d->Name; d++) {
		IMAGE_THUNK_DATA *names, *slots;
		if (_stricmp((char *)(base + d->Name), dll)) continue;
		names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
		slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
		for (; names->u1.AddressOfData; names++, slots++) {
			IMAGE_IMPORT_BY_NAME *ibn;
			DWORD old;
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {	/* (fn "#2": by number) */
				if (fn[0] != '#' || (int)IMAGE_ORDINAL(names->u1.Ordinal) != atoi(fn + 1)) continue;
			} else {
				ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
				if (strcmp((char *)ibn->Name, fn)) continue;
			}
			*orig = (void *)slots->u1.Function;
			VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
			slots->u1.Function = (ULONG_PTR)hook;
			VirtualProtect(&slots->u1.Function, sizeof(void *), old, &old);
			return;
		}
	}
	say("no import %s!%s to hook", dll, fn);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
	if (why == DLL_PROCESS_ATTACH) {
		char *s, logp[MAX_PATH];
		DisableThreadLibraryCalls(h);
		InitializeCriticalSection(&g_log_lock);
		InitializeCriticalSection(&g_rio_lock);
		GetModuleFileNameA(h, g_dir, sizeof g_dir);
		if ((s = strrchr(g_dir, '\\'))) *s = 0;
		snprintf(g_ini, sizeof g_ini, "%s\\rp4shim.ini", g_dir);
		snprintf(logp, sizeof logp, "%s\\rp4shim.log", g_dir);
		g_log = fopen(logp, "w");
		say("rp4shim: loaded into %s", GetCommandLineA());
#define HOOK(f) iat_hook("KERNEL32.dll", #f, (void *)i_##f, (void **)&o_##f)
		HOOK(CreateFileA); HOOK(ReadFile); HOOK(WriteFile); HOOK(GetOverlappedResult);
		HOOK(WaitCommEvent); HOOK(SetCommMask); HOOK(PurgeComm); HOOK(EscapeCommFunction);
		HOOK(SetCommState); HOOK(SetCommTimeouts); HOOK(TransmitCommChar); HOOK(CloseHandle);
#undef HOOK
		/* Windows' timer at 1 ms: the game paces its frames with Sleep, and
		 * at the default 15.6 ms a 60 a second frame took 16 or 31 ms by
		 * turns - 28 to 57 frames a second, the stutter. [view] timer=0
		 * leaves it. */
		if (cfg_int("view", "timer", 1)) timeBeginPeriod(1);
		g_vmons = cfg_int("displays", "virtual", 0);
		g_vw = cfg_int("displays", "w", 640); g_vh = cfg_int("displays", "h", 480);
		{	/* [displays] sizes = 640x480,1280x480: the radar's card, the MFDs' */
			char b[128], *t;
			int k = 0;
			cfg_str("displays", "sizes", "640x480,1280x480", b, sizeof b);
			for (t = strtok(b, ", "); t && k < 8; t = strtok(NULL, ", "), k++)
				sscanf(t, "%dx%d", &g_vsz[k][0], &g_vsz[k][1]);
		}
		iat_hook("WS2_32.dll", "#5", (void *)i_getpeername, (void **)&o_getpeername);
		{
			char b[64];
			cfg_str("net", "address", "", b, sizeof b);
			if (b[0]) {
				g_net_ip.s_addr = inet_addr(b);
				iat_hook("WS2_32.dll", "#2", (void *)i_bind, (void **)&o_bind);
				iat_hook("WS2_32.dll", "#4", (void *)i_connect, (void **)&o_connect);
				iat_hook("WS2_32.dll", "#52", (void *)i_gethostbyname, (void **)&o_gethostbyname);
				say("net: this copy is the pod at %s", b);
			}
		}
		if ((g_bot = cfg_int("bot", "port", 0))) CreateThread(NULL, 0, bot_main, NULL, 0, NULL);
		if (cfg_int("view", "hide", 0)) {
			iat_hook("USER32.dll", "CreateWindowExW", (void *)i_CreateWindowExW, (void **)&o_CreateWindowExW);
			iat_hook("USER32.dll", "ShowWindow", (void *)i_ShowWindow, (void **)&o_ShowWindow);
			iat_hook("USER32.dll", "SetCursorPos", (void *)i_SetCursorPos, (void **)&o_SetCursorPos);
			iat_hook("USER32.dll", "ShowCursor", (void *)i_ShowCursor, (void **)&o_ShowCursor);
		}
		if (cfg_int("view", "hide", 0) || cfg_int("sound", "mute", 0))
			iat_hook("OpenAL32.dll", "alcMakeContextCurrent", (void *)i_alcMakeContextCurrent, (void **)&o_alcMakeContextCurrent);
		if (g_vmons) iat_hook("USER32.dll", "GetMonitorInfoW", (void *)i_GetMonitorInfoW, (void **)&o_GetMonitorInfoW);
		if (cfg_int("view", "fps", 0) || cfg_int("view", "hwvp", 1) || g_vmons)
			iat_hook("d3d9.dll", "Direct3DCreate9", (void *)i_Direct3DCreate9, (void **)&o_Direct3DCreate9);
	}
	return TRUE;
}

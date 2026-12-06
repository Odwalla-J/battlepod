/* The console's own state and actions, for a console of our own (included by ddraw.c).
 *
 * The operator console - "BattleTech Console V5.07" - is MW4.exe run as the console (-ctcltype 1);
 * its screen is a shell script (resource\props.mw4: shellscripts\ConLobby.script, with
 * Multiplayer\ConLobbyMission.script for the mission's options), and everything it does to the pods
 * goes through a few natives it calls (found 6 December 2026):
 *
 *   CTCL_Get (0x40E680)        the pods: how many, their names, each one's state
 *   CTCL_Set (0x40E7A0)        an order to a pod (launch, terminate, end the mission, shut down, reboot)
 *   CTCL_DoMission (0x544410)  0 a new setup, 1 load, 2 launch
 *   CTCL_AddPlayer (0x544970)  a slot of the setup: pod or bot, name, 'Mech, skin or team, decal
 *   CTCL_GetMissionState (0x544A50)   loading or launching: 0 going on, < 0 failed, > 0 done
 *   SetNetworkMissionParamater (0x530DA0), GetLocalNetworkMissionParamater (0x5317F0) - the
 *   mission's options by number (NetParams.h), SelectNetworkScenario (0x537AA0) - the map.
 *
 * Every native is int __stdcall f(int, int, void **args). The script's engine passes a literal by
 * value in args[i] and a variable by pointer (to the int, or to the char * of a string) - and each
 * native reads its arguments as the console's script writes them (CTCL_Get's first a literal, the
 * pod a variable; CTCL_DoMission's mode a literal...), so ours are passed the same way. An output is
 * written through its pointer. The setup they make
 * is a table in MW4.exe: 0x774AF0, 0x72 bytes a player, the count at 0x775414.
 *
 * The control port (9101 on the console) takes "con ..." commands; they run on the game's thread
 * (from its frames), never the port's, and answer on the port:
 *
 *   con state                    JSON: the pods, the setup's players, the mission's options
 *   con new [PRINT REVIEW]       a new setup (CTCL_DoMission 0): print the battle report (1), the
 *                                mission review (0); the teams' camo and decals the script's defaults
 *   con add SLOT MECH SKIN DECAL MECHNAME|PILOT   a player (SLOT < 0: a bot, -SLOT its kind; MECH
 *                                the console's 'Mech index, MECHNAME its name in the console's list)
 *   con load / con launch        CTCL_DoMission 1 / 2
 *   con progress STATE           CTCL_GetMissionState (3 loading, 5 launching)
 *   con order POD ORDER          CTCL_Set OrderAppl (0 terminate, 1 end mission, 100 launch,
 *                                101 shut down, 102 reboot)
 *   con param ID VALUE           a mission option; con map N  the map; con time 0|1  day or night
 *
 * Only for this MW4.exe: each native's first bytes are checked before it is ever called. */

typedef int (__stdcall *con_native_t)(int, int, void **);
static const struct { DWORD at; BYTE sig[4]; } CON_N[] = {
	{ 0x40E680, { 0x83, 0xEC, 0x28, 0x53 } },	/* 0 CTCL_Get */
	{ 0x40E7A0, { 0x8B, 0x44, 0x24, 0x0C } },	/* 1 CTCL_Set */
	{ 0x544410, { 0x64, 0xA1, 0x00, 0x00 } },	/* 2 CTCL_DoMission */
	{ 0x544970, { 0xA1, 0x14, 0x54, 0x77 } },	/* 3 CTCL_AddPlayer */
	{ 0x544A50, { 0x8B, 0x44, 0x24, 0x0C } },	/* 4 CTCL_GetMissionState */
	{ 0x530DA0, { 0x55, 0x8B, 0xEC, 0x51 } },	/* 5 SetNetworkMissionParamater */
	{ 0x5317F0, { 0xE8, 0x8B, 0x5B, 0xFC } },	/* 6 GetLocalNetworkMissionParamater */
	{ 0x537AA0, { 0x51, 0x53, 0x56, 0x8B } },	/* 7 SelectNetworkScenario */
	{ 0x533790, { 0x8B, 0x44, 0x24, 0x0C } },	/* 8 Shell_CallbackHandler */
};
enum { CN_GET, CN_SET, CN_DOMISSION, CN_ADDPLAYER, CN_MSTATE, CN_SETPARAM, CN_GETPARAM, CN_SCENARIO, CN_SHELL };
#define CON_PLAYERS 0x774AF0
#define CON_PLAYER_SIZE 0x72
#define CON_NPLAYERS 0x775414

static int g_con_ok = -1;			/* the natives are this MW4.exe's (checked once) */
static CRITICAL_SECTION g_con_cs;
static char g_con_q[16][256];
static volatile LONG g_con_nq;

static int con_check(void)
{
	size_t i;
	if (g_con_ok >= 0) return g_con_ok;
	g_con_ok = 1;
	for (i = 0; i < sizeof CON_N / sizeof CON_N[0]; i++)
		if (IsBadReadPtr((void *)(uintptr_t)CON_N[i].at, 4) || memcmp((void *)(uintptr_t)CON_N[i].at, CON_N[i].sig, 4)) {
			say("console: native %u (%08lX) is not this build's - no console commands", (unsigned)i, (unsigned long)CON_N[i].at);
			g_con_ok = 0;
		}
	return g_con_ok;
}

static int con_call(int which, void **args)
{
	return ((con_native_t)(uintptr_t)CON_N[which].at)(0, 0, args);
}

/* The answer: on the control port, as one datagram (UDP allows ~64 KB). */
static void con_reply(const char *s, int n)
{
	if (g_ctl_sock == INVALID_SOCKET || !g_ctl_have_peer) return;
	sendto(g_ctl_sock, s, n, 0, (struct sockaddr *)&g_ctl_peer, sizeof g_ctl_peer);
}

/* From the port's thread: kept for the game's. */
static void con_enqueue(const char *cmd)
{
	static int init;
	if (!init) { InitializeCriticalSection(&g_con_cs); init = 1; }
	EnterCriticalSection(&g_con_cs);
	if (g_con_nq < 16) snprintf(g_con_q[g_con_nq++], sizeof g_con_q[0], "%s", cmd);
	else rio_tell("con busy");
	LeaveCriticalSection(&g_con_cs);
}

static void con_json_str(char **p, char *end, const char *s)
{
	*p += snprintf(*p, end - *p, "\"");
	for (; *s && *p < end - 8; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') *p += snprintf(*p, end - *p, "\\%c", c);
		else if (c < 32 || c > 126) *p += snprintf(*p, end - *p, "\\u%04x", c);
		else { **p = (char)c; (*p)++; }
	}
	*p += snprintf(*p, end - *p, "\"");
}

static void con_state(void)
{
	static char out[32768];
	char *p = out, *end = out + sizeof out - 64;
	int nall, n, i, k;
	void *a[2] = { (void *)100, NULL };	/* (literals: by value) */
	nall = con_call(CN_GET, a);
	a[0] = (void *)101;
	n = con_call(CN_GET, a);
	p += snprintf(p, end - p, "{\"pods_all\":%d,\"pods\":%d,\"pod\":[", nall, n);
	for (i = 0; i < nall && i < 32; i++) {
		int idx = i, c2 = 0, type = 0, astate = 0, gstate = 0, gtime = 0, server = 0, conn;
		char name[256] = "", *np = name;
		void *g[3] = { (void *)103, &idx, &np };
		void *t[8] = { (void *)102, &idx, &c2, &type, &astate, &gstate, &gtime, &server };
		con_call(CN_GET, g);
		conn = con_call(CN_GET, t);
		p += snprintf(p, end - p, "%s{\"i\":%d,\"name\":", i ? "," : "", i);
		con_json_str(&p, end, name);
		p += snprintf(p, end - p, ",\"launcher\":%d,\"game_link\":%d,\"appl\":%d,\"appl_state\":%d,\"game_state\":%d,\"game_time\":%d,\"server\":%d}",
			      conn, c2, type, astate, gstate, gtime, server);
	}
	k = *(const int *)(uintptr_t)CON_NPLAYERS;
	p += snprintf(p, end - p, "],\"players\":[");
	for (i = 0; i < k && i < 64; i++) {
		const BYTE *r = (const BYTE *)(uintptr_t)(CON_PLAYERS + i * CON_PLAYER_SIZE);
		char nm[25], mn[65];
		snprintf(nm, sizeof nm, "%s", (const char *)r + 6);
		snprintf(mn, sizeof mn, "%s", (const char *)r + 0x26);
		p += snprintf(p, end - p, "%s{\"slot\":%d,\"name\":", i ? "," : "", *(const int *)(r + 2));
		con_json_str(&p, end, nm);
		p += snprintf(p, end - p, ",\"mech\":%d,\"mech_name\":", *(const int *)(r + 0x1E) - 1);
		con_json_str(&p, end, mn);
		p += snprintf(p, end - p, ",\"skin\":%d,\"decal\":%d}", *(const int *)(r + 0x66), *(const int *)(r + 0x6A));
	}
	p += snprintf(p, end - p, "],\"param\":{");
	{	/* the single-number options (NetParams.h) - not the names, lists and team tables */
		static const int ids[] = { 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 21, 22, 23, 29, 32, 33, 34, 36, 37, 38, 39,
					   44, 45, 52, 56, 57, 58, 60, 61, 62, 63 };
		for (i = 0, k = 0; i < (int)(sizeof ids / sizeof ids[0]); i++) {
			int id = ids[i], v;
			void *g[1] = { &id };
			v = con_call(CN_GETPARAM, g);
			p += snprintf(p, end - p, "%s\"%d\":%d", k++ ? "," : "", id, v);
		}
	}
	p += snprintf(p, end - p, "}}");
	con_reply(out, (int)(p - out));
}

static void con_do(char *c)
{
	int v[6] = { 0, 0, 0, 0, 0, 0 }, n, r;
	char *s;
	if (!strcmp(c, "state")) { con_state(); return; }
	if (!strncmp(c, "new", 3)) {
		/* CTCL_DoMission 0 copies whole arrays, as the script passes them (team_camo[0] is the array):
		 * the teams' camo (16) and decal (16 of the script's 17) and the free-for-all decals (37) -
		 * the script's defaults; then print the battle report, show the mission review */
		static int camo[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 15, 19, 26, 23, 28, 30, 36, 37 };
		static int decal[17] = { 3, 4, 2, 5, 6, 9, 50, 10, 11, 12, 16, 20, 21, 22, 24, 27, 48 };
		static int ffa[37] = { 3, 4, 2, 5, 6, 9, 50, 10, 11, 12, 16, 20, 21, 22, 24, 27, 48, 0 };
		void *a[6] = { (void *)0, camo, decal, ffa, &v[0], &v[1] };
		/* first what the console's LOAD does first (ConLobbyMission's mail -7777): every option of the
		 * mission set - here to what it holds already (a load with none ever set faulted on a null) */
		static const int opts[] = { 33, 34, 39, 38, 36, 29, 56, 6, 15, 12, 14, 9, 10, 60, 61, 62, 63 };
		size_t o;
		for (o = 0; o < sizeof opts / sizeof opts[0]; o++) {
			int id = opts[o], val;
			void *g[1] = { &id }, *st[2] = { &id, &val };
			val = con_call(CN_GETPARAM, g);
			con_call(CN_SETPARAM, st);
		}
		v[0] = 1;	/* (printed, as the console's default) */
		sscanf(c + 3, "%d %d", &v[0], &v[1]);
		r = con_call(CN_DOMISSION, a);
		rio_tell("con new %d", r);
		return;
	}
	if (sscanf(c, "add %d %d %d %d%n", &v[0], &v[1], &v[2], &v[3], &n) == 4) {
		static char name[64], mname[64];
		char *np = name, *mp = mname;
		void *a[6] = { &v[0], &np, &v[1], &mp, &v[2], &v[3] };
		s = c + n;
		while (*s == ' ') s++;
		/* MECHNAME|PILOT: the 'Mech's name as the console's list has it ("Loki", "Loki B" - a variant
		 * file's), which the pod is sent with the index; then the pilot's name */
		{
			const char *bar = strchr(s, '|');
			if (bar) { snprintf(mname, sizeof mname, "%.*s", (int)(bar - s), s); snprintf(name, sizeof name, "%s", bar + 1); }
			else { mname[0] = 0; snprintf(name, sizeof name, "%s", s); }
		}
		r = con_call(CN_ADDPLAYER, a);
		rio_tell("con add %d (players %d)", r, *(const int *)(uintptr_t)CON_NPLAYERS);
		return;
	}
	if (!strcmp(c, "load") || !strcmp(c, "launch")) {
		void *a[1] = { (void *)(intptr_t)(c[1] == 'o' ? 1 : 2) };
		r = con_call(CN_DOMISSION, a);
		rio_tell("con %s %d", c, r);
		return;
	}
	if (sscanf(c, "progress %d", &v[0]) == 1) {
		void *a[1] = { &v[0] };
		rio_tell("con progress %d", con_call(CN_MSTATE, a));
		return;
	}
	if (sscanf(c, "order %d %d", &v[0], &v[1]) == 2) {
		void *a[3] = { (void *)104, &v[0], (void *)(intptr_t)v[1] };
		rio_tell("con order %d", con_call(CN_SET, a));
		return;
	}
	if (sscanf(c, "param %d %d", &v[0], &v[1]) == 2) {
		void *a[2] = { &v[0], &v[1] };
		rio_tell("con param %d", con_call(CN_SETPARAM, a));
		return;
	}
	if (sscanf(c, "get %d", &v[0]) == 1) {	/* an option, raw - and, if it points at text, the text */
		void *g[1] = { &v[0] };
		r = con_call(CN_GETPARAM, g);
		if (r > 0x10000 && !IsBadStringPtrA((const char *)(uintptr_t)r, 256)) rio_tell("con get %d %d \"%.200s\"", v[0], r, (const char *)(uintptr_t)r);
		else rio_tell("con get %d %d", v[0], r);
		return;
	}
	if (sscanf(c, "time %d", &v[0]) == 1) {	/* day (0) or night (1): the option, and the shell's own time (ShellSetTime, 7) */
		int id = 36;
		void *a[2] = { &id, &v[0] }, *b[2] = { (void *)7, &v[0] };
		con_call(CN_SETPARAM, a);
		rio_tell("con time %d", con_call(CN_SHELL, b));
		return;
	}
	if (sscanf(c, "map %d", &v[0]) == 1) {
		int id = 34;
		void *a[2] = { &id, &v[0] }, *b[1] = { &v[0] };
		con_call(CN_SETPARAM, a);
		rio_tell("con map %d", con_call(CN_SCENARIO, b));
		return;
	}
	rio_tell("con unknown: %s", c);
}

/* Where the commands run: inside CTCL_DoReprint (0x565510), which the console's screen calls on every
 * one of its frames - so in the script engine's own context. From anywhere else (the frame's present,
 * at first) the natives that allocate faulted: GameOS's current heap (0x77BB78) is only set while a
 * module runs, and between them a "new" got a null heap. Its entry jumps to con_reprint, which does
 * what it did: the reprint button's state (0x408C50 asked with arg != 0). */
static int g_con_hooked;
typedef BYTE (__stdcall *con_reprint_t)(int);

static void con_run(void);

static int __stdcall con_reprint(int a, int b, void **args)
{
	(void)a; (void)b;
	con_run();
	return ((con_reprint_t)0x408C50)(args && args[0] ? 1 : 0) & 0xFF;
}

static void con_hook(void)
{
	static const BYTE sig[] = { 0x8B, 0x44, 0x24, 0x0C, 0x83, 0x38, 0x00, 0x74, 0x0F };	/* this MW4.exe's CTCL_DoReprint */
	BYTE *at = (BYTE *)(uintptr_t)0x565510;
	DWORD old;
	if (g_con_hooked) return;
	g_con_hooked = -1;
	if (IsBadReadPtr(at, sizeof sig) || memcmp(at, sig, sizeof sig)) { say("console: CTCL_DoReprint is not this build's - no console commands"); return; }
	if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) return;
	at[0] = 0xE9;
	*(DWORD *)(at + 1) = (DWORD)((uintptr_t)con_reprint - ((uintptr_t)at + 5));
	VirtualProtect(at, 5, old, &old);
	FlushInstructionCache(GetCurrentProcess(), at, 5);
	g_con_hooked = 1;
	say("console: commands run from CTCL_DoReprint, on the console's screen frames");
}

/* From the console's frames (present): the hook put in, once the natives are known to be this build's. */
static void con_pump(void)
{
	if (!g_con_hooked && g_con_nq && con_check()) con_hook();
}

/* In the script's context: what the port has asked for. */
static void con_run(void)
{
	char cmd[256];
	if (!g_con_nq) return;
	for (;;) {
		EnterCriticalSection(&g_con_cs);
		if (!g_con_nq) { LeaveCriticalSection(&g_con_cs); break; }
		memcpy(cmd, g_con_q[0], sizeof cmd);
		memmove(g_con_q[0], g_con_q[1], (size_t)(g_con_nq - 1) * sizeof g_con_q[0]);
		g_con_nq--;
		LeaveCriticalSection(&g_con_cs);
		say("console: %s", cmd);
		con_do(cmd);
	}
}

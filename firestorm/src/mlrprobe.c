/* mlrprobe.c: which virtual methods of MLR's primitives run, how often, and
 * from where ([probe] mlr = 1) - the map to MLR's draw path for stage 4.
 *
 * Included by ddraw.c. Every slot of the primitive classes' vtables (found
 * from their RTTI in this MW4.exe) is pointed at a small thunk that counts
 * the call and its return address and jumps on to the real method, all
 * registers and the stack untouched. Every 10 s, mlr-probe-<role>.txt. */

struct mlr_class { const char *name; DWORD vt; int n; };
static const struct mlr_class MLR_CLASSES[] = {
	{ "MLRIndexedPrimitiveBase", 0x6F8318, 39 },
	{ "MLR_I_PMesh", 0x6F81F0, 41 }, { "MLR_I_TMesh", 0x6F791C, 41 },
	{ "MLR_I_C_PMesh", 0x6F80B0, 43 }, { "MLR_I_C_TMesh", 0x6F7754, 43 },
	{ "MLR_I_L_PMesh", 0x6F7FC0, 45 }, { "MLR_I_L_TMesh", 0x6F7664, 45 },
	{ "MLR_I_DT_PMesh", 0x6F7EE0, 41 }, { "MLR_I_DT_TMesh", 0x6F73D0, 41 },
	{ "MLR_I_DeT_PMesh", 0x6F7C1C, 41 }, { "MLR_I_DeT_TMesh", 0x6F7844, 41 },
	{ "MLR_I_C_DT_PMesh", 0x6F7DFC, 43 }, { "MLR_I_C_DT_TMesh", 0x6F72EC, 43 },
	{ "MLR_I_C_DeT_PMesh", 0x6F7B38, 43 }, { "MLR_I_C_DeT_TMesh", 0x6F7104, 43 },
	{ "MLR_I_L_DT_PMesh", 0x6F7D04, 45 }, { "MLR_I_L_DT_TMesh", 0x6F71F4, 45 },
	{ "MLR_I_L_DeT_PMesh", 0x6F7A40, 45 }, { "MLR_I_L_DeT_TMesh", 0x6F7000, 45 },
	{ "MLR_Terrain2", 0x6F7544, 42 }, { "MLR_Water", 0x6F6E14, 43 }, { "MLR_BumpyWater", 0x6F6B30, 43 },
	{ "MLRShape", 0x6F876C, 2 }, { "MLRSortByOrder", 0x6F87A0, 10 },
};
#define MLR_NCLASSES (int)(sizeof MLR_CLASSES / sizeof MLR_CLASSES[0])
#define MLR_THUNKS 1024
#define MLR_CALLERS 8

static void *g_mlr_orig[MLR_THUNKS];		/* the real method of each thunk */
static unsigned g_mlr_calls[MLR_THUNKS];
static DWORD g_mlr_caller[MLR_THUNKS][MLR_CALLERS];
static unsigned g_mlr_ncall[MLR_THUNKS][MLR_CALLERS];
static int g_mlr_cls[MLR_THUNKS], g_mlr_slot[MLR_THUNKS], g_nmlr;
static unsigned g_mlr_frames;

static void __cdecl mlr_record(int i, DWORD ret)
{
	int k;
	g_mlr_calls[i]++;
	for (k = 0; k < MLR_CALLERS; k++) {
		if (g_mlr_caller[i][k] == ret) { g_mlr_ncall[i][k]++; return; }
		if (!g_mlr_caller[i][k]) { g_mlr_caller[i][k] = ret; g_mlr_ncall[i][k] = 1; return; }
	}
}

/* pushad; pushfd; push [esp+24h] (the return address); push i;
 * mov eax, mlr_record; call eax; add esp, 8; popfd; popad; jmp [orig] */
static void *mlr_thunk(BYTE *p, int i)
{
	BYTE *s = p;
	*p++ = 0x60; *p++ = 0x9C;
	*p++ = 0xFF; *p++ = 0x74; *p++ = 0x24; *p++ = 0x24;
	*p++ = 0x68; *(DWORD *)p = (DWORD)i; p += 4;
	*p++ = 0xB8; *(DWORD *)p = (DWORD)mlr_record; p += 4;
	*p++ = 0xFF; *p++ = 0xD0;
	*p++ = 0x83; *p++ = 0xC4; *p++ = 0x08;
	*p++ = 0x9D; *p++ = 0x61;
	*p++ = 0xFF; *p++ = 0x25; *(DWORD *)p = (DWORD)&g_mlr_orig[i]; p += 4;
	return s;
}

static void mlr_probe_install(void)
{
	BYTE *code = VirtualAlloc(NULL, MLR_THUNKS * 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	int c, s;
	if (!code) return;
	for (c = 0; c < MLR_NCLASSES; c++) {
		void **vt = (void **)MLR_CLASSES[c].vt;
		DWORD old;
		VirtualProtect(vt, MLR_CLASSES[c].n * 4, PAGE_EXECUTE_READWRITE, &old);
		for (s = 0; s < MLR_CLASSES[c].n && g_nmlr < MLR_THUNKS; s++) {
			int i = g_nmlr++;
			g_mlr_orig[i] = vt[s];
			g_mlr_cls[i] = c;
			g_mlr_slot[i] = s;
			vt[s] = mlr_thunk(code + i * 32, i);
		}
		VirtualProtect(vt, MLR_CLASSES[c].n * 4, old, &old);
	}
	say("probe: %d MLR methods counted (mlr-probe-%s.txt)", g_nmlr, g_role);
}

static void mlr_probe_report(void)
{
	char path[MAX_PATH];
	FILE *f;
	int i, k;
	snprintf(path, sizeof path, "%smlr-probe-%s.txt", g_dir, g_role);
	if (!(f = fopen(path, "w"))) return;
	fprintf(f, "%u frames; class slot (method address): calls per frame, callers (return address: calls)\n", g_mlr_frames);
	for (i = 0; i < g_nmlr; i++) {
		if (!g_mlr_calls[i]) continue;
		fprintf(f, "%-20s %2d (%08lX): %8.1f", MLR_CLASSES[g_mlr_cls[i]].name, g_mlr_slot[i],
			(unsigned long)(DWORD)g_mlr_orig[i], g_mlr_frames ? (double)g_mlr_calls[i] / g_mlr_frames : 0.0);
		for (k = 0; k < MLR_CALLERS && g_mlr_caller[i][k]; k++)
			fprintf(f, "  %08lX:%u", (unsigned long)g_mlr_caller[i][k], g_mlr_ncall[i][k]);
		fputc(10, f);
	}
	fclose(f);
}

/* From the main view's present, once a frame. */
static void mlr_probe_frame(void)
{
	static int on = -1;
	static DWORD last;
	if (on < 0) {
		on = cfg_int("probe", "mlr", 0);
		if (on) mlr_probe_install();
		last = GetTickCount();
	}
	if (!on) return;
	g_mlr_frames++;
	if (GetTickCount() - last > 10000) { last = GetTickCount(); mlr_probe_report(); }
}

/* mlr.c: MLR's shapes in world space, as the game draws them ([d3d11] mlr = 1).
 *
 * Included by ddraw.c before r11.c. MLRClipper::DrawShape (0x4CEC90 in this
 * MW4.exe; thiscall, one argument: MechCommander 2's DrawShapeInformation)
 * is hooked at its entry: every shape drawn, with its shapeToWorld, is kept
 * for the frame. The layout, from the getters' code:
 *   info[0]  the MLRShape: its primitives at +0x14 {data, count}, the count
 *            also a byte at +0x1C;
 *   info[8]  shapeToWorld, a Stuff LinearMatrix4D: 12 floats, world =
 *            rows (e0..e3), (e4..e7), (e8..e11) times (x, y, z, 1);
 *   a primitive: its vertices (Point3D, shape space) at +0x14 {data, count},
 *            texture coordinates at +0x1C, indices at +0x48 - 8-bit, in
 *            triangle lists (MechCommander 2's were 16-bit).
 * The camera is the one the shim's SetPerspective hook sees (its
 * cameraToWorld at +0x80, the same layout; it looks along its -Z). */

#define MLR_DRAWSHAPE 0x4CEC90
#define MLR_SHAPES 2048

struct mlr_shape { void *shape; float m[12]; };
static struct mlr_shape g_mlr_shapes[MLR_SHAPES];
static int g_mlr_nshapes, g_mlr_on;
static BYTE *g_mlr_tramp;			/* DrawShape's first 6 bytes, then a jump back */

/* Readable memory, by VirtualQuery; the regions found this frame are kept
 * (and forgotten at its end), so the hundreds of checks a frame cost a few
 * system calls. */
static struct { const char *lo, *hi; } g_mlr_ok[64];
static int g_mlr_nok;

static int mlr_readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mi;
	const char *a = p, *e = a + n;
	int i;
	if (!p || (ULONG_PTR)p < 0x10000 || e < a) return 0;
	for (i = 0; i < g_mlr_nok; i++)
		if (a >= g_mlr_ok[i].lo && e <= g_mlr_ok[i].hi) return 1;
	if (VirtualQuery(p, &mi, sizeof mi) != sizeof mi || mi.State != MEM_COMMIT) return 0;
	if (!(mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_READ)) || (mi.Protect & PAGE_GUARD)) return 0;
	if (e > (const char *)mi.BaseAddress + mi.RegionSize) return 0;
	i = g_mlr_nok < 64 ? g_mlr_nok++ : (int)(((ULONG_PTR)a >> 12) & 63);
	g_mlr_ok[i].lo = mi.BaseAddress;
	g_mlr_ok[i].hi = (const char *)mi.BaseAddress + mi.RegionSize;
	return 1;
}

typedef void (__fastcall *DrawShape_t)(void *clipper, void *edx, DWORD *info);

static void __fastcall mlr_DrawShape(void *clipper, void *edx, DWORD *info)
{
	if (g_mlr_nshapes < MLR_SHAPES && info && info[0] && info[8]) {
		g_mlr_shapes[g_mlr_nshapes].shape = (void *)info[0];
		memcpy(g_mlr_shapes[g_mlr_nshapes].m, (const void *)info[8], 48);
		g_mlr_nshapes++;
	}
	((DrawShape_t)g_mlr_tramp)(clipper, 0, info);
}

static void mlr_install(void)
{
	static const BYTE want[6] = { 0x81, 0xEC, 0x2C, 0x01, 0x00, 0x00 };	/* sub esp, 12Ch */
	BYTE *f = (BYTE *)MLR_DRAWSHAPE;
	DWORD old;

	if (g_mlr_tramp) return;
	if (memcmp(f, want, 6)) { say("mlr: DrawShape is not where this build has it - no MLR shapes"); return; }
	g_mlr_tramp = VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!g_mlr_tramp) return;
	memcpy(g_mlr_tramp, f, 6);
	g_mlr_tramp[6] = 0xE9;
	*(DWORD *)(g_mlr_tramp + 7) = (DWORD)(f + 6) - (DWORD)(g_mlr_tramp + 11);
	VirtualProtect(f, 6, PAGE_EXECUTE_READWRITE, &old);
	f[0] = 0xE9;
	*(DWORD *)(f + 1) = (DWORD)mlr_DrawShape - (DWORD)(f + 5);
	f[5] = 0x90;
	VirtualProtect(f, 6, old, &old);
	FlushInstructionCache(GetCurrentProcess(), f, 6);
	g_mlr_on = 1;
	say("mlr: MLRClipper::DrawShape hooked - the frame's shapes in world space");
}

/* A primitive's vertices and indices, if they look sane. */
static int mlr_prim(void *prim, const float **v, int *nv, const BYTE **ix, int *ni)
{
	const BYTE *p = prim;
	if (!mlr_readable(p, 0x50)) return 0;
	*v = *(const float **)(p + 0x14);
	*nv = *(const int *)(p + 0x18);
	*ix = *(const BYTE **)(p + 0x48);	/* 8-bit indices in this MW4 */
	*ni = *(const int *)(p + 0x4C);
	if (*nv <= 0 || *nv > 65536 || !mlr_readable(*v, (size_t)*nv * 12)) return 0;
	if (*ni < 0 || *ni > 262144 || (*ni && !mlr_readable(*ix, (size_t)*ni))) *ni = 0;
	return 1;
}

/* The shapes' primitives. */
static int mlr_shape_prims(void *shape, void ***prims)
{
	const BYTE *s = shape;
	int n;
	if (!mlr_readable(s, 0x20)) return 0;
	*prims = *(void ***)(s + 0x14);
	n = *(const int *)(s + 0x18);
	if (n <= 0 || n > 256 || !mlr_readable(*prims, (size_t)n * 4)) return 0;
	return n;
}

static void mlr_frame_done(void) { g_mlr_nshapes = 0; g_mlr_nok = 0; }

/* Research: the first shape of a frame, raw, once. */
static void mlr_dump_once(void)
{
	static int done;
	const DWORD *s, *p;
	int k;
	char line[600];
	int len;
	if (done || !g_mlr_nshapes) return;
	done = 1;
	s = g_mlr_shapes[0].shape;
	if (!mlr_readable(s, 0x40)) { say("mlr: shape %p not readable", (void *)s); return; }
	len = 0;
	for (k = 0; k < 16; k++) len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)s[k]);
	say("mlr: shape %p:%s", (void *)s, line);
	len = 0;
	for (k = 0; k < 12; k++) len += snprintf(line + len, sizeof line - len, " %.3f", g_mlr_shapes[0].m[k]);
	say("mlr: shapeToWorld:%s", line);
	for (k = 0; k < 4; k++) {
		const DWORD *arr = (const DWORD *)s[5];
		if (!mlr_readable(arr, 16)) break;
		p = (const DWORD *)arr[k];
		if (!mlr_readable(p, 0x60)) continue;
		{
			int j;
			len = 0;
			for (j = 0; j < 24; j++) len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)p[j]);
			say("mlr: shape[5][%d] = %p:%s", k, (void *)p, line);
		}
	}
}

/* Research: a few shapes' first primitives in detail, once. */
static void mlr_dump_detail(void)
{
	static int done;
	int i, shown = 0;
	if (done || g_mlr_nshapes < 20) return;
	done = 1;
	for (i = 5; i < g_mlr_nshapes && shown < 4; i += 7) {
		void **prims;
		int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims), k;
		const float *M = g_mlr_shapes[i].m;
		say("mlr: shape %d %p: %d primitives; to world %.2f %.2f %.2f %.1f / %.2f %.2f %.2f %.1f / %.2f %.2f %.2f %.1f", i,
		    g_mlr_shapes[i].shape, np, M[0], M[1], M[2], M[3], M[4], M[5], M[6], M[7], M[8], M[9], M[10], M[11]);
		for (k = 0; k < np && k < 2; k++) {
			const float *v;
			const BYTE *ix;
			int nv, ni;
			DWORD vt = mlr_readable(prims[k], 4) ? *(DWORD *)prims[k] : 0;
			if (!mlr_prim(prims[k], &v, &nv, &ix, &ni)) { say("mlr:   prim %d (vt %08lX): not read", k, (unsigned long)vt); continue; }
			say("mlr:   prim %d (vt %08lX): %d vertices (%p), %d indices (%p); v0 %.2f %.2f %.2f v1 %.2f %.2f %.2f; ix %u %u %u %u %u %u",
			    k, (unsigned long)vt, nv, (void *)v, ni, (void *)ix, v[0], v[1], v[2], nv > 1 ? v[3] : 0, nv > 1 ? v[4] : 0, nv > 1 ? v[5] : 0,
			    ni > 0 ? ix[0] : 0, ni > 1 ? ix[1] : 0, ni > 2 ? ix[2] : 0, ni > 3 ? ix[3] : 0, ni > 4 ? ix[4] : 0, ni > 5 ? ix[5] : 0);
		}
		shown++;
	}
}

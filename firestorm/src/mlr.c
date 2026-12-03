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
 * cameraToWorld at +0x80, the same layout; it looks along its +Z). */

#define MLR_DRAWSHAPE 0x4CEC90
#define MLR_SHAPES 2048
#define MLR_TERRAIN2_VT 0x6F7544	/* MLR_Terrain2: the ground's patches */

struct mlr_shape { void *shape; float m[12]; void *clipper; };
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

static void *g_mlr_clipper;		/* the main view's MLRClipper */

static void __fastcall mlr_DrawShape(void *clipper, void *edx, DWORD *info)
{
	g_mlr_clipper = clipper;
	if (g_mlr_nshapes < MLR_SHAPES && info && info[0] && info[8]) {
		g_mlr_shapes[g_mlr_nshapes].shape = (void *)info[0];
		memcpy(g_mlr_shapes[g_mlr_nshapes].m, (const void *)info[8], 48);
		g_mlr_shapes[g_mlr_nshapes].clipper = clipper;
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

/* MLR's sorted draws (SortData, vtable 0x764748: slot 0 triangles, 1 indexed,
 * 2 points, 3 quads, 4 lines - each a call of GameOS's): wrapped so that the
 * renderer knows which Direct3D draws are MLR's. */
#define MLR_SORTDATA_VT 0x764748
typedef void (__thiscall *mlr_sd_fn)(void *);
static mlr_sd_fn g_mlr_sd[5];
static int g_mlr_drawing;		/* inside one of MLR's sorted draws */
#define MLR_SD(k) static void __fastcall mlr_sd##k(void *self, void *edx) { (void)edx; g_mlr_drawing = 1; g_mlr_sd[k](self); g_mlr_drawing = 0; }
MLR_SD(0) MLR_SD(1) MLR_SD(2) MLR_SD(3) MLR_SD(4)

static void mlr_sort_install(void)
{
	static void *mine[5] = { mlr_sd0, mlr_sd1, mlr_sd2, mlr_sd3, mlr_sd4 };
	DWORD *vt = (DWORD *)MLR_SORTDATA_VT, old;
	int k;
	if (g_mlr_sd[0]) return;
	if (vt[1] != 0x4CC7A0 || vt[3] != 0x4CC8C0) { say("mlr: SortData is not where this build has it"); return; }
	VirtualProtect(vt, 20, PAGE_READWRITE, &old);
	for (k = 0; k < 5; k++) { g_mlr_sd[k] = (mlr_sd_fn)vt[k]; vt[k] = (DWORD)mine[k]; }
	VirtualProtect(vt, 20, old, &old);
	say("mlr: MLR's sorted draws wrapped");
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

/* ------------------------------------------------ textures
 * GameOS's texture handle is a pointer to its texture object; 0x45C6B0
 * (thiscall, ECX = the handle) gives the DirectDraw surface, before the
 * render-state code binds it - every call is watched, handle -> surface.
 * MLR's handle (index * 8 + 1, in a primitive's state at +0x24) is an
 * MLRTexture's (vtable 0x6F6AA8: its handle at +0x1C, its GOSImage at
 * +0x2C, the pool at +0x30); a GOSImage (0x6F8B7C) holds the GameOS handle
 * at +0x1C. The
 * MLRTextures are found in memory, a slice a frame, and again when a handle
 * is missing. */
#define GOS_TEX_SURFACE 0x45C6B0
#define MLR_TEXTURE_VT 0x6F6AA8
#define MLR_NTEX 4096
typedef LPDIRECTDRAWSURFACE7 (__fastcall *GosTexSurface_t)(void *tex, void *edx);
static struct { void *gos; LPDIRECTDRAWSURFACE7 s; } g_gos_tex[MLR_NTEX];
static int g_ngos_tex;
static struct { DWORD handle; void *gos; } g_mlr_tex[MLR_NTEX];
static int g_nmlr_tex;
static char *g_mlr_tscan;		/* the scan's place; NULL: not scanning */
static const DWORD *g_mlr_pool;		/* MLRTexturePool (vtable 0x6F8994): +0x1C capacity, +0x20 count, its textures inline from +0x28 (entry handle >> 3) */
static DWORD g_mlr_tscan_at;

static struct vtpatch g_r11sf[8];	/* r11.c's: the texture surfaces' vtables */
static int g_nr11sf;

/* A live DirectDraw texture surface: its vtable one of the texture ones (a
 * destroyed surface's is gone - GameOS still hands those out while a mission
 * ends). */
static int mlr_live_surface(void *s)
{
	void **vt;
	int i;
	if (!s || !mlr_readable(s, 4)) return 0;
	vt = *(void ***)s;
	for (i = 0; i < g_nr11sf; i++)
		if (g_r11sf[i].vt == vt) return 1;
	return 0;
}

static LPDIRECTDRAWSURFACE7 __fastcall mlr_GosTexSurface(void *tex, void *edx)
{
	LPDIRECTDRAWSURFACE7 s = ((GosTexSurface_t)GOS_TEX_SURFACE)(tex, 0), keep = mlr_live_surface(s) ? s : NULL;
	int i;
	for (i = 0; i < g_ngos_tex && g_gos_tex[i].gos != tex; i++) ;
	if (i == g_ngos_tex) {
		if (g_ngos_tex == MLR_NTEX) return s;
		g_ngos_tex++;
		g_gos_tex[i].gos = tex;
	}
	if (g_gos_tex[i].s != keep) {		/* ours to hold: a cached surface must stay alive */
		if (keep) IDirectDrawSurface7_AddRef(keep);
		if (g_gos_tex[i].s) IDirectDrawSurface7_Release(g_gos_tex[i].s);
		g_gos_tex[i].s = keep;
	}
	return s;
}

/* Every couple of seconds: the surfaces only we still hold (GameOS let them
 * go) let go of too. */
static void mlr_tex_sweep(void)
{
	static int frames;
	int i;
	if (++frames < 120) return;
	frames = 0;
	for (i = 0; i < g_ngos_tex; ) {
		LPDIRECTDRAWSURFACE7 s = g_gos_tex[i].s;
		ULONG c = 0;
		if (s) { c = IDirectDrawSurface7_AddRef(s); IDirectDrawSurface7_Release(s); }
		if (c <= 2) {
			if (s) IDirectDrawSurface7_Release(s);
			g_gos_tex[i] = g_gos_tex[--g_ngos_tex];
		} else i++;
	}
}

static void mlr_tex_install(void)
{
	static const DWORD sites[] = { 0x445B38, 0x44719A, 0x447209, 0x448ACC };
	static int done;
	if (done) return;
	done = 1;
	if (repoint(sites, 4, GOS_TEX_SURFACE, (void *)mlr_GosTexSurface))
		say("mlr: GameOS's texture handles watched (handle -> DirectDraw surface)");
	else say("mlr: GameOS's texture lookup is not where this build has it");
}

/* All MLRTextures, from their pool's array. */
static void mlr_pool_refresh(void)
{
	const DWORD *arr;
	DWORD cap, i;
	if (!mlr_readable(g_mlr_pool, 0x30) || g_mlr_pool[0] != 0x6F8994) { g_mlr_pool = NULL; return; }
	cap = g_mlr_pool[7];
	arr = g_mlr_pool + 10;			/* inline: entry handle >> 3 */
	if (cap > 0x4000 || !mlr_readable(arr, cap * 4)) return;
	for (i = 0; i < cap; i++) {
		const DWORD *q = (const DWORD *)arr[i], *img;
		int k;
		if (!q || !mlr_readable(q, 0x30) || q[0] != MLR_TEXTURE_VT) continue;
		img = (const DWORD *)q[11];
		if ((q[7] & 7) != 1 || !mlr_readable(img, 0x20) || img[0] != 0x6F8B7C) continue;
		for (k = 0; k < g_nmlr_tex && g_mlr_tex[k].handle != q[7]; k++) ;
		if (k == g_nmlr_tex) { if (g_nmlr_tex == MLR_NTEX) continue; g_nmlr_tex++; }
		g_mlr_tex[k].handle = q[7];
		g_mlr_tex[k].gos = (void *)img[7];
	}
}

/* A slice of the MLRTexture scan (8 MB, stopping inside a region if need
 * be); call once a frame. */
static void mlr_tex_scan(void)
{
	MEMORY_BASIC_INFORMATION mi;
	size_t budget = 8u << 20;
	static int told;
	static DWORD said;
	if (g_mlr_tscan && GetTickCount() - said > 2000) { said = GetTickCount(); say("mlr: texture scan at %p", (void *)g_mlr_tscan); }
	while (g_mlr_tscan && budget && (ULONG_PTR)g_mlr_tscan < 0x7FFF0000 && VirtualQuery(g_mlr_tscan, &mi, sizeof mi) == sizeof mi) {
		char *end = (char *)mi.BaseAddress + mi.RegionSize;
		if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD)) {
			DWORD *q = (DWORD *)(((ULONG_PTR)g_mlr_tscan + 3) & ~3u), *e;
			char *stop = end - (char *)q > (ptrdiff_t)budget ? (char *)q + budget : end;
			e = (DWORD *)stop;
			for (; q + 13 <= e; q++)
				if (*q == MLR_TEXTURE_VT) {
					const DWORD *img = (const DWORD *)q[11];
					int k, ok = (q[7] & 7) == 1 && mlr_readable(img, 0x20) && img[0] == 0x6F8B7C;
					if (told < 6) { told++; say("mlr: MLRTexture at %p: handle %lX, image %p (%s)", (void *)q, (unsigned long)q[7], (void *)img, ok ? "taken" : "not"); }
					if (!ok) continue;
					if (mlr_readable((const void *)q[12], 0x30) && *(const DWORD *)q[12] == 0x6F8994) {
						g_mlr_pool = (const DWORD *)q[12];
						mlr_pool_refresh();
						say("mlr: MLR's texture pool at %p: %d textures", (void *)g_mlr_pool, g_nmlr_tex);
						{
							const DWORD *pp = g_mlr_pool, *ar = (const DWORD *)pp[10];
							char line[400];
							int len = 0, j;
							for (j = 0; j < 14; j++) len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)pp[j]);
							say("mlr: pool:%s", line);
							len = 0;
							if (mlr_readable(ar, 64)) for (j = 0; j < 16; j++) len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)ar[j]);
							say("mlr: pool[10] %p:%s", (void *)ar, line);
						}
						g_mlr_tscan = NULL;
						return;
					}
					for (k = 0; k < g_nmlr_tex && g_mlr_tex[k].handle != q[7]; k++) ;
					if (k == g_nmlr_tex) { if (g_nmlr_tex == MLR_NTEX) continue; g_nmlr_tex++; }
					g_mlr_tex[k].handle = q[7];
					g_mlr_tex[k].gos = (void *)img[7];
				}
			budget -= stop - g_mlr_tscan > (ptrdiff_t)budget ? budget : (size_t)(stop - g_mlr_tscan);
			g_mlr_tscan = stop;
			if (stop < end) return;			/* the rest of the region next frame */
			continue;
		}
		g_mlr_tscan = end;
	}
	if (g_mlr_tscan && (ULONG_PTR)g_mlr_tscan >= 0x7FFF0000) {
		say("mlr: %d MLR textures found", g_nmlr_tex);
		g_mlr_tscan = NULL;
	}
}

/* The DirectDraw surface of a primitive's texture, or NULL. */
static LPDIRECTDRAWSURFACE7 mlr_prim_surface(void *prim)
{
	DWORD h;
	void *gos = NULL;
	int k;
	if (!mlr_readable((const BYTE *)prim + 0x24, 4)) return NULL;
	h = *(const DWORD *)((const BYTE *)prim + 0x24) & 0xFFFF;
	if (!h) return NULL;
	for (k = 0; k < g_nmlr_tex; k++)
		if (g_mlr_tex[k].handle == h) { gos = g_mlr_tex[k].gos; break; }
	if (!gos) {
		if (g_mlr_pool && GetTickCount() - g_mlr_tscan_at > 1000) {	/* a new texture: its pool again */
			g_mlr_tscan_at = GetTickCount();
			mlr_pool_refresh();
		} else if (!g_mlr_pool && !g_mlr_tscan && GetTickCount() - g_mlr_tscan_at > 60000) {
			g_mlr_tscan_at = GetTickCount();
			g_mlr_tscan = (char *)0x10000;
		}
		return NULL;
	}
	for (k = 0; k < g_ngos_tex; k++)
		if (g_gos_tex[k].gos == gos) return g_gos_tex[k].s;
	return NULL;
}

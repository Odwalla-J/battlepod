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

#define MLR_DRAWSHAPE MW4F_MLRClipper_DrawShape
#define MLR_SHAPES 2048
#define MLR_TERRAIN2_VT MW4VT_MidLevelRenderer_MLR_Terrain2	/* MLR_Terrain2: the ground's patches */

/* The pod's MFD target view (Adept::VideoRenderer::vf04): the target camera renders first, into the frame's
 * corner, which the game copies (BltFast, 0,10-120,112) to a 128x128 surface for the MFD. With [d3d11]
 * d3d7_draws=0 Direct3D 7 drew nothing, so the MFD's target picture was empty in Ultimate. While this is set
 * (from the call before the target camera's render to Pod::TargetViewCopy, ddraw.c tv_hooks) Direct3D 7 draws
 * the game's own picture and ours takes none of it. */
static volatile int g_tv_pass;

struct mlr_shape { void *shape; float m[12]; void *clipper; };
static struct mlr_shape g_mlr_shapes[MLR_SHAPES];
static int g_mlr_nshapes, g_mlr_on;
static BYTE *g_mlr_tramp;			/* DrawShape's first 6 bytes, then a jump back */

/* Readable memory, by VirtualQuery; the regions found this frame are kept
 * (and forgotten at its end), so the hundreds of checks a frame cost a few
 * system calls. (A VirtualQuery is several microseconds under WOW64: in the
 * 9 Dec 2026 profile of BigCity at night they were 23% of the game thread's
 * time - ~600 a frame, up to 2,300 - mostly kept shapes asked afresh for every
 * array they read. 256 regions now, replaced in turn, and see g_mlr_fresh.) */
#define MLR_OK_N 256
static struct { const char *lo, *hi; } g_mlr_ok[MLR_OK_N];
static int g_mlr_nok, g_mlr_last, g_mlr_next;	/* the region that answered last: nearly every check is in it; the next to replace */
static unsigned g_mlr_nread, g_mlr_nvq, g_mlr_nvqf, g_mlr_nvqno, g_mlr_nokmax;	/* (counted, for the log: all, kept shapes', refused; most regions in a frame) */
static int g_mlr_fresh;				/* asked afresh, not from the frame's regions: shapes kept from earlier
						 * frames, whose memory the game may have freed since a region was found
						 * this frame (a stale region let the shadow map read freed memory: Tline).
						 * Afresh means at the start of each such shape's read (mlr_fresh_begin):
						 * the regions found while reading that one shape are kept till the next -
						 * no game code runs in between, so none can be freed meanwhile. */
static struct { const char *lo, *hi; } g_mlr_okf[16];
static int g_mlr_nokf;
/* Regions found unreadable this frame (free, reserved, no access): checks inside them refused at once. Most
 * refusals came again and again from the same few places - MLR "primitives" that are not pointers (0xFF00BB00,
 * colours) in some shapes' lists, ~450 system calls a frame (9 Dec 2026). Refusing from here errs safe: memory
 * committed there since is only left out for the rest of the frame. */
static struct { const char *lo, *hi; } g_mlr_no[32];
static int g_mlr_nno, g_mlr_nextno;

/* The process's memory map changed (mlr_vm_hooks): every free, protection change or unmapped view of memory in
 * MW4.exe goes through ntdll's NtFreeVirtualMemory, NtProtectVirtualMemory or NtUnmapViewOfSection(Ex) - hooked
 * to bump this. A region found readable stays so until it moves, so the regions are kept across frames while it
 * holds still, not forgotten twice a frame and asked again (~110-200 VirtualQuery calls a frame, each several
 * microseconds under WOW64: 7-11% of the game thread on BigCity, 11 Dec 2026). Only private memory and images
 * are kept so (a graphics driver can unmap a mapped view from the kernel, past these hooks). [d3d11] vm_cache. */
static volatile LONG g_vm_gen;		/* bumped for a change the ring below cannot carry: every region asked again */
static LONG g_vm_seen;
static int g_vm_hooked, g_vm_installed;	/* (on; hooks in - r11 vmcache 0/1 switches the first, research) */
static unsigned g_vm_clears, g_vm_ranges, g_vm_dropped;	/* (counted, for the log: whole clears, ranges, regions dropped by them) */
static unsigned g_vm_types[4];		/* (research: regions asked by type - private, image, mapped, other) */
static char g_mlr_okkeep[MLR_OK_N];	/* this region outlives the frame (private memory or an image) */
static const char *g_mlr_okalloc[MLR_OK_N];	/* the allocation it is part of (VirtualQuery's AllocationBase) */

/* The memory map's changes, by range (11 Dec 2026): at every setting's highest the map changed ~1.2 times a frame,
 * so the whole cache went each frame (~92 VirtualQuery calls). Each hooked call now notes what it touches - a free's
 * or a protection change's base and size, an unmapped view's base - in this ring, and the next memory check drops
 * only the regions that overlap it (size 0: the rest of the allocation holding that base). Written from any thread
 * (a slot taken by InterlockedIncrement, its seq written last); a slot not yet written, an overrun ring, another
 * process's handle or arguments that cannot be read bump g_vm_gen instead: everything asked again, as before. */
#define VM_RING 64
static struct { volatile LONG seq; const char *base; SIZE_T size; } g_vm_ring[VM_RING];
static volatile LONG g_vm_w;
static LONG g_vm_r;

/* From the hooked stubs (any thread, before the call goes on): kind 0 free, 1 protect - args (process, &base,
 * &size, ...); 2, 3 unmap - (process, base, ...). Reads its arguments only after checking they can be read. */
static void __cdecl vm_note(int kind, const DWORD *args)
{
	const char *base;
	SIZE_T size = 0;
	LONG k;
	if (IsBadReadPtr(args, 12) || (HANDLE)args[0] != (HANDLE)-1) { InterlockedIncrement(&g_vm_gen); return; }
	if (kind <= 1) {
		if (IsBadReadPtr((void *)args[1], 4) || IsBadReadPtr((void *)args[2], 4)) { InterlockedIncrement(&g_vm_gen); return; }
		base = *(const char *const *)args[1];
		size = *(const SIZE_T *)args[2];
	} else base = (const char *)args[1];
	k = InterlockedIncrement(&g_vm_w) - 1;
	g_vm_ring[k & (VM_RING - 1)].base = base;
	g_vm_ring[k & (VM_RING - 1)].size = size;
	InterlockedExchange(&g_vm_ring[k & (VM_RING - 1)].seq, k + 1);
}

/* The ring's ranges applied to the cache: the regions they touch dropped (main thread, from mlr_readable). */
static void mlr_vm_drain(void)
{
	LONG w = g_vm_w;
	int i, k;
	if (w - g_vm_r > VM_RING) { InterlockedIncrement(&g_vm_gen); g_vm_r = w; return; }
	for (; g_vm_r != w; g_vm_r++) {
		const char *lo, *hi;
		int slot = g_vm_r & (VM_RING - 1);
		if (g_vm_ring[slot].seq != g_vm_r + 1) { InterlockedIncrement(&g_vm_gen); g_vm_r = w; return; }	/* (still being written) */
		lo = (const char *)((ULONG_PTR)g_vm_ring[slot].base & ~(ULONG_PTR)0xFFF);
		hi = g_vm_ring[slot].size ? (const char *)(((ULONG_PTR)g_vm_ring[slot].base + g_vm_ring[slot].size + 0xFFF) & ~(ULONG_PTR)0xFFF) : NULL;
		g_vm_ranges++;
		for (i = k = 0; i < g_mlr_nok; i++) {
			int hit = hi ? (g_mlr_ok[i].lo < hi && g_mlr_ok[i].hi > lo)	/* overlaps the range */
				     : (g_mlr_okalloc[i] <= lo && g_mlr_ok[i].hi > lo);	/* (size 0) in the allocation, at or past the base */
			if (hit) { g_vm_dropped++; continue; }
			g_mlr_ok[k] = g_mlr_ok[i]; g_mlr_okkeep[k] = g_mlr_okkeep[i]; g_mlr_okalloc[k] = g_mlr_okalloc[i]; k++;
		}
		g_mlr_nok = k;
	}
	g_mlr_last = 0;
	g_mlr_next = 0;
}

static void mlr_vm_hooks(void)
{
	static const char *const names[] = { "NtFreeVirtualMemory", "NtProtectVirtualMemory", "NtUnmapViewOfSection", "NtUnmapViewOfSectionEx" };
	HMODULE nt = GetModuleHandleA("ntdll.dll");
	BYTE *t;
	int i, n = 0;
	if (g_vm_hooked || !nt) return;
	t = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!t) return;
	for (i = 0; i < 4; i++) {
		BYTE *f = (BYTE *)GetProcAddress(nt, names[i]), *tr = t + i * 64, *p;
		LONGLONG old8, new8;
		DWORD prot;
		if (!f) continue;
		if (f[0] != 0xB8 || ((ULONG_PTR)f & 7)) { say("mlr: %s is not the stub the shim knows - memory checks as before", names[i]); continue; }
		/* pushad; pushfd; lea eax, [esp+0x28] (the call's arguments); push eax; push kind; call vm_note; add esp, 8;
		 * popfd; popad; mov eax, <its service number>; jmp back past that */
		p = tr;
		*p++ = 0x60; *p++ = 0x9C;
		*p++ = 0x8D; *p++ = 0x44; *p++ = 0x24; *p++ = 0x28;
		*p++ = 0x50;
		*p++ = 0x6A; *p++ = (BYTE)i;
		*p++ = 0xE8; *(LONG *)p = (LONG)((DWORD)vm_note - (DWORD)(p + 4)); p += 4;
		*p++ = 0x83; *p++ = 0xC4; *p++ = 0x08;
		*p++ = 0x9D; *p++ = 0x61;
		memcpy(p, f, 5); p += 5;
		*p++ = 0xE9; *(LONG *)p = (LONG)((DWORD)(f + 5) - (DWORD)(p + 4)); p += 4;
		FlushInstructionCache(GetCurrentProcess(), tr, 64);
		old8 = *(volatile LONGLONG *)f;
		new8 = old8;
		((BYTE *)&new8)[0] = 0xE9;
		*(LONG *)((BYTE *)&new8 + 1) = (LONG)((DWORD)tr - (DWORD)(f + 5));
		if (!VirtualProtect(f, 8, PAGE_EXECUTE_READWRITE, &prot)) continue;
		InterlockedCompareExchange64((volatile LONGLONG *)f, new8, old8);	/* (one 8-byte write: no caller sees half of it) */
		VirtualProtect(f, 8, prot, &prot);
		FlushInstructionCache(GetCurrentProcess(), f, 8);
		n++;
	}
	g_vm_hooked = g_vm_installed = n >= 3;	/* (NtUnmapViewOfSectionEx is new in Windows 10; the other three are needed) */
	g_vm_seen = g_vm_gen;
	g_vm_r = g_vm_w;
	say("mlr: memory map changes watched by range (%d of 4 ntdll calls) - readable regions kept across frames%s", n, g_vm_hooked ? "" : ": NOT, too few hooked");
}

/* A kept shape's read begins: its memory asked afresh, once a region. */
static void mlr_fresh_begin(void)
{
	g_mlr_fresh = 1;
	g_mlr_nokf = 0;
}

/* The regions found readable this frame, forgotten: at a frame's end the game may have freed what it drew
 * (a destroyed object, a level swapped) - BigCity: the shadow map read a primitive freed since. */
static void mlr_regions_forget(void)
{
	int i, k;
	if ((unsigned)g_mlr_nok > g_mlr_nokmax) g_mlr_nokmax = g_mlr_nok;
	g_mlr_nno = g_mlr_nextno = 0;		/* (unreadable ones always: memory committed since is no longer left out) */
	if (g_vm_hooked) {			/* the memory map watched: only regions that are not private memory or images go */
		for (i = k = 0; i < g_mlr_nok; i++)
			if (g_mlr_okkeep[i]) { g_mlr_ok[k] = g_mlr_ok[i]; g_mlr_okkeep[k] = 1; g_mlr_okalloc[k] = g_mlr_okalloc[i]; k++; }
		g_mlr_nok = k;
	} else g_mlr_nok = 0;
	g_mlr_last = 0;
	g_mlr_next = 0;
}

/* The top of the game's address space: 2 GB, or nearly 4 GB once MW4.exe is large-address-aware (Ultimate's
 * copy is) - memory scans stopped at 2 GB would miss what the game keeps above it. */
static ULONG_PTR mem_top(void)
{
	static ULONG_PTR top;
	if (!top) {
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		top = (ULONG_PTR)si.lpMaximumApplicationAddress;
	}
	return top;
}

static struct { void *from; const void *p; unsigned n; } g_mlr_noc[16];	/* research: who asks about unreadable memory */
static void mlr_refused(void *from, const void *p)
{
	int i;
	g_mlr_nvqno++;
	for (i = 0; i < 16 && g_mlr_noc[i].from && g_mlr_noc[i].from != from; i++) ;
	if (i < 16) { g_mlr_noc[i].from = from; g_mlr_noc[i].p = p; g_mlr_noc[i].n++; }
}

__attribute__((noinline)) static int mlr_readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mi;
	const char *a = p, *e = a + n;
	int i;
	if (!p || (ULONG_PTR)p < 0x10000 || e < a) return 0;
	g_mlr_nread++;
	if (g_vm_hooked && g_vm_w != g_vm_r) mlr_vm_drain();	/* the memory map changed here and there: those regions asked again */
	if (g_vm_hooked && g_vm_gen != g_vm_seen) {	/* ... or in a way not known: every region asked again */
		g_vm_seen = g_vm_gen;
		g_mlr_nok = g_mlr_last = g_mlr_next = 0;
		g_mlr_nokf = 0;
		g_vm_clears++;
	}
	if (g_mlr_fresh && !g_vm_hooked) {	/* (watched, the regions kept are as good as a fresh answer) */
		for (i = 0; i < g_mlr_nokf; i++)
			if (a >= g_mlr_okf[i].lo && e <= g_mlr_okf[i].hi) return 1;
		goto ask;
	}
	if (g_mlr_last < g_mlr_nok && a >= g_mlr_ok[g_mlr_last].lo && e <= g_mlr_ok[g_mlr_last].hi) return 1;
	for (i = 0; i < g_mlr_nok; i++)
		if (a >= g_mlr_ok[i].lo && e <= g_mlr_ok[i].hi) { g_mlr_last = i; return 1; }
ask:
	for (i = 0; i < g_mlr_nno; i++)
		if (a >= g_mlr_no[i].lo && a < g_mlr_no[i].hi) return 0;
	g_mlr_nvq++;
	if (g_mlr_fresh) g_mlr_nvqf++;
	if (VirtualQuery(p, &mi, sizeof mi) != sizeof mi) { mlr_refused(__builtin_return_address(0), p); return 0; }
	if (mi.State != MEM_COMMIT || !(mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_READ))
	    || (mi.Protect & PAGE_GUARD)) {
		i = g_mlr_nno < 32 ? g_mlr_nno++ : (g_mlr_nextno = (g_mlr_nextno + 1) % 32);
		g_mlr_no[i].lo = mi.BaseAddress;
		g_mlr_no[i].hi = (const char *)mi.BaseAddress + mi.RegionSize;
		mlr_refused(__builtin_return_address(0), p);
		return 0;
	}
	if (e > (const char *)mi.BaseAddress + mi.RegionSize) { mlr_refused(__builtin_return_address(0), p); return 0; }
	if (g_mlr_fresh && !g_vm_hooked) {	/* (this shape's regions only: see g_mlr_fresh) */
		i = g_mlr_nokf < 16 ? g_mlr_nokf++ : (int)(((ULONG_PTR)a >> 12) & 15);
		g_mlr_okf[i].lo = mi.BaseAddress;
		g_mlr_okf[i].hi = (const char *)mi.BaseAddress + mi.RegionSize;
		return 1;
	}
	if (g_mlr_nok < MLR_OK_N) i = g_mlr_nok++;
	else { i = g_mlr_next; g_mlr_next = (g_mlr_next + 1) % MLR_OK_N; }
	g_mlr_okkeep[i] = mi.Type == MEM_PRIVATE || mi.Type == MEM_IMAGE;
	g_mlr_okalloc[i] = mi.AllocationBase;
	g_vm_types[mi.Type == MEM_PRIVATE ? 0 : mi.Type == MEM_IMAGE ? 1 : mi.Type == MEM_MAPPED ? 2 : 3]++;	/* (research: what the regions are) */
	g_mlr_ok[i].lo = mi.BaseAddress;
	g_mlr_ok[i].hi = (const char *)mi.BaseAddress + mi.RegionSize;
	g_mlr_last = i;
	return 1;
}

typedef void (__fastcall *DrawShape_t)(void *clipper, void *edx, DWORD *info);

static void *g_mlr_clipper;		/* the main view's MLRClipper */
static DWORD *g_mlr_light[8];		/* the last shape's active lights (info[10], [11]) */
static int g_mlr_nlight;
static DWORD *g_mlr_flight[64];		/* every light of the frame's shapes */
static int g_mlr_nflight;

static DWORD g_mlr_cap_until;		/* the control port's "mlrcap": every shape drawn till then, to mlrcap\ */
static volatile LONG g_cap_sd, g_cap_ds;		/* (research: during a capture, MLR's sorted draws and DrawShape calls) */
static void r11_mlr_capture(void *clipper, DWORD *info);

static void r11_lamps_after(void *clipper, DWORD *info);	/* r11lamps.c: street lamps drawn as shapes */
static int g_lamps_on = 1, g_lamps_inject = 1;	/* [d3d11] street_lamps, street_lamps_draw */

static void __fastcall mlr_DrawShape(void *clipper, void *edx, DWORD *info)
{
	g_mlr_clipper = clipper;
	if (g_mlr_cap_until) { g_cap_ds++; r11_mlr_capture(clipper, info); }
	if (info && info[10] && (int)info[11] > 0 && (int)info[11] <= 8 && mlr_readable((const void *)info[10], info[11] * 4)) {
		int j, k;
		memcpy(g_mlr_light, (const void *)info[10], info[11] * 4);
		g_mlr_nlight = info[11];
		for (j = 0; j < g_mlr_nlight; j++) {
			for (k = 0; k < g_mlr_nflight && g_mlr_flight[k] != g_mlr_light[j]; k++) ;
			if (k == g_mlr_nflight && g_mlr_nflight < 64) g_mlr_flight[g_mlr_nflight++] = g_mlr_light[j];
		}
	}
	if (g_mlr_nshapes < MLR_SHAPES && info && info[0] && info[8]) {
		g_mlr_shapes[g_mlr_nshapes].shape = (void *)info[0];
		memcpy(g_mlr_shapes[g_mlr_nshapes].m, (const void *)info[8], 48);
		g_mlr_shapes[g_mlr_nshapes].clipper = clipper;
		g_mlr_nshapes++;
	}
	((DrawShape_t)g_mlr_tramp)(clipper, 0, info);
	r11_lamps_after(clipper, info);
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

/* The scene's lights ([d3d11] scene_lights): every Adept light with a place in
 * the world - the map's lamps, searchlights, weapons' and explosions' flashes
 * (gosFX::PointLight -> Adept::TiledLightManager -> a new MLRPointLight) - is
 * an Adept::FiniteLight, built by 0x50A8C0 (thiscall, its MLR light; kept at
 * +0x10) and torn down by 0x50A910, whatever its kind. Both are hooked, so the
 * renderer sees every light, not only those on a shape drawn this frame (a
 * flash over open ground reaches no shape). Found with the Ghidra project in
 * FirestormPlay\re (2026-12-07). */
#define ADEPT_LIGHT_CTOR MW4F_Adept_FiniteLight_ctor
#define ADEPT_LIGHT_DTOR MW4F_Adept_FiniteLight_dtor
#define SCENE_LIGHTS 512
static void *g_scene_light[SCENE_LIGHTS];	/* the live Adept lights */
static int g_scene_nlight, g_scene_lost;	/* (lost: built while the list was full) */
static int g_scene_lights_on = 1;		/* [d3d11] scene_lights; the control port's "r11 scenelights" */
static BYTE *g_lctor_tramp, *g_ldtor_tramp;
typedef void *(__fastcall *LightCtor_t)(void *self, void *edx, void *mlr);
typedef void (__fastcall *LightDtor_t)(void *self, void *edx);

static void *__fastcall mlr_light_ctor(void *self, void *edx, void *mlr)
{
	void *r = ((LightCtor_t)g_lctor_tramp)(self, 0, mlr);
	if (g_scene_nlight < SCENE_LIGHTS) g_scene_light[g_scene_nlight++] = self;
	else g_scene_lost++;
	(void)edx;
	return r;
}

static void __fastcall mlr_light_dtor(void *self, void *edx)
{
	int j;
	for (j = g_scene_nlight - 1; j >= 0; j--)
		if (g_scene_light[j] == self) { g_scene_light[j] = g_scene_light[--g_scene_nlight]; break; }
	(void)edx;
	((LightDtor_t)g_ldtor_tramp)(self, 0);
}

/* A jump at f to mine; the first n bytes (whole, position-independent
 * instructions, checked against want) moved to a trampoline. */
static BYTE *mlr_detour(BYTE *f, const BYTE *want, int n, void *mine)
{
	BYTE *t;
	DWORD old;
	if (memcmp(f, want, n)) return NULL;
	if (!(t = VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))) return NULL;
	memcpy(t, f, n);
	t[n] = 0xE9;
	*(DWORD *)(t + n + 1) = (DWORD)(f + n) - (DWORD)(t + n + 5);
	VirtualProtect(f, n, PAGE_EXECUTE_READWRITE, &old);
	f[0] = 0xE9;
	*(DWORD *)(f + 1) = (DWORD)mine - (DWORD)(f + 5);
	memset(f + 5, 0x90, n - 5);
	VirtualProtect(f, n, old, &old);
	FlushInstructionCache(GetCurrentProcess(), f, n);
	return t;
}

static void mlr_lights_install(void)
{
	static const BYTE ctor[6] = { 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C };	/* push esi; push edi; mov edi, [esp+0Ch] */
	static const BYTE dtor[5] = { 0xA1, 0x78, 0xB3, 0x81, 0x00 };	/* mov eax, [81B378h] (the tile manager) */
	if (g_lctor_tramp) return;
	if (memcmp((BYTE *)ADEPT_LIGHT_CTOR, ctor, 6) || memcmp((BYTE *)ADEPT_LIGHT_DTOR, dtor, 5)) {
		say("mlr: the scene's light constructor is not where this build has it - shapes' lights only");
		return;
	}
	g_ldtor_tramp = mlr_detour((BYTE *)ADEPT_LIGHT_DTOR, dtor, 5, mlr_light_dtor);	/* (the destructor first: no light followed goes unremoved) */
	if (g_ldtor_tramp) g_lctor_tramp = mlr_detour((BYTE *)ADEPT_LIGHT_CTOR, ctor, 6, mlr_light_ctor);
	say(g_lctor_tramp ? "mlr: the scene's lights followed (Adept light constructor/destructor hooked)" : "mlr: scene light hooks failed");
}

/* MLR's light maps: a light with a light map (a lamp's glow, a searchlight's
 * cone, a mech's blob shadow) has the ground's triangles under it projected
 * into the map (MLR_Terrain2::LightMapLighting, vf40) and written to a stream
 * (0x7F827C); MLRLightMap::DrawLightMaps (0x4869D0, cdecl (sorter, flag),
 * called after each shape from DrawShape and from MLRSortByOrder) turns it
 * into primitives (0x7F8258 of them) and hands each to sorter->vtable[6]
 * (thiscall (primitive, 0)). Those are blended draws we leave to the game.
 * Research ("r11 lightmaps 0"): a stand-in sorter whose slot 6 does nothing,
 * so the stream is used up as ever but nothing is drawn. */
#define MLR_DRAWLIGHTMAPS MW4F_MidLevelRenderer_MLRLightMap_DrawLightMaps
#define MLR_LIGHTMAP_PRIMS MW4D_MLRLightMap_PrimCount
typedef void (__cdecl *DrawLightMaps_t)(void *sorter, int flag);
static BYTE *g_lm_tramp;
static int g_lightmaps_on = 1;			/* "r11 lightmaps 0/1" */
static unsigned g_lm_calls, g_lm_prims;		/* (counted, for the log) */
static void __fastcall mlr_lm_add_none(void *self, void *edx, void *prim, int z) { (void)self; (void)edx; (void)prim; (void)z; }
static void *g_lm_none_vt[16];
static void *g_lm_none = g_lm_none_vt;		/* the stand-in sorter: its vtable pointer, then nothing */

static void __cdecl mlr_DrawLightMaps(void *sorter, int flag)
{
	if (!g_lm_none_vt[6]) { int k; for (k = 0; k < 16; k++) g_lm_none_vt[k] = (void *)mlr_lm_add_none; }
	((DrawLightMaps_t)g_lm_tramp)(g_lightmaps_on ? sorter : (void *)&g_lm_none, flag);
	g_lm_calls++;
	g_lm_prims += *(const int *)MLR_LIGHTMAP_PRIMS;
}

static void mlr_lightmaps_install(void)
{
	static const BYTE want[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x74 };	/* push ebp; mov ebp, esp; sub esp, 74h */
	if (g_lm_tramp) return;
	g_lm_tramp = mlr_detour((BYTE *)MLR_DRAWLIGHTMAPS, want, 6, mlr_DrawLightMaps);
	say(g_lm_tramp ? "mlr: MLRLightMap::DrawLightMaps hooked" : "mlr: DrawLightMaps is not where this build has it");
}

/* MLR's sorted draws (SortData, vtable 0x764748: slot 0 triangles, 1 indexed,
 * 2 points, 3 quads, 4 lines - each a call of GameOS's): wrapped so that the
 * renderer knows which Direct3D draws are MLR's. */
#define MLR_SORTDATA_VT MW4VT_MLRSortData
typedef void (__thiscall *mlr_sd_fn)(void *);
static mlr_sd_fn g_mlr_sd[5];
static int g_mlr_drawing;		/* inside one of MLR's sorted draws */
#define MLR_SD(k) static void __fastcall mlr_sd##k(void *self, void *edx) { (void)edx; g_mlr_drawing = 1; if (g_mlr_cap_until) g_cap_sd++; g_mlr_sd[k](self); g_mlr_drawing = 0; }
MLR_SD(0) MLR_SD(1) MLR_SD(2) MLR_SD(3) MLR_SD(4)

static void mlr_sort_install(void)
{
	static void *mine[5] = { mlr_sd0, mlr_sd1, mlr_sd2, mlr_sd3, mlr_sd4 };
	DWORD *vt = (DWORD *)MLR_SORTDATA_VT, old;
	int k;
	if (g_mlr_sd[0]) return;
	if (vt[1] != MW4F_MidLevelRenderer_MLRSortData_vf01 || vt[3] != MW4F_MidLevelRenderer_MLRSortData_vf03) { say("mlr: SortData is not where this build has it"); return; }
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
	n = *(const int *)(s + 0x18);		/* (the array's length) */
	if (n > s[0x1C]) n = s[0x1C];		/* the primitives in use: the byte at +0x1C, as MLRClipper::DrawShape counts them
						 * (0x4CEC90). Shapes made with room for 8 and 1-2 used had their unused slots read as
						 * primitives - leftover floats and colours (0x43B38000, 0xFF00BB00): 9 Dec 2026 */
	if (n <= 0 || n > 256 || !mlr_readable(*prims, (size_t)n * 4)) return 0;
	return n;
}

/* Shapes seen lately: the game culls what is out of view before DrawShape,
 * and the shadow map wants it still (a building behind the camera shades
 * the ground ahead). Each with its matrix and the frame it was last seen;
 * kept 1.5 s. A kept shape is used only while its primitives still have
 * vtables met in live shapes (memory freed and reused fails that). */
#define MLR_KEEP 1024
#define MLR_KEEP_FRAMES 90
static struct { void *shape; float m[12]; DWORD frame; const void *clipper; } g_mlr_keep[MLR_KEEP];
static int g_mlr_nkeep, g_mlr_keep_on;
static DWORD g_mlr_frameno;
static DWORD g_mlr_pvt[16];			/* primitive vtables met */
static int g_mlr_npvt;

static int mlr_shape_prims(void *shape, void ***prims);

static int mlr_pvt_known(DWORD vt)
{
	int k;
	for (k = 0; k < g_mlr_npvt; k++) if (g_mlr_pvt[k] == vt) return 1;
	return 0;
}

static void mlr_keep_frame(void)
{
	int i, k;
	g_mlr_frameno++;
	for (i = 0; i < g_mlr_nshapes; i++) {
		void **prims;
		int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims);
		for (k = 0; k < np && g_mlr_npvt < 16; k++) {
			DWORD vt;
			if (!mlr_readable(prims[k], 4)) continue;
			vt = *(const DWORD *)prims[k];
			if (!mlr_pvt_known(vt)) g_mlr_pvt[g_mlr_npvt++] = vt;
		}
		{	/* one at its view's camera (the sky box, the cockpit shell) is never kept: drawn again
			 * from where the camera was, the sky box's 500 m walls cast over everything - a great
			 * dark square that came and went as the 'Mech turned (5 December) */
			const float *cc = g_mlr_shapes[i].clipper, *M = g_mlr_shapes[i].m;
			if (cc && mlr_readable(cc, 0x74)) {
				float dx = M[3] - cc[20], dy = M[7] - cc[24], dz = M[11] - cc[28];
				if (dx * dx + dy * dy + dz * dz < 4.0f) continue;
			}
		}
		for (k = 0; k < g_mlr_nkeep && g_mlr_keep[k].shape != g_mlr_shapes[i].shape; k++) ;
		if (k == g_mlr_nkeep) { if (g_mlr_nkeep == MLR_KEEP) continue; g_mlr_nkeep++; }
		g_mlr_keep[k].shape = g_mlr_shapes[i].shape;
		memcpy(g_mlr_keep[k].m, g_mlr_shapes[i].m, 48);
		g_mlr_keep[k].frame = g_mlr_frameno;
		g_mlr_keep[k].clipper = g_mlr_shapes[i].clipper;
	}
	for (k = 0; k < g_mlr_nkeep; )
		if (g_mlr_frameno - g_mlr_keep[k].frame > MLR_KEEP_FRAMES) g_mlr_keep[k] = g_mlr_keep[--g_mlr_nkeep];
		else k++;
}

/* A kept shape still sound: all its primitives of classes met live. */
static int mlr_keep_ok(void *shape)
{
	void **prims;
	int np = mlr_shape_prims(shape, &prims), k;
	if (np <= 0) return 0;
	for (k = 0; k < np; k++) if (!mlr_readable(prims[k], 4) || !mlr_pvt_known(*(const DWORD *)prims[k])) return 0;
	return 1;
}

static void mlr_frame_done(void)
{
	if (g_mlr_keep_on) mlr_keep_frame();
	g_mlr_nshapes = 0;
	mlr_regions_forget();		/* (all of them, or - the memory map watched - those not kept across frames) */
	g_mlr_nflight = 0;
}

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
#define GOS_TEX_SURFACE MW4F_gos_TextureSurface
#define MLR_TEXTURE_VT MW4VT_MidLevelRenderer_MLRTexture
#define MLR_NTEX 4096
typedef LPDIRECTDRAWSURFACE7 (__fastcall *GosTexSurface_t)(void *tex, void *edx);
static struct { void *gos; LPDIRECTDRAWSURFACE7 s; } g_gos_tex[MLR_NTEX];
static int g_ngos_tex;
static struct { DWORD handle; void *gos; DWORD asked; } g_mlr_tex[MLR_NTEX];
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
	g_gos_tex[i].s = keep;			/* not held: GameOS destroys its surfaces whatever their count */
	return s;
}

/* Every couple of seconds: the destroyed surfaces forgotten. */
static void mlr_tex_sweep(void)
{
	static int frames;
	int i;
	if (++frames < 120) return;
	frames = 0;
	for (i = 0; i < g_ngos_tex; )
		if (!mlr_live_surface(g_gos_tex[i].s)) g_gos_tex[i] = g_gos_tex[--g_ngos_tex];
		else i++;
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
	if (!mlr_readable(g_mlr_pool, 0x30) || g_mlr_pool[0] != MW4VT_MidLevelRenderer_MLRTexturePool) { g_mlr_pool = NULL; return; }
	cap = g_mlr_pool[7];
	arr = g_mlr_pool + 10;			/* inline: entry handle >> 3 */
	if (cap > 0x4000 || !mlr_readable(arr, cap * 4)) return;
	for (i = 0; i < cap; i++) {
		const DWORD *q = (const DWORD *)arr[i], *img;
		int k;
		if (!q || !mlr_readable(q, 0x30) || q[0] != MLR_TEXTURE_VT) continue;
		img = (const DWORD *)q[11];
		if ((q[7] & 7) != 1 || !mlr_readable(img, 0x20) || img[0] != MW4VT_MidLevelRenderer_GOSImage) continue;
		for (k = 0; k < g_nmlr_tex && g_mlr_tex[k].handle != q[7]; k++) ;
		if (k == g_nmlr_tex) { if (g_nmlr_tex == MLR_NTEX) continue; g_nmlr_tex++; }
		g_mlr_tex[k].handle = q[7];
		g_mlr_tex[k].gos = (void *)img[7];
	}
}

/* A slice of the MLRTexture scan (8 MB, stopping inside a region if need
 * be); call once a frame. */
/* Memory read without faulting - another thread may free it between our
 * look at its region and the read: 1 if all n bytes were copied. */
static int mlr_copy(void *dst, const void *src, size_t n)
{
	SIZE_T got = 0;
	return ReadProcessMemory(GetCurrentProcess(), src, dst, n, &got) && got == n;
}

/* An MLRTexture's first 13 words, met by the scan: its pool (then the scan
 * is done: 1), or at least its handle and image. */
static int mlr_tex_met(const DWORD *q)
{
	const DWORD *img = (const DWORD *)q[11];
	int k;
	if ((q[7] & 7) != 1 || !mlr_readable(img, 0x20) || img[0] != MW4VT_MidLevelRenderer_GOSImage) return 0;
	if (mlr_readable((const void *)q[12], 0x30) && *(const DWORD *)q[12] == MW4VT_MidLevelRenderer_MLRTexturePool) {
		g_mlr_pool = (const DWORD *)q[12];
		mlr_pool_refresh();
		say("mlr: MLR's texture pool at %p: %d textures", (void *)g_mlr_pool, g_nmlr_tex);
		return 1;
	}
	for (k = 0; k < g_nmlr_tex && g_mlr_tex[k].handle != q[7]; k++) ;
	if (k == g_nmlr_tex) { if (g_nmlr_tex == MLR_NTEX) return 0; g_nmlr_tex++; }
	g_mlr_tex[k].handle = q[7];
	g_mlr_tex[k].gos = (void *)img[7];
	return 0;
}

/* A slice of the scan for an MLRTexture (8 MB a frame, read by copies of
 * 64 KB), until one leads to their pool. */
static void mlr_tex_scan(void)
{
	static DWORD buf[16384];
	MEMORY_BASIC_INFORMATION mi;
	size_t budget = 8u << 20;
	while (g_mlr_tscan && budget && (ULONG_PTR)g_mlr_tscan < mem_top() && VirtualQuery(g_mlr_tscan, &mi, sizeof mi) == sizeof mi) {
		char *end = (char *)mi.BaseAddress + mi.RegionSize;
		if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD)) {
			char *p = (char *)(((ULONG_PTR)g_mlr_tscan + 3) & ~(ULONG_PTR)3);
			while (p < end && budget) {
				size_t n = (size_t)(end - p) < sizeof buf ? (size_t)(end - p) : sizeof buf, k;
				if (mlr_copy(buf, p, n))
					for (k = 0; k < n / 4; k++)
						if (buf[k] == MLR_TEXTURE_VT) {
							DWORD q[13];
							if (mlr_copy(q, p + k * 4, sizeof q) && mlr_tex_met(q)) { g_mlr_tscan = NULL; return; }
						}
				p += n;
				budget = budget > n ? budget - n : 0;
			}
			g_mlr_tscan = p;
			if (p < end) return;			/* the rest of the region next frame */
			continue;
		}
		g_mlr_tscan = end;
	}
	if (g_mlr_tscan && (ULONG_PTR)g_mlr_tscan >= mem_top()) {
		say("mlr: %d MLR textures found (no pool)", g_nmlr_tex);
		g_mlr_tscan = NULL;
	}
}

/* The DirectDraw surface of a primitive's texture, or NULL. */
static LPDIRECTDRAWSURFACE7 mlr_handle_surface(DWORD h);

static LPDIRECTDRAWSURFACE7 mlr_prim_surface(void *prim)
{
	if (!mlr_readable((const BYTE *)prim + 0x24, 4)) return NULL;
	return mlr_handle_surface(*(const DWORD *)((const BYTE *)prim + 0x24));
}

/* An MLR texture handle's surface (as GameOS's drawing finds it). */
static LPDIRECTDRAWSURFACE7 mlr_handle_surface(DWORD h)
{
	void *gos = NULL;
	LPDIRECTDRAWSURFACE7 s;
	int k, at = -1;
	h &= 0x7FFF;			/* bit 15 is a flag of the state's */
	if (!h) return NULL;
	for (k = 0; k < g_nmlr_tex; k++)
		if (g_mlr_tex[k].handle == h) { gos = g_mlr_tex[k].gos; at = k; break; }
	if (!gos) {
		if (g_mlr_pool && GetTickCount() - g_mlr_tscan_at > 1000) {	/* a new texture: its pool again */
			g_mlr_tscan_at = GetTickCount();
			mlr_pool_refresh();
		} else if (!g_mlr_pool && !g_mlr_tscan && GetTickCount() - g_mlr_tscan_at > 60000) {
			g_mlr_tscan_at = GetTickCount();
			g_mlr_tscan = (char *)0x10000;
		}
		{
			static DWORD said;
			if (GetTickCount() - said > 5000) { said = GetTickCount(); say("mlr: MLR texture %lX not in the pool (%d known)", (unsigned long)h, g_nmlr_tex); }
		}
		return NULL;
	}
	for (k = 0; k < g_ngos_tex; k++)
		if (g_gos_tex[k].gos == gos && mlr_live_surface(g_gos_tex[k].s)) return g_gos_tex[k].s;
	/* Not met lately (the game has not drawn with it, or its surface went):
	 * GameOS's own lookup, as its drawing does - once a second at most. */
	if (GetTickCount() - g_mlr_tex[at].asked < 1000 || !mlr_readable(gos, 0x20)) return NULL;
	g_mlr_tex[at].asked = GetTickCount();
	s = mlr_GosTexSurface(gos, NULL);
	if (!mlr_live_surface(s)) {
		static DWORD said;
		if (GetTickCount() - said > 5000) {
			said = GetTickCount();
			say("mlr: GameOS has no live surface for MLR texture %lX (GameOS texture %p: %08lX %08lX %08lX %08lX %08lX %08lX; lookup gave %p)", (unsigned long)h, gos,
			    (unsigned long)((DWORD *)gos)[0], (unsigned long)((DWORD *)gos)[1], (unsigned long)((DWORD *)gos)[2], (unsigned long)((DWORD *)gos)[3],
			    (unsigned long)((DWORD *)gos)[4], (unsigned long)((DWORD *)gos)[5], (void *)s);
		}
		return NULL;
	}
	return s;
}

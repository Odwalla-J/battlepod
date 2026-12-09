/* d3dprobe.c: what GameOS asks of Direct3D 7, counted ([probe] d3d7=1).
 *
 * Included by ddraw.c. The IDirect3DDevice7 vtable (shared by every device
 * the game makes) is patched once the game has a device; every call is
 * counted per device, and every 10 s the tables go to d3d7-probe-<role>.txt:
 * draw calls by primitive and vertex format, transforms, render and texture
 * stage states with the values seen, textures by format. It is the map for
 * a renderer that takes these calls over. */

#include <d3d.h>

#define PR_DEVS 32
#define PR_KEYS 512
#define PR_VALS 8

struct pr_count { DWORD key, n; DWORD vals[PR_VALS]; int nvals; double sum; };

struct pr_dev {
	void *dev;
	DWORD calls[64];
	struct pr_count draws[PR_KEYS];		/* key: method << 24 | primtype << 16 | fvf */
	int ndraws;
	struct pr_count rs[PR_KEYS];		/* key: state */
	int nrs;
	struct pr_count tss[PR_KEYS];		/* key: stage << 8 | type */
	int ntss;
	struct pr_count xf[32];			/* key: transform type */
	int nxf;
	struct pr_count clears[16];		/* key: flags */
	int nclears;
	DWORD frames;
	int main;			/* GameOS's device when the main view was presented */
	D3DVIEWPORT7 vp;
	float zmin, zmax, rhwmin, rhwmax;
};

static struct pr_dev g_pr[PR_DEVS];
static struct pr_count g_prcallers[PR_KEYS];
static int g_nprcallers;
static CRITICAL_SECTION g_prlock;
/* Each kind of device (HAL, T&L HAL...) has its own vtable. */
#define PR_VTBLS 512
static void **g_prvt[PR_VTBLS];
static void *g_pro[PR_VTBLS][64];
static int g_nprvt, g_prinit;

static void *pr_orig(void *dev, int slot)
{
	void **vt = *(void ***)dev;
	int i;
	for (i = 0; i < g_nprvt; i++)
		if (g_prvt[i] == vt) return g_pro[i][slot];
	say("probe: a call through vtable %p we do not know - slot %d", (void *)vt, slot);
	return g_pro[0][slot];
}

struct pr_tex { void *s; DWORD w, h, bits, rm, gm, bm, am, caps, fourcc; };
static struct pr_tex g_prtex[4096];
static int g_nprtex;

static struct pr_dev *pr_dev(void *dev)
{
	int i;
	for (i = 0; i < PR_DEVS; i++)
		if (g_pr[i].dev == dev) return &g_pr[i];
	for (i = 0; i < PR_DEVS; i++)
		if (!g_pr[i].dev) {
			g_pr[i].dev = dev;
			g_pr[i].zmin = g_pr[i].rhwmin = 1e30f;
			g_pr[i].zmax = g_pr[i].rhwmax = -1e30f;
			return &g_pr[i];
		}
	return NULL;
}

static void pr_add(struct pr_count *t, int *n, int max, DWORD key, DWORD val, double amount)
{
	int i, k;
	for (i = 0; i < *n && t[i].key != key; i++) ;
	if (i == *n) {
		if (*n >= max) return;
		memset(&t[i], 0, sizeof t[i]);
		t[i].key = key;
		(*n)++;
	}
	t[i].n++;
	t[i].sum += amount;
	for (k = 0; k < t[i].nvals && t[i].vals[k] != val; k++) ;
	if (k == t[i].nvals && k < PR_VALS) t[i].vals[t[i].nvals++] = val;
}

#define PR_ORIG(slot) pr_orig(dev, slot)

static void pr_vertices(struct pr_dev *p, DWORD fvf, const void *v, DWORD n)
{
	DWORD stride, i;
	if (!v || (fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW) return;
	stride = 16;
	if (fvf & D3DFVF_DIFFUSE) stride += 4;
	if (fvf & D3DFVF_SPECULAR) stride += 4;
	stride += 8 * ((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
	for (i = 0; i < n && i < 64; i++) {
		const float *f = (const float *)((const char *)v + i * stride);
		if (f[2] < p->zmin) p->zmin = f[2];
		if (f[2] > p->zmax) p->zmax = f[2];
		if (f[3] < p->rhwmin) p->rhwmin = f[3];
		if (f[3] > p->rhwmax) p->rhwmax = f[3];
	}
}

typedef HRESULT (WINAPI *PrDP_t)(void *, D3DPRIMITIVETYPE, DWORD, LPVOID, DWORD, DWORD);
typedef HRESULT (WINAPI *PrDIP_t)(void *, D3DPRIMITIVETYPE, DWORD, LPVOID, DWORD, LPWORD, DWORD, DWORD);
typedef HRESULT (WINAPI *PrDPVB_t)(void *, D3DPRIMITIVETYPE, LPDIRECT3DVERTEXBUFFER7, DWORD, DWORD, DWORD);
typedef HRESULT (WINAPI *PrDIPVB_t)(void *, D3DPRIMITIVETYPE, LPDIRECT3DVERTEXBUFFER7, DWORD, DWORD, LPWORD, DWORD, DWORD);
typedef HRESULT (WINAPI *PrDPS_t)(void *, D3DPRIMITIVETYPE, DWORD, LPD3DDRAWPRIMITIVESTRIDEDDATA, DWORD, DWORD);
typedef HRESULT (WINAPI *PrDIPS_t)(void *, D3DPRIMITIVETYPE, DWORD, LPD3DDRAWPRIMITIVESTRIDEDDATA, DWORD, LPWORD, DWORD, DWORD);
typedef HRESULT (WINAPI *PrSRS_t)(void *, D3DRENDERSTATETYPE, DWORD);
typedef HRESULT (WINAPI *PrSTSS_t)(void *, DWORD, D3DTEXTURESTAGESTATETYPE, DWORD);
typedef HRESULT (WINAPI *PrST_t)(void *, DWORD, LPDIRECTDRAWSURFACE7);
typedef HRESULT (WINAPI *PrXF_t)(void *, D3DTRANSFORMSTATETYPE, LPD3DMATRIX);
typedef HRESULT (WINAPI *PrClear_t)(void *, DWORD, LPD3DRECT, DWORD, D3DCOLOR, D3DVALUE, DWORD);
typedef HRESULT (WINAPI *PrVP_t)(void *, LPD3DVIEWPORT7);
typedef HRESULT (WINAPI *PrNoArg_t)(void *);
typedef HRESULT (WINAPI *PrPtr_t)(void *, void *);
typedef HRESULT (WINAPI *PrPtrD_t)(void *, void *, DWORD);
typedef HRESULT (WINAPI *PrDPtr_t)(void *, DWORD, void *);
typedef HRESULT (WINAPI *PrDD_t)(void *, DWORD, DWORD);

static void pr_retake(void *dev);
static void pr_after(void *dev);
static int g_probe_on;
#define PR_ENTER(slot) struct pr_dev *p = NULL; EnterCriticalSection(&g_prlock); pr_retake(dev); if (g_probe_on && (p = pr_dev(dev))) p->calls[slot]++
#define PR_LEAVE LeaveCriticalSection(&g_prlock)

static HRESULT WINAPI pr_DrawPrimitive(void *dev, D3DPRIMITIVETYPE t, DWORD fvf, LPVOID v, DWORD n, DWORD fl)
{
	PR_ENTER(25);
	if (p) { pr_add(p->draws, &p->ndraws, PR_KEYS, 25u << 24 | (DWORD)t << 16 | (fvf & 0xFFFF), fvf, n); pr_vertices(p, fvf, v, n); }
	PR_LEAVE;
	r11_draw(dev, t, fvf, v, n, NULL, 0);
	if (!r11_d3d7_draws(dev)) return D3D_OK;
	{ HRESULT hr_ = ((PrDP_t)PR_ORIG(25))(dev, t, fvf, v, n, fl); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_DrawIndexedPrimitive(void *dev, D3DPRIMITIVETYPE t, DWORD fvf, LPVOID v, DWORD n, LPWORD ix, DWORD ni, DWORD fl)
{
	PR_ENTER(26);
	pr_add(g_prcallers, &g_nprcallers, PR_KEYS, (DWORD)__builtin_return_address(0), 26, 1);
	if (p) { pr_add(p->draws, &p->ndraws, PR_KEYS, 26u << 24 | (DWORD)t << 16 | (fvf & 0xFFFF), fvf, ni); pr_vertices(p, fvf, v, n); }
	PR_LEAVE;
	if (p && p->frames > 600 && p->frames < 602) {	/* research: who draws, in a mission (the saved-EBP chain) */
		static int told;
		DWORD *fp = (DWORD *)__builtin_frame_address(0), k;
		char line[256];
		int len = 0;
		for (k = 0; k < 12 && fp && len < 230; k++) {
			DWORD *next = (DWORD *)fp[0];
			len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)fp[1]);
			if (next <= fp || next > fp + 0x10000) break;
			fp = next;
		}
		if (told++ < 400) say("probe: DIP %lu from%s", (unsigned long)ni, line);
	}
	r11_draw(dev, t, fvf, v, n, ix, ni);
	if (!r11_d3d7_draws(dev)) return D3D_OK;
	{ HRESULT hr_ = ((PrDIP_t)PR_ORIG(26))(dev, t, fvf, v, n, ix, ni, fl); pr_after(dev); return hr_; }
}

static DWORD pr_vbfvf(LPDIRECT3DVERTEXBUFFER7 vb)
{
	D3DVERTEXBUFFERDESC d;
	memset(&d, 0, sizeof d);
	d.dwSize = sizeof d;
	if (vb && SUCCEEDED(IDirect3DVertexBuffer7_GetVertexBufferDesc(vb, &d))) return d.dwFVF;
	return 0xFFFF;
}

static HRESULT WINAPI pr_DrawPrimitiveVB(void *dev, D3DPRIMITIVETYPE t, LPDIRECT3DVERTEXBUFFER7 vb, DWORD s, DWORD n, DWORD fl)
{
	PR_ENTER(31);
	if (p) pr_add(p->draws, &p->ndraws, PR_KEYS, 31u << 24 | (DWORD)t << 16 | (pr_vbfvf(vb) & 0xFFFF), 0, n);
	PR_LEAVE;
	{ HRESULT hr_ = ((PrDPVB_t)PR_ORIG(31))(dev, t, vb, s, n, fl); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_DrawIndexedPrimitiveVB(void *dev, D3DPRIMITIVETYPE t, LPDIRECT3DVERTEXBUFFER7 vb, DWORD s, DWORD n, LPWORD ix, DWORD ni, DWORD fl)
{
	PR_ENTER(32);
	if (p) pr_add(p->draws, &p->ndraws, PR_KEYS, 32u << 24 | (DWORD)t << 16 | (pr_vbfvf(vb) & 0xFFFF), 0, ni);
	PR_LEAVE;
	{ HRESULT hr_ = ((PrDIPVB_t)PR_ORIG(32))(dev, t, vb, s, n, ix, ni, fl); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_DrawPrimitiveStrided(void *dev, D3DPRIMITIVETYPE t, DWORD fvf, LPD3DDRAWPRIMITIVESTRIDEDDATA v, DWORD n, DWORD fl)
{
	PR_ENTER(29);
	if (p) pr_add(p->draws, &p->ndraws, PR_KEYS, 29u << 24 | (DWORD)t << 16 | (fvf & 0xFFFF), fvf, n);
	PR_LEAVE;
	{ HRESULT hr_ = ((PrDPS_t)PR_ORIG(29))(dev, t, fvf, v, n, fl); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_DrawIndexedPrimitiveStrided(void *dev, D3DPRIMITIVETYPE t, DWORD fvf, LPD3DDRAWPRIMITIVESTRIDEDDATA v, DWORD n, LPWORD ix, DWORD ni, DWORD fl)
{
	PR_ENTER(30);
	if (p) pr_add(p->draws, &p->ndraws, PR_KEYS, 30u << 24 | (DWORD)t << 16 | (fvf & 0xFFFF), fvf, ni);
	PR_LEAVE;
	{ HRESULT hr_ = ((PrDIPS_t)PR_ORIG(30))(dev, t, fvf, v, n, ix, ni, fl); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_SetRenderState(void *dev, D3DRENDERSTATETYPE s, DWORD v)
{
	PR_ENTER(20);
	if (p) pr_add(p->rs, &p->nrs, PR_KEYS, s, v, 1);
	PR_LEAVE;
	r11_set_render_state(dev, s, v);
	{ HRESULT hr_ = ((PrSRS_t)PR_ORIG(20))(dev, s, v); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_SetTextureStageState(void *dev, DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD v)
{
	PR_ENTER(37);
	if (p) pr_add(p->tss, &p->ntss, PR_KEYS, st << 8 | t, v, 1);
	PR_LEAVE;
	r11_set_tss(dev, st, t, v);
	{ HRESULT hr_ = ((PrSTSS_t)PR_ORIG(37))(dev, st, t, v); pr_after(dev); return hr_; }
}

static void pr_texture(LPDIRECTDRAWSURFACE7 s)
{
	DDSURFACEDESC2 sd;
	int i;
	if (!s) return;
	for (i = 0; i < g_nprtex; i++)
		if (g_prtex[i].s == s) return;
	if (g_nprtex >= 4096) return;
	memset(&sd, 0, sizeof sd);
	sd.dwSize = sizeof sd;
	if (FAILED(IDirectDrawSurface7_GetSurfaceDesc(s, &sd))) return;
	g_prtex[g_nprtex].s = s;
	g_prtex[g_nprtex].w = sd.dwWidth;
	g_prtex[g_nprtex].h = sd.dwHeight;
	g_prtex[g_nprtex].bits = sd.ddpfPixelFormat.dwRGBBitCount;
	g_prtex[g_nprtex].rm = sd.ddpfPixelFormat.dwRBitMask;
	g_prtex[g_nprtex].gm = sd.ddpfPixelFormat.dwGBitMask;
	g_prtex[g_nprtex].bm = sd.ddpfPixelFormat.dwBBitMask;
	g_prtex[g_nprtex].am = sd.ddpfPixelFormat.dwRGBAlphaBitMask;
	g_prtex[g_nprtex].caps = sd.ddsCaps.dwCaps;
	g_prtex[g_nprtex].fourcc = (sd.ddpfPixelFormat.dwFlags & DDPF_FOURCC) ? sd.ddpfPixelFormat.dwFourCC : 0;
	g_nprtex++;
}

static HRESULT WINAPI pr_SetTexture(void *dev, DWORD st, LPDIRECTDRAWSURFACE7 s)
{
	PR_ENTER(35);
	{
		/* GameOS's SetTexture wrapper calls us: the wrapper's own caller is
		 * the next return address into MW4.exe up the stack. */
		DWORD *sp = (DWORD *)__builtin_frame_address(0), k, ra = 0, wrapper = (DWORD)__builtin_return_address(0);
		for (k = 2; k < 40 && !ra; k++)
			if (sp[k] >= 0x401000 && sp[k] < 0x6E4000 && sp[k] != wrapper) ra = sp[k];
		pr_add(g_prcallers, &g_nprcallers, PR_KEYS, ra, 35, 1);
	}
	if (p) pr_add(p->tss, &p->ntss, PR_KEYS, st << 8 | 0xFF, s ? 1 : 0, 1);
	if (g_probe_on) pr_texture(s);
	PR_LEAVE;
	r11_set_texture(dev, st, s);
	{ HRESULT hr_ = ((PrST_t)PR_ORIG(35))(dev, st, s); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_SetTransform(void *dev, D3DTRANSFORMSTATETYPE t, LPD3DMATRIX m)
{
	PR_ENTER(11);
	if (p) pr_add(p->xf, &p->nxf, 32, t, 0, 1);
	PR_LEAVE;
	{ HRESULT hr_ = ((PrXF_t)PR_ORIG(11))(dev, t, m); pr_after(dev); return hr_; }
}

static int pr_flip_probe(void) { static int on = -1; if (on < 0) on = cfg_int("probe", "radar", 0) == 2; return on; }
static HRESULT WINAPI pr_Clear(void *dev, DWORD n, LPD3DRECT r, DWORD fl, D3DCOLOR c, D3DVALUE z, DWORD s)
{
	PR_ENTER(10);
	if (p) pr_add(p->clears, &p->nclears, 16, fl, c, n);
	PR_LEAVE;
	if (pr_flip_probe() && (fl & D3DCLEAR_ZBUFFER)) {
		static int nc;
		LPDIRECTDRAWSURFACE7 rt = NULL;
		if (nc < 60) { nc++; IDirect3DDevice7_GetRenderTarget((LPDIRECT3DDEVICE7)dev, &rt);
			say("probe: device %p Clear %lX into %p [%ld,%ld-%ld,%ld]", dev, (unsigned long)fl, (void *)rt, n && r ? r[0].x1 : -1, n && r ? r[0].y1 : -1, n && r ? r[0].x2 : -1, n && r ? r[0].y2 : -1);
			if (rt) IDirectDrawSurface7_Release(rt); }
	}
	if (p && p->frames > 600 && p->frames < 604) {	/* who clears, in a mission: the stack's code addresses */
		DWORD *fp = (DWORD *)__builtin_frame_address(0), k;
		char line[256];
		int len = 0;
		/* the saved-EBP chain: each frame's return address */
		for (k = 0; k < 16 && fp && len < 230; k++) {
			DWORD *next = (DWORD *)fp[0];
			len += snprintf(line + len, sizeof line - len, " %08lX", (unsigned long)fp[1]);
			if (next <= fp || next > fp + 0x10000) break;
			fp = next;
		}
		say("probe: Clear %lX from%s", (unsigned long)fl, line);
	}
	r11_clear(dev, n, r, fl, c, z, s);
	{ HRESULT hr_ = ((PrClear_t)PR_ORIG(10))(dev, n, r, fl, c, z, s); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_SetViewport(void *dev, LPD3DVIEWPORT7 vp)
{
	PR_ENTER(13);
	if (p && vp) p->vp = *vp;
	PR_LEAVE;
	r11_set_viewport(dev, vp);
	{ HRESULT hr_ = ((PrVP_t)PR_ORIG(13))(dev, vp); pr_after(dev); return hr_; }
}

static HRESULT WINAPI pr_BeginScene(void *dev)
{
	PR_ENTER(5);
	if (p) p->frames++;
	PR_LEAVE;
	{ HRESULT hr_ = ((PrNoArg_t)PR_ORIG(5))(dev); pr_after(dev); return hr_; }
}

/* The rest: counted only. */
#define PR_COUNT_ONLY(slot, name, type, params, args) \
static HRESULT WINAPI name params { PR_ENTER(slot); PR_LEAVE; { HRESULT hr_ = ((type)PR_ORIG(slot)) args; pr_after(dev); return hr_; } }
PR_COUNT_ONLY(6, pr_EndScene, PrNoArg_t, (void *dev), (dev))
static void r11r_set_rt(void *dev7, LPDIRECTDRAWSURFACE7 s);
static HRESULT WINAPI pr_SetRenderTarget(void *dev, void *s, DWORD f)
{
	PR_ENTER(8);
	PR_LEAVE;
	if (pr_flip_probe() && s) {	/* PROBE ([probe] radar = 2): who renders into what (the radar's 'Mech flipbook) */
		static void *last[8]; static int n;
		DDSURFACEDESC2 sd; int k;
		for (k = 0; k < 8 && last[k] != dev; k++) ;
		memset(&sd, 0, sizeof sd); sd.dwSize = sizeof sd;
		IDirectDrawSurface7_GetSurfaceDesc((LPDIRECTDRAWSURFACE7)s, &sd);
		if (n < 120 && (sd.dwWidth != 512 || sd.dwHeight != 1024) && (sd.dwWidth != 640 || sd.dwHeight != 480)) {
			n++; say("probe: device %p SetRenderTarget %p %lux%lu caps %08lX", dev, s, sd.dwWidth, sd.dwHeight, sd.ddsCaps.dwCaps);
		}
	}
	r11r_set_rt(dev, (LPDIRECTDRAWSURFACE7)s);	/* (the radar's: its back buffer or a texture) */
	{ HRESULT hr_ = ((PrPtrD_t)PR_ORIG(8))(dev, s, f); pr_after(dev); return hr_; }
}
PR_COUNT_ONLY(16, pr_SetMaterial, PrPtr_t, (void *dev, void *m), (dev, m))
PR_COUNT_ONLY(18, pr_SetLight, PrDPtr_t, (void *dev, DWORD i, void *l), (dev, i, l))
PR_COUNT_ONLY(39, pr_ApplyStateBlock, PrPtr_t, (void *dev, void *b), (dev, b))
PR_COUNT_ONLY(43, pr_Load, PrPtr_t, (void *dev, void *a), (dev, a))
PR_COUNT_ONLY(44, pr_LightEnable, PrDD_t, (void *dev, DWORD i, DWORD on), (dev, i, on))

static const char *pr_prim(DWORD t)
{
	static const char *n[] = { "?", "points", "lines", "linestrip", "tris", "tristrip", "trifan" };
	return t < 7 ? n[t] : "?";
}

static const char *pr_method(DWORD m)
{
	switch (m) {
	case 25: return "DrawPrimitive";
	case 26: return "DrawIndexedPrimitive";
	case 29: return "DrawPrimitiveStrided";
	case 30: return "DrawIndexedPrimitiveStrided";
	case 31: return "DrawPrimitiveVB";
	case 32: return "DrawIndexedPrimitiveVB";
	}
	return "?";
}

static void pr_vals(FILE *f, struct pr_count *c)
{
	int k;
	fprintf(f, " values");
	for (k = 0; k < c->nvals; k++) fprintf(f, " %lX", (unsigned long)c->vals[k]);
	if (c->nvals == PR_VALS) fprintf(f, " ...");
	fputc('\n', f);
}

static void pr_report(void)
{
	static const char *names[64] = {
		[5] = "BeginScene", [6] = "EndScene", [8] = "SetRenderTarget", [10] = "Clear",
		[11] = "SetTransform", [13] = "SetViewport", [16] = "SetMaterial", [18] = "SetLight",
		[20] = "SetRenderState", [25] = "DrawPrimitive", [26] = "DrawIndexedPrimitive",
		[29] = "DrawPrimitiveStrided", [30] = "DrawIndexedPrimitiveStrided",
		[31] = "DrawPrimitiveVB", [32] = "DrawIndexedPrimitiveVB", [35] = "SetTexture",
		[37] = "SetTextureStageState", [39] = "ApplyStateBlock", [43] = "Load", [44] = "LightEnable" };
	char path[MAX_PATH];
	FILE *f;
	int i, j;

	snprintf(path, sizeof path, "%sd3d7-probe-%s.txt", g_dir, g_role);
	f = fopen(path, "w");
	if (!f) return;
	EnterCriticalSection(&g_prlock);
	for (i = 0; i < PR_DEVS; i++) {
		struct pr_dev *p = &g_pr[i];
		const char *what = p->main ? "main" : "mfd/radar";
		if (!p->dev) continue;
		fprintf(f, "device %p (%s): %lu scenes, viewport %lu,%lu %lux%lu z %.3f..%.3f\n",
			p->dev, what, (unsigned long)p->frames, (unsigned long)p->vp.dwX, (unsigned long)p->vp.dwY,
			(unsigned long)p->vp.dwWidth, (unsigned long)p->vp.dwHeight, p->vp.dvMinZ, p->vp.dvMaxZ);
		fprintf(f, "  pretransformed vertices: z %.4f..%.4f, rhw %.5f..%.5f\n", p->zmin, p->zmax, p->rhwmin, p->rhwmax);
		fprintf(f, "  calls:");
		for (j = 0; j < 64; j++)
			if (p->calls[j]) fprintf(f, " %s %lu", names[j] ? names[j] : "?", (unsigned long)p->calls[j]);
		fprintf(f, "\n  draws (method, primitive, FVF: calls, vertices or indices):\n");
		for (j = 0; j < p->ndraws; j++) {
			DWORD k2 = p->draws[j].key;
			fprintf(f, "    %-28s %-9s FVF %04lX: %lu calls, %.0f\n", pr_method(k2 >> 24), pr_prim((k2 >> 16) & 0xFF),
				(unsigned long)(k2 & 0xFFFF), (unsigned long)p->draws[j].n, p->draws[j].sum);
		}
		fprintf(f, "  transforms:");
		for (j = 0; j < p->nxf; j++) fprintf(f, " %lu x%lu", (unsigned long)p->xf[j].key, (unsigned long)p->xf[j].n);
		fprintf(f, "\n  clears:");
		for (j = 0; j < p->nclears; j++) fprintf(f, " flags %lX x%lu", (unsigned long)p->clears[j].key, (unsigned long)p->clears[j].n);
		fprintf(f, "\n  render states (state: sets, values):\n");
		for (j = 0; j < p->nrs; j++) {
			fprintf(f, "    %3lu: %lu", (unsigned long)p->rs[j].key, (unsigned long)p->rs[j].n);
			pr_vals(f, &p->rs[j]);
		}
		fprintf(f, "  texture stage states (stage/type, 255 = SetTexture: sets, values):\n");
		for (j = 0; j < p->ntss; j++) {
			fprintf(f, "    %lu/%3lu: %lu", (unsigned long)(p->tss[j].key >> 8), (unsigned long)(p->tss[j].key & 0xFF),
				(unsigned long)p->tss[j].n);
			pr_vals(f, &p->tss[j]);
		}
	}
	fprintf(f, "callers (return address: calls, methods):\n");
	for (i = 0; i < g_nprcallers; i++) {
		fprintf(f, "  %08lX: %lu", (unsigned long)g_prcallers[i].key, (unsigned long)g_prcallers[i].n);
		pr_vals(f, &g_prcallers[i]);
	}
	fprintf(f, "textures seen: %d\n", g_nprtex);
	{
		struct { DWORD bits, rm, gm, bm, am, caps, fourcc; int n; DWORD maxw, maxh; } fm[64];
		int nf = 0;
		for (i = 0; i < g_nprtex; i++) {
			struct pr_tex *t = &g_prtex[i];
			for (j = 0; j < nf; j++)
				if (fm[j].bits == t->bits && fm[j].rm == t->rm && fm[j].am == t->am && fm[j].fourcc == t->fourcc && fm[j].caps == t->caps) break;
			if (j == nf) {
				if (nf == 64) continue;
				memset(&fm[j], 0, sizeof fm[j]);
				fm[j].bits = t->bits; fm[j].rm = t->rm; fm[j].gm = t->gm; fm[j].bm = t->bm; fm[j].am = t->am;
				fm[j].caps = t->caps; fm[j].fourcc = t->fourcc;
				nf++;
			}
			fm[j].n++;
			if (t->w > fm[j].maxw) fm[j].maxw = t->w;
			if (t->h > fm[j].maxh) fm[j].maxh = t->h;
		}
		for (j = 0; j < nf; j++)
			fprintf(f, "  %d textures: %lu bits R%lX G%lX B%lX A%lX fourcc %lX caps %lX, up to %lux%lu\n", fm[j].n,
				(unsigned long)fm[j].bits, (unsigned long)fm[j].rm, (unsigned long)fm[j].gm, (unsigned long)fm[j].bm,
				(unsigned long)fm[j].am, (unsigned long)fm[j].fourcc, (unsigned long)fm[j].caps,
				(unsigned long)fm[j].maxw, (unsigned long)fm[j].maxh);
	}
	LeaveCriticalSection(&g_prlock);
	fclose(f);
}

static void *g_prfn[64];			/* our function for each patched slot */
static DWORD g_prretakes;

/* d3dim700 keeps a vtable per device and rewrites its draw slots when it
 * picks another fast path for the state set: a slot that no longer holds our
 * function is taken back, and what it held becomes the original. */
static void pr_retake(void *dev)
{
	static const int slots[] = { 25, 26, 29, 30, 31, 32, 20, 35, 37 };
	static void **wvt[64];			/* vtables found writable as they are (d3dim700's: inside the device, which it
						 * rewrites itself) - taken back without VirtualProtect, two system calls a
						 * retake that were 2.5% of the game thread (9 Dec 2026 profile) */
	static int nwvt;
	void **vt = *(void ***)dev;
	DWORD old;
	int i, k, w;
	for (i = 0; i < g_nprvt && g_prvt[i] != vt; i++) ;
	if (i == g_nprvt) return;
	for (w = 0; w < nwvt && wvt[w] != vt; w++) ;
	for (k = 0; k < (int)(sizeof slots / sizeof slots[0]); k++) {
		int sl = slots[k];
		if (g_prfn[sl] && vt[sl] != g_prfn[sl]) {
			g_pro[i][sl] = vt[sl];
			if (w == nwvt) {		/* (once a vtable: is its memory writable already?) */
				MEMORY_BASIC_INFORMATION mi;
				if (VirtualQuery(vt, &mi, sizeof mi) == sizeof mi && mi.State == MEM_COMMIT && !(mi.Protect & PAGE_GUARD)
				    && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))
				    && (char *)&vt[40] <= (char *)mi.BaseAddress + mi.RegionSize && nwvt < 64)
					wvt[nwvt++] = vt;
				else w = -1;		/* (not writable: VirtualProtect each time) */
			}
			if (w >= 0 && w < nwvt) vt[sl] = g_prfn[sl];
			else {
				VirtualProtect(&vt[sl], sizeof(void *), PAGE_EXECUTE_READWRITE, &old);
				vt[sl] = g_prfn[sl];
				VirtualProtect(&vt[sl], sizeof(void *), old, &old);
			}
			if (g_prretakes++ < 20) say("probe: vtable %p slot %d was rewritten (to %p); taken back", (void *)vt, sl, g_pro[i][sl]);
		}
	}
}

/* After the real method: it may have rewritten the slots just now. */
static void pr_after(void *dev)
{
	EnterCriticalSection(&g_prlock);
	pr_retake(dev);
	LeaveCriticalSection(&g_prlock);
}

static void pr_patch(int i, int slot, void *fn)
{
	void **vt = g_prvt[i];
	DWORD old;
	g_prfn[slot] = fn;
	if (vt[slot] == fn) return;
	g_pro[i][slot] = vt[slot];
	VirtualProtect(&vt[slot], sizeof(void *), PAGE_EXECUTE_READWRITE, &old);
	vt[slot] = fn;
	VirtualProtect(&vt[slot], sizeof(void *), old, &old);
}

/* IUnknown::Release (slot 2): a device gone frees its vtable's entry. */
typedef ULONG (WINAPI *PrRelease_t)(void *);
static ULONG WINAPI pr_Release(void *dev)
{
	void **vt = *(void ***)dev;
	PrRelease_t o;
	ULONG n;
	int i;
	EnterCriticalSection(&g_prlock);
	for (i = 0; i < g_nprvt && g_prvt[i] != vt; i++) ;
	o = (PrRelease_t)(i < g_nprvt ? g_pro[i][2] : NULL);
	LeaveCriticalSection(&g_prlock);
	if (!o) return 0;
	n = o(dev);
	if (n == 0) {
		EnterCriticalSection(&g_prlock);
		if (i < g_nprvt && g_prvt[i] == vt) g_prvt[i] = NULL;
		for (i = 0; i < PR_DEVS; i++)
			if (g_pr[i].dev == dev) g_pr[i].dev = NULL;
		LeaveCriticalSection(&g_prlock);
		r11_device_gone(dev);
	}
	return n;
}

/* A device's vtable, patched: d3dim700 gives each device its own, inside the
 * device, so a new device may reuse a dead one's address - patched again. */
static void pr_hook_device(void *dev)
{
	void **vt = *(void ***)dev;
	int i, k;
	for (i = 0; i < g_nprvt && g_prvt[i] != vt; i++) ;
	if (i == g_nprvt) {
		for (i = 0; i < g_nprvt && g_prvt[i]; i++) ;	/* a free entry */
		if (i == g_nprvt) {
			if (g_nprvt == PR_VTBLS) { say("probe: too many Direct3D devices"); return; }
			g_nprvt++;
		}
		g_prvt[i] = vt;
		for (k = 0; k < 64; k++) g_pro[i][k] = vt[k];
	}
	pr_patch(i, 2, pr_Release);
	pr_patch(i, 5, pr_BeginScene); pr_patch(i, 6, pr_EndScene); pr_patch(i, 8, pr_SetRenderTarget);
	pr_patch(i, 10, pr_Clear); pr_patch(i, 11, pr_SetTransform); pr_patch(i, 13, pr_SetViewport);
	pr_patch(i, 16, pr_SetMaterial); pr_patch(i, 18, pr_SetLight); pr_patch(i, 20, pr_SetRenderState);
	pr_patch(i, 25, pr_DrawPrimitive); pr_patch(i, 26, pr_DrawIndexedPrimitive);
	pr_patch(i, 29, pr_DrawPrimitiveStrided); pr_patch(i, 30, pr_DrawIndexedPrimitiveStrided);
	pr_patch(i, 31, pr_DrawPrimitiveVB); pr_patch(i, 32, pr_DrawIndexedPrimitiveVB);
	pr_patch(i, 35, pr_SetTexture); pr_patch(i, 37, pr_SetTextureStageState);
	pr_patch(i, 39, pr_ApplyStateBlock); pr_patch(i, 43, pr_Load); pr_patch(i, 44, pr_LightEnable);
	if (g_probe_on) say("probe: IDirect3DDevice7 vtable %p hooked (device %p)", (void *)vt, dev);
}

/* IDirect3D7::CreateDevice (slot 4): a new device's vtable is hooked before
 * the game sees the device, in case it keeps the methods' addresses. */
typedef HRESULT (WINAPI *PrCreateDevice_t)(void *, REFCLSID, LPDIRECTDRAWSURFACE7, void **);
static struct vtpatch g_d3dvt[16];
static int g_nd3dvt;

static HRESULT WINAPI pr_CreateDevice(void *d3d, REFCLSID type, LPDIRECTDRAWSURFACE7 rt, void **out)
{
	HRESULT hr = ((PrCreateDevice_t)orig_in(g_d3dvt, g_nd3dvt, d3d, 4))(d3d, type, rt, out);
	if (SUCCEEDED(hr) && out && *out) {
		EnterCriticalSection(&g_prlock);
		pr_hook_device(*out);
		LeaveCriticalSection(&g_prlock);
		r11_device_created(*out, rt);
		say("probe: CreateDevice %08lX-... -> device %p", (unsigned long)type->Data1, *out);
	}
	return hr;
}

static void d3d_seen(void *d3d)
{
	static const int slots[] = { 4 };
	static void *const fns[] = { pr_CreateDevice };
	g_probe_on = cfg_int("probe", "d3d7", 0);
	if (!g_probe_on && !cfg_int("d3d11", "enable", 0)) return;
	if (!g_prinit) { InitializeCriticalSection(&g_prlock); g_prinit = 1; }
	hook_vtable(g_d3dvt, &g_nd3dvt, d3d, 1, slots, fns, "IDirect3D7");
}

/* Called every frame from present(): hooks the device's vtable once it
 * exists, and writes the report every 10 s. */
static void probe_frame(void)
{
	static int on = -1;
	static DWORD last;
	void *dev;

	if (on < 0) on = cfg_int("probe", "d3d7", 0);
	if (!on) return;
	dev = *(void **)GOS_DEVICE;
	if (!g_prinit) { InitializeCriticalSection(&g_prlock); g_prinit = 1; }
	if (!last) last = GetTickCount();
	if (dev) { EnterCriticalSection(&g_prlock); pr_hook_device(dev); LeaveCriticalSection(&g_prlock); }
	if (g_prinit && dev) {
		struct pr_dev *p;
		EnterCriticalSection(&g_prlock);
		if ((p = pr_dev(dev))) p->main = 1;
		LeaveCriticalSection(&g_prlock);
	}
	if (g_prinit && GetTickCount() - last > 10000) {
		last = GetTickCount();
		pr_report();
	}
}

/* The radar by Direct3D 11 ([d3d11] radar = 1; included by r11.c).
 *
 * The radar's device draws only 2D: pretransformed triangles and line strips (z 0.9, rhw 1), textured
 * or not, blended or not. Each frame (found 6 December 2026 with [probe] d3d7 and [probe] radar) it
 * copies (BltFast) a 480x640 picture of its panels and labels, drawn with GDI, into a 512x1024
 * render-target texture, draws the moving parts over it upright, then draws that texture, turned,
 * into its 640x480 back buffer (r11r_blit does the copy on ours). So the radar is drawn again here, on the main
 * view's Direct3D 11 device and with its shaders and texture cache (HD pictures included), at
 * radar_scale times the size, multisampled; a render-target texture of the game's becomes one of
 * ours and is sampled in its place; lines become quads a game pixel wide (Direct3D 11's lines are one
 * pixel thin at any size). Direct3D 7 keeps drawing too: a snapshot, or a frame we could not draw,
 * is the shim's as before. Presented into the radar's window, its shape kept and turned as
 * [radar] rotate says. */

#define RR_TARGETS 4

struct rr_target {
	LPDIRECTDRAWSURFACE7 s;		/* the game's surface (its back buffer, or a texture it renders into) */
	DWORD w, h;			/* its size (game pixels) */
	ID3D11Texture2D *ms, *res;	/* ours: multisampled (or not), and resolved */
	ID3D11RenderTargetView *rtv;
	ID3D11ShaderResourceView *srv;	/* the resolved one's */
	int dirty;			/* drawn into since resolved */
};

static struct {
	int want, failed;
	void *dev7;
	struct dev *d;
	DWORD rs[256], tss[8][32];
	LPDIRECTDRAWSURFACE7 tex[8];
	D3DVIEWPORT7 vp;
	struct rr_target t[RR_TARGETS];
	int nt, cur;			/* the targets; the one drawn into (-1: none yet) */
	int scale, msaa, flip;
	ID3D11Buffer *vb, *ib, *cbb;
	UINT vbpos, ibpos;
	IDXGISwapChain1 *sc;
	UINT scw, sch;
	ID3D11PixelShader *ps_blit, *ps_quad;
	ID3D11VertexShader *vs_blit, *vs_quad;
	ID3D11Buffer *cbq;		/* r11r_blit's rectangles */
	ID3D11Buffer *cbg;		/* rr_ring's circle */
	ID3D11PixelShader *ps_ring;
	ID3D11ShaderResourceView *bg_srv;	/* the panels' picture last copied into a render texture, and where */
	int bg_target, bg_w, bg_h, ring_done;
	float ring[4];			/* [d3d11] radar_ring: the outer ring's centre and radii (game pixels) */
	int drawn;			/* drawn into the back buffer since the last present */
	unsigned draws, frames;
} RR;

static const char RR_HLSL[] =
"cbuffer RB : register(b0) { float4 rb; };\n"	/* turned (1: 90 degrees) */
"Texture2D RT0 : register(t0); SamplerState RS0 : register(s0);\n"
"struct BO { float4 p : SV_Position; float2 t : TEXCOORD0; };\n"
"BO vs_rb(uint id : SV_VertexID) { BO o; float2 t = float2((id << 1) & 2, id & 2);\n"
"  o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.t = t; return o; }\n"
"float4 ps_rb(BO i) : SV_Target { float2 t = i.t; if (rb.x > 0.5) t = float2(t.y, 1 - t.x);\n"
"  return float4(RT0.Sample(RS0, t).rgb, 1); }\n"
"cbuffer RQ : register(b1) { float4 qd; float4 qs; };\n"	/* a copy's rectangles: where (clip space), from (uv) */
"BO vs_rq(uint id : SV_VertexID) { BO o; float2 t = float2(id & 1, id >> 1);\n"
"  o.p = float4(lerp(qd.x, qd.z, t.x), lerp(qd.y, qd.w, t.y), 0, 1); o.t = lerp(qs.xy, qs.zw, t); return o; }\n"
"float4 ps_rq(BO i) : SV_Target { return float4(RT0.Sample(RS0, i.t).rgb, 1); }\n"
"cbuffer RG : register(b2) { float4 rg; };\n"	/* the ring: centre, inner and outer radius (target pixels) */
"float4 ps_ring(BO i) : SV_Target { float r = length(i.p.xy - rg.xy); if (r < rg.z || r > rg.w) discard;\n"
"  return float4(RT0.Sample(RS0, i.t).rgb, 1); }\n";

static int r11r_is(void *dev7) { return dev7 && dev7 == RR.dev7; }

/* The radar device's state, kept apart from the main view's: 0 render state (a, b), 1 texture stage
 * state (a stage, b type, p the value), 2 texture (a stage, p), 3 viewport (p). 1: the radar's. */
static int r11r_state(void *dev7, int what, DWORD a, DWORD b, const void *p)
{
	if (!r11r_is(dev7)) return 0;
	switch (what) {
	case 0: if (a < 256) RR.rs[a] = b; break;
	case 1:
		if (a < 8 && b < 32 && p) {
			RR.tss[a][b] = *(const DWORD *)p;
			if (b == D3DTSS_ADDRESS) RR.tss[a][D3DTSS_ADDRESSU] = RR.tss[a][D3DTSS_ADDRESSV] = *(const DWORD *)p;
		}
		break;
	case 2: if (a < 8) RR.tex[a] = (LPDIRECTDRAWSURFACE7)p; break;
	case 3: if (p) RR.vp = *(const D3DVIEWPORT7 *)p; break;
	}
	return 1;
}

/* The radar's device made: ours to mirror, if its render target is the radar's back buffer. */
static void r11r_device_created(void *dev7, LPDIRECTDRAWSURFACE7 rt)
{
	int i;
	struct dev *d = NULL;
	static int read;
	if (!read) {
		read = 1;
		RR.want = cfg_int("d3d11", "radar", 0);
		RR.scale = cfg_int("d3d11", "radar_scale", 2);
		RR.msaa = cfg_int("d3d11", "radar_msaa", 4);
		RR.flip = cfg_int("d3d11", "radar_flip", 0);
		{	/* the outer ring (measured off its picture, 6 December: centre 239.4,185.5, green 148..166.5) */
			char v[64];
			cfg_str("d3d11", "radar_ring", "239.4 185.5 147 168", v, sizeof v);
			if (sscanf(v, "%f %f %f %f", &RR.ring[0], &RR.ring[1], &RR.ring[2], &RR.ring[3]) != 4) RR.ring[3] = 0;
		}
		if (RR.scale < 1) RR.scale = 1;
		if (RR.scale > 4) RR.scale = 4;
	}
	if (!RR.want || RR.failed) return;
	for (i = 0; i < MAX_DEVS; i++)
		if (g_dev[i].dd && g_dev[i].kind == K_RADAR && g_dev[i].emulated && (g_dev[i].back == rt || g_dev[i].prim == rt)) d = &g_dev[i];
	if (!d) return;
	RR.dev7 = dev7;
	RR.d = d;
	memset(RR.rs, 0, sizeof RR.rs);
	memset(RR.tss, 0, sizeof RR.tss);
	memset(RR.tex, 0, sizeof RR.tex);
	memset(&RR.vp, 0, sizeof RR.vp);
	RR.rs[D3DRENDERSTATE_ZENABLE] = 1;
	RR.rs[D3DRENDERSTATE_ZWRITEENABLE] = 1;
	RR.rs[D3DRENDERSTATE_ZFUNC] = D3DCMP_LESSEQUAL;
	RR.rs[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_ONE;
	RR.rs[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_ZERO;
	RR.rs[D3DRENDERSTATE_CULLMODE] = D3DCULL_CCW;
	RR.rs[D3DRENDERSTATE_SHADEMODE] = D3DSHADE_GOURAUD;
	RR.rs[D3DRENDERSTATE_ALPHAFUNC] = D3DCMP_ALWAYS;
	RR.rs[D3DRENDERSTATE_FILLMODE] = D3DFILL_SOLID;
	RR.rs[D3DRENDERSTATE_TEXTUREFACTOR] = 0xFFFFFFFF;
	for (i = 0; i < 8; i++) {
		RR.tss[i][D3DTSS_COLOROP] = i ? D3DTOP_DISABLE : D3DTOP_MODULATE;
		RR.tss[i][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
		RR.tss[i][D3DTSS_COLORARG2] = D3DTA_CURRENT;
		RR.tss[i][D3DTSS_ALPHAOP] = i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
		RR.tss[i][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
		RR.tss[i][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
		RR.tss[i][D3DTSS_ADDRESSU] = RR.tss[i][D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
		RR.tss[i][D3DTSS_MAGFILTER] = D3DTFG_POINT;
		RR.tss[i][D3DTSS_MINFILTER] = D3DTFN_POINT;
		RR.tss[i][D3DTSS_MIPFILTER] = D3DTFP_NONE;
	}
	RR.cur = -1;
	RR.drawn = 0;
	RR.frames = RR.draws = 0;
	/* the targets start at the back buffer */
	RR.nt = 1;
	memset(&RR.t[0], 0, sizeof RR.t[0]);
	RR.t[0].s = d->back ? d->back : rt;
	RR.t[0].w = d->w; RR.t[0].h = d->h;
	RR.cur = 0;
	say("d3d11: the radar too (device %p, %lux%lu, drawn %dx, %dx multisampled)", dev7, (unsigned long)d->w, (unsigned long)d->h, RR.scale, RR.msaa);
}

static void rr_target_free(struct rr_target *t)
{
	if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
	if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
	if (t->res && t->res != t->ms) ID3D11Texture2D_Release(t->res);
	if (t->ms) ID3D11Texture2D_Release(t->ms);
	t->srv = NULL; t->rtv = NULL; t->res = t->ms = NULL;
}

static void r11r_device_gone(void *dev7)
{
	int i;
	if (!r11r_is(dev7)) return;
	say("d3d11: the radar's device %p released (%u frames, %u draws by us)", dev7, RR.frames, RR.draws);
	if (R.ctx) {
		ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
		ID3D11DeviceContext_Flush(R.ctx);
	}
	for (i = 0; i < RR.nt; i++) rr_target_free(&RR.t[i]);
	RR.nt = 0;
	if (RR.sc) { IDXGISwapChain1_Release(RR.sc); RR.sc = NULL; }
	RR.dev7 = NULL;
	RR.d = NULL;
}

/* Our resources, once the main view's device is there. */
static int r11r_ready(void)
{
	D3D11_BUFFER_DESC bd;
	ID3DBlob *b;
	if (RR.failed || R.failed) return 0;
	if (RR.vb) return 1;
	if (!r11_core("radar") || !R.dev || !R.ctx) return 0;	/* (before the main view's: the pre-match 'Mech) */
	memset(&bd, 0, sizeof bd);
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.ByteWidth = R11_VB_BYTES;		/* (r11_put_vertices wraps at the main ring's size) */
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &RR.vb))) goto fail;
	bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	bd.ByteWidth = R11_IB_BYTES;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &RR.ib))) goto fail;
	RR.vbpos = R11_VB_BYTES; RR.ibpos = R11_IB_BYTES;	/* the first map of each a discard (as the main view's) */
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.ByteWidth = 16;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &RR.cbb))) goto fail;
	bd.ByteWidth = 32;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &RR.cbq))) goto fail;
	if (!(b = r11_compile_src(RR_HLSL, sizeof RR_HLSL - 1, "vs_rq", "vs_5_0"))) goto fail;
	if (FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &RR.vs_quad))) { ID3D10Blob_Release(b); goto fail; }
	ID3D10Blob_Release(b);
	bd.ByteWidth = 16;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &RR.cbg))) goto fail;
	if (!(b = r11_compile_src(RR_HLSL, sizeof RR_HLSL - 1, "ps_ring", "ps_5_0"))) goto fail;
	if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &RR.ps_ring))) { ID3D10Blob_Release(b); goto fail; }
	ID3D10Blob_Release(b);
	if (!(b = r11_compile_src(RR_HLSL, sizeof RR_HLSL - 1, "ps_rq", "ps_5_0"))) goto fail;
	if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &RR.ps_quad))) { ID3D10Blob_Release(b); goto fail; }
	ID3D10Blob_Release(b);
	if (!(b = r11_compile_src(RR_HLSL, sizeof RR_HLSL - 1, "vs_rb", "vs_5_0"))) goto fail;
	if (FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &RR.vs_blit))) { ID3D10Blob_Release(b); goto fail; }
	ID3D10Blob_Release(b);
	if (!(b = r11_compile_src(RR_HLSL, sizeof RR_HLSL - 1, "ps_rb", "ps_5_0"))) goto fail;
	if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &RR.ps_blit))) { ID3D10Blob_Release(b); goto fail; }
	ID3D10Blob_Release(b);
	return 1;
fail:
	say("d3d11: no radar by Direct3D 11 (its buffers or shaders)");
	RR.failed = 1;
	return 0;
}

/* A target's textures, made when first drawn into. */
static int rr_target_make(struct rr_target *t)
{
	D3D11_TEXTURE2D_DESC td;
	int ms = RR.msaa > 1 ? RR.msaa : 1;
	UINT q = 0;
	if (t->rtv) return 1;
	if (ms > 1 && (FAILED(ID3D11Device_CheckMultisampleQualityLevels(R.dev, DXGI_FORMAT_B8G8R8A8_UNORM, ms, &q)) || !q)) ms = 1;
	memset(&td, 0, sizeof td);
	td.Width = t->w * RR.scale; td.Height = t->h * RR.scale;
	td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = ms;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | (ms == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &t->ms))) goto fail;
	if (ms > 1) {
		td.SampleDesc.Count = 1;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &t->res))) goto fail;
	} else t->res = t->ms;
	if (FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)t->ms, NULL, &t->rtv))) goto fail;
	if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->res, NULL, &t->srv))) goto fail;
	{
		float k[4] = { 0, 0, 0, 1 };
		ID3D11DeviceContext_ClearRenderTargetView(R.ctx, t->rtv, k);
	}
	return 1;
fail:
	say("d3d11: no radar target %lux%lu", (unsigned long)t->w, (unsigned long)t->h);
	rr_target_free(t);
	return 0;
}

static void rr_resolve(struct rr_target *t)
{
	if (!t->dirty || !t->rtv) return;
	if (t->res != t->ms)
		ID3D11DeviceContext_ResolveSubresource(R.ctx, (ID3D11Resource *)t->res, 0, (ID3D11Resource *)t->ms, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	t->dirty = 0;
}

static int rr_target_of(LPDIRECTDRAWSURFACE7 s)
{
	int i;
	for (i = 0; i < RR.nt; i++) if (RR.t[i].s == s) return i;
	return -1;
}

static void r11r_set_rt(void *dev7, LPDIRECTDRAWSURFACE7 s)
{
	int k;
	if (!r11r_is(dev7) || !s) return;
	if ((k = rr_target_of(s)) < 0) {
		DDSURFACEDESC2 sd;
		if (RR.nt >= RR_TARGETS) return;
		memset(&sd, 0, sizeof sd);
		sd.dwSize = sizeof sd;
		if (FAILED(IDirectDrawSurface7_GetSurfaceDesc(s, &sd)) || !sd.dwWidth || !sd.dwHeight || sd.dwWidth > 2048 || sd.dwHeight > 2048) return;
		k = RR.nt++;
		memset(&RR.t[k], 0, sizeof RR.t[k]);
		RR.t[k].s = s; RR.t[k].w = sd.dwWidth; RR.t[k].h = sd.dwHeight;
		say("d3d11: the radar renders into a %lux%lu texture %p", sd.dwWidth, sd.dwHeight, (void *)s);
	}
	if (RR.cur >= 0 && RR.cur != k) rr_resolve(&RR.t[RR.cur]);
	RR.cur = k;
}

/* The main view's state and ours swapped, both ways: the main view's draw path then draws the radar's. */
static struct {
	DWORD rs[256], tss[8][32];
	LPDIRECTDRAWSURFACE7 tex[8];
	D3DVIEWPORT7 vp;
} RS;
static void rr_swap(int in)
{
	struct rr_target *t = &RR.t[RR.cur];
	static UINT w, h, rw, rh, vbpos, ibpos;
	static int scale, wnow;
	static ID3D11RenderTargetView *rtv, *rtv2;
	static ID3D11DepthStencilView *dsv;
	static ID3D11Buffer *vb, *ib;
	if (in) {
		memcpy(RS.rs, R.rs, sizeof RS.rs); memcpy(R.rs, RR.rs, sizeof R.rs);
		memcpy(RS.tss, R.tss, sizeof RS.tss); memcpy(R.tss, RR.tss, sizeof R.tss);
		memcpy(RS.tex, R.tex, sizeof RS.tex); memcpy(R.tex, RR.tex, sizeof R.tex);
		RS.vp = R.vp; R.vp = RR.vp;
		w = R.w; h = R.h; rw = R.rw; rh = R.rh; scale = R.scale; wnow = R.wnow;
		rtv = R.rtv; rtv2 = R.rtv2; dsv = R.dsv; vb = R.vb; ib = R.ib; vbpos = R.vbpos; ibpos = R.ibpos;
		R.w = t->w; R.h = t->h; R.scale = RR.scale; R.rw = t->w * RR.scale; R.rh = t->h * RR.scale; R.wnow = 0;
		R.rtv = t->rtv; R.rtv2 = NULL; R.dsv = NULL; R.vb = RR.vb; R.ib = RR.ib; R.vbpos = RR.vbpos; R.ibpos = RR.ibpos;
	} else {
		RR.vbpos = R.vbpos; RR.ibpos = R.ibpos;
		memcpy(R.rs, RS.rs, sizeof R.rs);
		memcpy(R.tss, RS.tss, sizeof R.tss);
		memcpy(R.tex, RS.tex, sizeof R.tex);
		R.vp = RS.vp;
		R.w = w; R.h = h; R.rw = rw; R.rh = rh; R.scale = scale; R.wnow = wnow;
		R.rtv = rtv; R.rtv2 = rtv2; R.dsv = dsv; R.vb = vb; R.ib = ib; R.vbpos = vbpos; R.ibpos = ibpos;
	}
}

/* A line strip or list: quads a game pixel wide (and as long again at each end as half a pixel). */
static DWORD rr_lines(D3DPRIMITIVETYPE t, const float *v, DWORD nv, const WORD *ix, DWORD ni, float *out, WORD *oix, DWORD max)
{
	DWORD n = ix ? ni : nv, k, step = t == D3DPT_LINESTRIP ? 1 : 2, nq = 0;
	for (k = 0; k + 1 < n && (nq + 1) * 4 <= max; k += step) {
		const float *a = v + 8 * (ix ? ix[k] : k), *b = v + 8 * (ix ? ix[k + 1] : k + 1);
		float dx = b[0] - a[0], dy = b[1] - a[1], l = sqrtf(dx * dx + dy * dy), nx, ny;
		int e;
		if (l < 1e-4f) { dx = 1; dy = 0; l = 1; }
		dx = dx / l * 0.5f; dy = dy / l * 0.5f;
		nx = -dy; ny = dx;
		for (e = 0; e < 4; e++) {
			const float *p = e < 2 ? a : b;
			float *o = out + 8 * (nq * 4 + e), sx = e < 2 ? -dx : dx, sy = e < 2 ? -dy : dy, sn = (e & 1) ? -1.0f : 1.0f;
			memcpy(o, p, 32);
			o[0] = p[0] + sx + nx * sn; o[1] = p[1] + sy + ny * sn;
		}
		oix[nq * 6 + 0] = (WORD)(nq * 4 + 0); oix[nq * 6 + 1] = (WORD)(nq * 4 + 1); oix[nq * 6 + 2] = (WORD)(nq * 4 + 2);
		oix[nq * 6 + 3] = (WORD)(nq * 4 + 2); oix[nq * 6 + 4] = (WORD)(nq * 4 + 1); oix[nq * 6 + 5] = (WORD)(nq * 4 + 3);
		nq++;
	}
	return nq;
}

static void rr_ring(int k);

/* The states a radar draw depends on, read from its Direct3D 7 device itself before each draw. What its
 * SetRenderState calls alone said was not all: the readout's text (Arial atlases, ARGB 4444) is drawn
 * blended SRCALPHA/INVSRCALPHA, set by a way those calls never saw (state blocks, it seems) - ours drew
 * each letter's quad solid, a black box (6 December 2026). A few dozen cheap calls a frame. */
static void rr_sync_states(void)
{
	static const D3DRENDERSTATETYPE rs[] = { D3DRENDERSTATE_ALPHABLENDENABLE, D3DRENDERSTATE_SRCBLEND, D3DRENDERSTATE_DESTBLEND,
		D3DRENDERSTATE_ALPHATESTENABLE, D3DRENDERSTATE_ALPHAREF, D3DRENDERSTATE_ALPHAFUNC, D3DRENDERSTATE_COLORKEYENABLE,
		D3DRENDERSTATE_TEXTUREFACTOR, D3DRENDERSTATE_SPECULARENABLE, D3DRENDERSTATE_SHADEMODE, D3DRENDERSTATE_CULLMODE };
	static const D3DTEXTURESTAGESTATETYPE ts[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2,
		D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV, D3DTSS_MAGFILTER, D3DTSS_MINFILTER };
	LPDIRECT3DDEVICE7 dv = (LPDIRECT3DDEVICE7)RR.dev7;
	static int told;
	DWORD v;
	unsigned i, st;
	int changed = 0;
	if (!dv) return;
	for (i = 0; i < sizeof rs / sizeof rs[0]; i++)
		if (SUCCEEDED(IDirect3DDevice7_GetRenderState(dv, rs[i], &v)) && rs[i] < 256) {
			if (RR.rs[rs[i]] != v) changed++;
			RR.rs[rs[i]] = v;
		}
	for (st = 0; st < 2; st++)
		for (i = 0; i < sizeof ts / sizeof ts[0]; i++)
			if (SUCCEEDED(IDirect3DDevice7_GetTextureStageState(dv, st, ts[i], &v)) && ts[i] < 32) {
				if (RR.tss[st][ts[i]] != v) changed++;
				RR.tss[st][ts[i]] = v;
			}
	if (changed && told++ < 3) say("d3d11: the radar's states read from its device: %d differed from what we had seen set", changed);
}

static void r11r_draw(D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	static float lv[8 * 4 * 2048];
	static WORD li[6 * 2048];
	struct rr_target *tg;
	D3D11_PRIMITIVE_TOPOLOGY topo;
	int base, first, mlrd, ours[2];
	DWORD nq = 0, k;
	WORD *f;
	if (!v || !nv || fvf != (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1) || !r11r_ready() || RR.cur < 0) return;
	tg = &RR.t[RR.cur];
	if (!rr_target_make(tg)) return;
	{
		static DWORD th;
		if (!th) { th = GetCurrentThreadId(); say("d3d11: the radar draws on thread %lu (the main view's: %lu)", th, R.thread); }
		if (GetCurrentThreadId() != R.thread && R.thread) { static int told; if (told++ < 3) say("d3d11: a radar draw on another thread - not drawn"); return; }
	}
	switch (t) {
	case D3DPT_LINELIST: case D3DPT_LINESTRIP:
		if (!(nq = rr_lines(t, v, nv, ix, ni, lv, li, 4 * 2048))) return;
		topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	case D3DPT_TRIANGLELIST: case D3DPT_TRIANGLEFAN: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	case D3DPT_TRIANGLESTRIP: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
	default: return;
	}
	rr_sync_states();
	mlrd = g_mlr_drawing;
	g_mlr_drawing = 0;
	rr_swap(1);
	{	/* the ring back over its render texture, before that is drawn into the radar */
		int i2;
		for (i2 = 0; i2 < 2; i2++) {
			int k3 = RR.tex[i2] ? rr_target_of(RR.tex[i2]) : -1;
			if (k3 > 0 && k3 != RR.cur) rr_ring(k3);
		}
	}
	{	/* a texture the radar renders into: ours in its place - and the game's never read back (a lock of
		 * its render target each radar frame stalled the main view: 52 fps against 60) */
		int i;
		for (i = 0; i < 2; i++) {
			ours[i] = R.tex[i] ? rr_target_of(R.tex[i]) : -1;
			if (ours[i] >= 0 && (ours[i] == RR.cur || !RR.t[ours[i]].srv)) ours[i] = -1;
			if (ours[i] >= 0) R.tex[i] = NULL;
		}
	}
	if (r11_prepare()) {
		int i, again = 0;
		D3D11_MAPPED_SUBRESOURCE m;
		for (i = 0; i < 2; i++) {
			if (ours[i] < 0) continue;
			rr_resolve(&RR.t[ours[i]]);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, i, 1, &RR.t[ours[i]].srv);
			ID3D11DeviceContext_PSSetSamplers(R.ctx, i, 1, &R.blit_sampler);
			(i ? R.c.st1b : R.c.st0b)[2] = 1;
			again = 1;
		}
		if (again && SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
			memcpy(m.pData, &R.c, sizeof R.c);
			ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cb, 0);
		}
		if (nq) {
			if ((base = r11_put_vertices(lv, nq * 4)) >= 0 && (first = r11_put_indices(li, nq * 6)) >= 0) {
				ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, topo);
				ID3D11DeviceContext_DrawIndexed(R.ctx, nq * 6, first, base);
			}
		} else if ((base = r11_put_vertices(v, nv)) >= 0) {
			ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, topo);
			if (t == D3DPT_TRIANGLEFAN) {
				if ((f = r11_fan(ix, ix ? ni : nv, &k)) && k && (first = r11_put_indices(f, k)) >= 0)
					ID3D11DeviceContext_DrawIndexed(R.ctx, k, first, base);
			} else if (ix) {
				if ((first = r11_put_indices(ix, ni)) >= 0) ID3D11DeviceContext_DrawIndexed(R.ctx, ni, first, base);
			} else ID3D11DeviceContext_Draw(R.ctx, nv, base);
		}
		tg->dirty = 1;
		if (RR.cur == 0) RR.drawn = 1;
		RR.draws++;
	}
	rr_swap(0);
	g_mlr_drawing = mlrd;
}

static void r11r_clear(DWORD n, LPD3DRECT rects, DWORD flags, D3DCOLOR color)
{
	struct rr_target *tg;
	float c[4];
	if (!(flags & D3DCLEAR_TARGET) || !r11r_ready() || RR.cur < 0) return;
	tg = &RR.t[RR.cur];
	if (!rr_target_make(tg)) return;
	c[0] = ((color >> 16) & 255) / 255.0f; c[1] = ((color >> 8) & 255) / 255.0f; c[2] = (color & 255) / 255.0f; c[3] = (color >> 24) / 255.0f;
	if (n && rects && R.ctx1) {
		D3D11_RECT r[16];
		DWORD i, k = n < 16 ? n : 16;
		for (i = 0; i < k; i++) {
			r[i].left = rects[i].x1 * RR.scale; r[i].top = rects[i].y1 * RR.scale;
			r[i].right = rects[i].x2 * RR.scale; r[i].bottom = rects[i].y2 * RR.scale;
		}
		ID3D11DeviceContext1_ClearView(R.ctx1, (ID3D11View *)tg->rtv, c, r, k);
	} else ID3D11DeviceContext_ClearRenderTargetView(R.ctx, tg->rtv, c);
	tg->dirty = 1;
}

/* The radar's Flip: ours into its window (1), or 0 - the shim's as before. */
static int r11r_present(struct dev *d, int snap)
{
	struct rr_target *t;
	RECT rc, box;
	D3D11_VIEWPORT v;
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11Texture2D *bb = NULL;
	ID3D11RenderTargetView *bbv = NULL;
	int rot = radar_rotation() == 90;
	DWORD ow, oh;
	float k[4] = { 0, 0, 0, 1 };
	if (!RR.dev7 || d != RR.d || !RR.vb || !RR.nt || !RR.drawn || !d->hwnd || !R.ctx) return 0;
	t = &RR.t[0];
	if (!t->rtv) return 0;
	RR.drawn = 0;
	rr_resolve(t);
	t->dirty = 1;		/* (resolved again, should a draw sample it before the next frame) */
	if (snap) {
		r11_save(t->res, d, "d3d11");
		if (RR.nt > 1 && RR.t[1].res) { rr_resolve(&RR.t[1]); r11_save(RR.t[1].res, d, "d3d11rt"); }	/* (its render texture too) */
		return 0;
	}
	GetClientRect(d->hwnd, &rc);
	if (rc.right < 8 || rc.bottom < 8) return 0;
	if (!RR.sc || RR.scw != (UINT)rc.right || RR.sch != (UINT)rc.bottom) {
		if (RR.sc) {
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
			if (FAILED(IDXGISwapChain1_ResizeBuffers(RR.sc, 0, rc.right, rc.bottom, DXGI_FORMAT_UNKNOWN, 0))) { IDXGISwapChain1_Release(RR.sc); RR.sc = NULL; }
		}
		if (!RR.sc) {
			IDXGIDevice *xd = NULL; IDXGIAdapter *xa = NULL; IDXGIFactory2 *f2 = NULL;
			DXGI_SWAP_CHAIN_DESC1 sd;
			HRESULT hr = ID3D11Device_QueryInterface(R.dev, &IID_IDXGIDevice, (void **)&xd);
			if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(xd, &xa);
			if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(xa, &IID_IDXGIFactory2, (void **)&f2);
			if (SUCCEEDED(hr)) {
				memset(&sd, 0, sizeof sd);
				sd.Width = rc.right; sd.Height = rc.bottom;
				sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				sd.SampleDesc.Count = 1;
				sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
				/* the older blit model by default ([d3d11] radar_flip = 1: flip): a second flip-model chain
				 * slowed the main view's paced frames (55.8 fps against 59.8) */
				sd.BufferCount = RR.flip ? 2 : 1;
				sd.Scaling = DXGI_SCALING_STRETCH;
				sd.SwapEffect = RR.flip ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD;
				hr = IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown *)R.dev, d->hwnd, &sd, NULL, NULL, &RR.sc);
				if (SUCCEEDED(hr)) IDXGIFactory2_MakeWindowAssociation(f2, d->hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
			}
			if (f2) IDXGIFactory2_Release(f2);
			if (xa) IDXGIAdapter_Release(xa);
			if (xd) IDXGIDevice_Release(xd);
			if (FAILED(hr) || !RR.sc) { say("d3d11: no swap chain for the radar (%08lX)", (unsigned long)hr); RR.failed = 1; RR.sc = NULL; return 0; }
			say("d3d11: the radar's window %ldx%ld by Direct3D 11", rc.right, rc.bottom);
		}
		RR.scw = rc.right; RR.sch = rc.bottom;
	}
	if (FAILED(IDXGISwapChain1_GetBuffer(RR.sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
	if (FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)bb, NULL, &bbv))) { ID3D11Texture2D_Release(bb); return 0; }
	ow = rot ? t->h : t->w; oh = rot ? t->w : t->h;
	view_box(d->hwnd, ow, oh, &box);
	ID3D11DeviceContext_ClearRenderTargetView(R.ctx, bbv, k);
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &bbv, NULL);
	v.TopLeftX = (float)box.left; v.TopLeftY = (float)box.top;
	v.Width = (float)(box.right - box.left); v.Height = (float)(box.bottom - box.top);
	v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, RR.vs_blit, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, RR.ps_blit, NULL, 0);
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)RR.cbb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float r[4] = { rot ? 1.0f : 0.0f, 0, 0, 0 };
		memcpy(m.pData, r, 16);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)RR.cbb, 0);
	}
	ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 0, 1, &RR.cbb);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &t->srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
	ID3D11DeviceContext_Draw(R.ctx, 3, 0);
	{
		ID3D11ShaderResourceView *none = NULL;
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &none);
	}
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	IDXGISwapChain1_Present(RR.sc, 0, 0);
	ID3D11RenderTargetView_Release(bbv);
	ID3D11Texture2D_Release(bb);
	if (++RR.frames == 1) say("d3d11: the radar's first frame by Direct3D 11");
	return 1;
}

/* A DirectDraw copy into one of the radar's surfaces we draw ourselves (its back buffer or its render
 * texture): done on ours too - a picture (a texture of the game's, or another of ours) stretched into
 * the rectangle, or a colour fill. */
static void r11r_blit(void *dst, LPRECT dr, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD f, LPDDBLTFX fx, int fast)
{
	struct rr_target *t;
	RECT d, r;
	D3D11_VIEWPORT v;
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11ShaderResourceView *srv = NULL, *none = NULL;
	DWORD sw = 0, sh = 0;
	int k, j;
	static int nl;
	if (!RR.dev7 || (k = rr_target_of((LPDIRECTDRAWSURFACE7)dst)) < 0) return;
	if (nl++ < 3)
		say("radar: %s into ours %d [%ld,%ld %ldx%ld] from %p [%ld,%ld %ldx%ld] flags %08lX", fast ? "BltFast" : "Blt", k,
		    dr ? dr->left : -1, dr ? dr->top : -1, dr ? dr->right - dr->left : 0, dr ? dr->bottom - dr->top : 0, (void *)src,
		    sr ? sr->left : -1, sr ? sr->top : -1, sr ? sr->right - sr->left : 0, sr ? sr->bottom - sr->top : 0, f);
	if (!r11r_ready()) return;
	t = &RR.t[k];
	if (!rr_target_make(t)) return;
	if (dr) d = *dr; else SetRect(&d, 0, 0, t->w, t->h);
	if (!fast && (f & DDBLT_COLORFILL) && fx) {	/* a fill, in the target's pixels (the mode's 16 bits: 565) */
		DWORD c = fx->dwFillColor;
		float col[4] = { ((c >> 11) & 31) / 31.0f, ((c >> 5) & 63) / 63.0f, (c & 31) / 31.0f, 1 };
		D3D11_RECT q = { d.left * RR.scale, d.top * RR.scale, d.right * RR.scale, d.bottom * RR.scale };
		if (R.ctx1) ID3D11DeviceContext1_ClearView(R.ctx1, (ID3D11View *)t->rtv, col, &q, 1);
		t->dirty = 1;
		if (k == 0) RR.drawn = 1;
		return;
	}
	if (!src) return;
	if ((j = rr_target_of(src)) >= 0 && j != k && RR.t[j].srv) {
		rr_resolve(&RR.t[j]);
		srv = RR.t[j].srv; sw = RR.t[j].w; sh = RR.t[j].h;
	} else {
		struct r11_tex *x = r11_texture(src);
		if (!x || !x->srv) return;
		srv = x->srv; sw = x->w; sh = x->h;
	}
	if (!sw || !sh) return;
	if (sr) r = *sr; else SetRect(&r, 0, 0, sw, sh);
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)(t->w * RR.scale); v.Height = (float)(t->h * RR.scale); v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &t->rtv, NULL);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	ID3D11DeviceContext_VSSetShader(R.ctx, RR.vs_quad, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, RR.ps_quad, NULL, 0);
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)RR.cbq, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float q[8] = { d.left * 2.0f / t->w - 1, 1 - d.top * 2.0f / t->h, d.right * 2.0f / t->w - 1, 1 - d.bottom * 2.0f / t->h,
			       (float)r.left / sw, (float)r.top / sh, (float)r.right / sw, (float)r.bottom / sh };
		memcpy(m.pData, q, sizeof q);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)RR.cbq, 0);
	}
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 1, 1, &RR.cbq);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
	ID3D11DeviceContext_Draw(R.ctx, 4, 0);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &none);
	t->dirty = 1;
	if (k == 0) RR.drawn = 1;
	if (k > 0 && j < 0 && !d.left && !d.top) {	/* the panels' picture, whole, into a render texture: kept for rr_ring */
		RR.bg_srv = srv; RR.bg_target = k; RR.bg_w = sw; RR.bg_h = sh; RR.ring_done = 0;
	}
}

/* The outer ring over what was drawn on it (the red and orange lines of the view's edges): the panels'
 * picture again, only within the ring's annulus, before the render texture is drawn into the radar -
 * the game's own draws them over it. [d3d11] radar_ring = "cx cy r_in r_out" (game pixels; r_out 0: off). */
static void rr_ring(int k)
{
	struct rr_target *t = &RR.t[k];
	D3D11_VIEWPORT v;
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11ShaderResourceView *none = NULL;
	if (RR.ring_done || !RR.bg_srv || RR.bg_target != k || RR.ring[3] <= 0 || !RR.ps_ring || !t->rtv) return;
	if (!R.dev7) return;		/* in a mission only: the pre-match readout has no ring (its 'Mech was cut by one) */
	RR.ring_done = 1;
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)(t->w * RR.scale); v.Height = (float)(t->h * RR.scale); v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &t->rtv, NULL);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	ID3D11DeviceContext_VSSetShader(R.ctx, RR.vs_quad, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, RR.ps_ring, NULL, 0);
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)RR.cbq, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float q[8] = { -1, 1, RR.bg_w * 2.0f / t->w - 1, 1 - RR.bg_h * 2.0f / t->h, 0, 0, 1, 1 };
		memcpy(m.pData, q, sizeof q);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)RR.cbq, 0);
	}
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)RR.cbg, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float g[4] = { RR.ring[0] * RR.scale, RR.ring[1] * RR.scale, RR.ring[2] * RR.scale, RR.ring[3] * RR.scale };
		memcpy(m.pData, g, sizeof g);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)RR.cbg, 0);
	}
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 1, 1, &RR.cbq);
	ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 2, 1, &RR.cbg);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &RR.bg_srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
	ID3D11DeviceContext_Draw(R.ctx, 4, 0);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &none);
	t->dirty = 1;
}

/* The radar's turning 'Mech, sharper ([d3d11] radar_flipbook = N, default 2; 0: off - with the radar on).
 * Included by r11.c, after r11radar.c.
 *
 * Between LOAD and LAUNCH the radar shows the pod's 'Mech turning. It is a flipbook: at load the game draws
 * the 'Mech 25 times with the main view's device, into its 800x600 back buffer (while the main view is still
 * DirectDraw's), each time reading a 360x360 square of it back (Lock, read only), and copies the 25 into a
 * 2048x2048 texture, 5 by 5 (found 6 December 2026). Here each of those frames is drawn again, N times the
 * size, multisampled, with the renderer's textures, and put in its square of an HD sheet (2048 N square):
 * the first 2048x2048 texture the renderer reads after them is that sheet - the game's texture coordinates
 * are fractions, so the larger one lines up as it is. The 'Mech is the one the game drew: its camo, unit and
 * variant, whatever they are. */

#define FB_FRAME 360			/* the square the game reads of each frame (its side) */
#define FB_SHEET 2048			/* the game's sheet */

static struct {
	int want, failed, S;
	void *dev7;			/* the device drawing the frames */
	int capturing, n, ready, assigned;
	DWORD last;			/* the last frame's time: a burst of frames, then a new one */
	UINT w, h;			/* the frame target: the back buffer's size * S */
	ID3D11Texture2D *ms, *res, *ds;
	ID3D11RenderTargetView *rtv;
	ID3D11DepthStencilView *dsv;
	ID3D11ShaderResourceView *res_srv;
	ID3D11Texture2D *sheet;
	ID3D11RenderTargetView *sheet_rtv;
	ID3D11ShaderResourceView *sheet_srv;
	ID3D11Buffer *vb, *ib;
	UINT vbpos, ibpos;
	DWORD rs[256], tss[8][32];
	LPDIRECTDRAWSURFACE7 tex[8];
	D3DVIEWPORT7 vp;
	DWORD bw, bh;			/* the back buffer's size (game pixels) */
} FB;

static void fb_release(void)
{
#define FBR(x, T) if (FB.x) { T##_Release(FB.x); FB.x = NULL; }
	FBR(rtv, ID3D11RenderTargetView) FBR(dsv, ID3D11DepthStencilView) FBR(res_srv, ID3D11ShaderResourceView)
	FBR(ms, ID3D11Texture2D) FBR(res, ID3D11Texture2D) FBR(ds, ID3D11Texture2D)
#undef FBR
}

/* The frame target, the back buffer's size times S (multisampled, with depth). */
static int fb_targets(DWORD bw, DWORD bh)
{
	D3D11_TEXTURE2D_DESC td;
	UINT q = 0, msaa = 4;
	if (FB.ms && FB.bw == bw && FB.bh == bh) return 1;
	fb_release();
	FB.bw = bw; FB.bh = bh; FB.w = bw * FB.S; FB.h = bh * FB.S;
	ID3D11Device_CheckMultisampleQualityLevels(R.dev, DXGI_FORMAT_B8G8R8A8_UNORM, msaa, &q);
	if (!q) msaa = 1;
	memset(&td, 0, sizeof td);
	td.Width = FB.w; td.Height = FB.h; td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = msaa; td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &FB.ms))) return 0;
	if (FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)FB.ms, NULL, &FB.rtv))) return 0;
	td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &FB.res))) return 0;
	if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)FB.res, NULL, &FB.res_srv))) return 0;
	td.Format = DXGI_FORMAT_D32_FLOAT; td.SampleDesc.Count = msaa; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &FB.ds))) return 0;
	if (FAILED(ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)FB.ds, NULL, &FB.dsv))) return 0;
	return 1;
}

/* A new sheet (each burst its own: the radar may still draw the last). */
static int fb_new_sheet(void)
{
	D3D11_TEXTURE2D_DESC td;
	float black[4] = { 0, 0, 0, 1 };
	if (FB.sheet_rtv) ID3D11RenderTargetView_Release(FB.sheet_rtv);
	if (FB.sheet_srv) ID3D11ShaderResourceView_Release(FB.sheet_srv);
	if (FB.sheet) ID3D11Texture2D_Release(FB.sheet);
	FB.sheet = NULL; FB.sheet_rtv = NULL; FB.sheet_srv = NULL;
	memset(&td, 0, sizeof td);
	td.Width = td.Height = FB_SHEET * FB.S; td.MipLevels = 0; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &FB.sheet))) return 0;
	if (FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)FB.sheet, NULL, &FB.sheet_rtv))) return 0;
	if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)FB.sheet, NULL, &FB.sheet_srv))) return 0;
	ID3D11DeviceContext_ClearRenderTargetView(R.ctx, FB.sheet_rtv, black);
	return 1;
}

static void fb_init(void)
{
	static int read;
	if (read) return;
	read = 1;
	FB.S = cfg_int("d3d11", "radar", 0) ? cfg_int("d3d11", "radar_flipbook", 2) : 0;
	if (FB.S > 4) FB.S = 4;
	FB.want = FB.S >= 2;
}

/* The device's render target the main view's back buffer? (its back buffer's size, or 0) */
static int fb_main_target(void *dev7, DWORD *bw, DWORD *bh)
{
	LPDIRECTDRAWSURFACE7 rt = NULL;
	int i, yes = 0;
	if (FAILED(IDirect3DDevice7_GetRenderTarget((LPDIRECT3DDEVICE7)dev7, &rt)) || !rt) return 0;
	for (i = 0; i < MAX_DEVS; i++)
		if (g_dev[i].dd && g_dev[i].kind == K_MAIN && (g_dev[i].back == rt || g_dev[i].prim == rt)) { *bw = g_dev[i].w; *bh = g_dev[i].h; yes = 1; }
	IDirectDrawSurface7_Release(rt);
	return yes;
}

/* Clear on a device: the main view's, in the menus (not mirrored), its target and depth - a frame begins. */
static void fb_clear(void *dev7, DWORD flags, D3DCOLOR color)
{
	DWORD bw, bh;
	float c[4];
	fb_init();
	if (!FB.want || FB.failed || !(flags & D3DCLEAR_ZBUFFER) || !(flags & D3DCLEAR_TARGET) || r11_mine(dev7) || r11r_is(dev7)) return;
	if (!RR.dev7 || !fb_main_target(dev7, &bw, &bh)) return;
	if (!r11_core("radar flipbook") || !R.dev) { FB.failed = 1; return; }
	if (!fb_targets(bw, bh)) { say("d3d11: the flipbook's targets not made"); FB.failed = 1; fb_release(); return; }
	if (!FB.vb) {
		D3D11_BUFFER_DESC bd;
		memset(&bd, 0, sizeof bd);
		bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.ByteWidth = R11_VB_BYTES;
		if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &FB.vb))) { FB.failed = 1; return; }
		bd.BindFlags = D3D11_BIND_INDEX_BUFFER; bd.ByteWidth = R11_IB_BYTES;
		if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &FB.ib))) { FB.failed = 1; return; }
		FB.vbpos = R11_VB_BYTES; FB.ibpos = R11_IB_BYTES;
	}
	if (GetTickCount() - FB.last > 3000 || FB.n >= 25) {	/* a new burst: a new sheet */
		if (!fb_new_sheet()) { FB.failed = 1; return; }
		FB.n = 0; FB.ready = 0; FB.assigned = 0;
	}
	c[0] = ((color >> 16) & 255) / 255.0f; c[1] = ((color >> 8) & 255) / 255.0f; c[2] = (color & 255) / 255.0f; c[3] = 1;
	ID3D11DeviceContext_ClearRenderTargetView(R.ctx, FB.rtv, c);
	ID3D11DeviceContext_ClearDepthStencilView(R.ctx, FB.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	FB.dev7 = dev7;
	FB.capturing = 1;
	FB.last = GetTickCount();
}

/* The device's states, as it holds them now. */
static void fb_sync(void)
{
	LPDIRECT3DDEVICE7 dv = (LPDIRECT3DDEVICE7)FB.dev7;
	static const D3DRENDERSTATETYPE rs[] = { D3DRENDERSTATE_ZENABLE, D3DRENDERSTATE_ZWRITEENABLE, D3DRENDERSTATE_ZFUNC,
		D3DRENDERSTATE_ALPHABLENDENABLE, D3DRENDERSTATE_SRCBLEND, D3DRENDERSTATE_DESTBLEND, D3DRENDERSTATE_ALPHATESTENABLE,
		D3DRENDERSTATE_ALPHAREF, D3DRENDERSTATE_ALPHAFUNC, D3DRENDERSTATE_COLORKEYENABLE, D3DRENDERSTATE_TEXTUREFACTOR,
		D3DRENDERSTATE_SPECULARENABLE, D3DRENDERSTATE_SHADEMODE, D3DRENDERSTATE_CULLMODE, D3DRENDERSTATE_FOGENABLE,
		D3DRENDERSTATE_FOGCOLOR, D3DRENDERSTATE_FILLMODE };
	static const D3DTEXTURESTAGESTATETYPE ts[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
		D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV, D3DTSS_MAGFILTER, D3DTSS_MINFILTER, D3DTSS_MIPFILTER };
	DWORD v;
	unsigned i, st;
	for (i = 0; i < sizeof rs / sizeof rs[0]; i++)
		if (SUCCEEDED(IDirect3DDevice7_GetRenderState(dv, rs[i], &v)) && rs[i] < 256) FB.rs[rs[i]] = v;
	for (st = 0; st < 2; st++) {
		LPDIRECTDRAWSURFACE7 t = NULL;
		for (i = 0; i < sizeof ts / sizeof ts[0]; i++)
			if (SUCCEEDED(IDirect3DDevice7_GetTextureStageState(dv, st, ts[i], &v)) && ts[i] < 32) FB.tss[st][ts[i]] = v;
		FB.tex[st] = NULL;
		if (SUCCEEDED(IDirect3DDevice7_GetTexture(dv, st, &t)) && t) { FB.tex[st] = t; IDirectDrawSurface7_Release(t); }
	}
	memset(&FB.vp, 0, sizeof FB.vp);
	IDirect3DDevice7_GetViewport(dv, &FB.vp);
}

static struct { DWORD rs[256], tss[8][32]; LPDIRECTDRAWSURFACE7 tex[8]; D3DVIEWPORT7 vp; } FS;
static void fb_swap(int in)
{
	static UINT w, h, rw, rh, vbpos, ibpos;
	static int scale, wnow;
	static ID3D11RenderTargetView *rtv, *rtv2;
	static ID3D11DepthStencilView *dsv;
	static ID3D11Buffer *vb, *ib;
	if (in) {
		memcpy(FS.rs, R.rs, sizeof FS.rs); memcpy(R.rs, FB.rs, sizeof R.rs);
		memcpy(FS.tss, R.tss, sizeof FS.tss); memcpy(R.tss, FB.tss, sizeof R.tss);
		memcpy(FS.tex, R.tex, sizeof FS.tex); memcpy(R.tex, FB.tex, sizeof R.tex);
		FS.vp = R.vp; R.vp = FB.vp;
		w = R.w; h = R.h; rw = R.rw; rh = R.rh; scale = R.scale; wnow = R.wnow;
		rtv = R.rtv; rtv2 = R.rtv2; dsv = R.dsv; vb = R.vb; ib = R.ib; vbpos = R.vbpos; ibpos = R.ibpos;
		R.w = FB.bw; R.h = FB.bh; R.scale = FB.S; R.rw = FB.w; R.rh = FB.h; R.wnow = 0;
		R.rtv = FB.rtv; R.rtv2 = NULL; R.dsv = FB.dsv; R.vb = FB.vb; R.ib = FB.ib; R.vbpos = FB.vbpos; R.ibpos = FB.ibpos;
	} else {
		FB.vbpos = R.vbpos; FB.ibpos = R.ibpos;
		memcpy(R.rs, FS.rs, sizeof R.rs); memcpy(R.tss, FS.tss, sizeof R.tss); memcpy(R.tex, FS.tex, sizeof R.tex);
		R.vp = FS.vp;
		R.w = w; R.h = h; R.rw = rw; R.rh = rh; R.scale = scale; R.wnow = wnow;
		R.rtv = rtv; R.rtv2 = rtv2; R.dsv = dsv; R.vb = vb; R.ib = ib; R.vbpos = vbpos; R.ibpos = ibpos;
	}
}

/* A draw on the frame's device, while a frame is drawn: ours too. 1: it was. */
static int fb_draw(void *dev7, D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	int base, first, mlrd;
	DWORD k;
	WORD *f;
	if (!FB.capturing || dev7 != FB.dev7) return 0;
	if (!v || !nv || fvf != (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1)) return 1;
	if (t != D3DPT_TRIANGLELIST && t != D3DPT_TRIANGLESTRIP && t != D3DPT_TRIANGLEFAN) return 1;
	fb_sync();
	mlrd = g_mlr_drawing;
	g_mlr_drawing = 0;
	fb_swap(1);
	if (r11_prepare()) {
		D3D11_PRIMITIVE_TOPOLOGY topo = t == D3DPT_TRIANGLESTRIP ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		if ((base = r11_put_vertices(v, nv)) >= 0) {
			ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, topo);
			if (t == D3DPT_TRIANGLEFAN) {
				if ((f = r11_fan(ix, ix ? ni : nv, &k)) && k && (first = r11_put_indices(f, k)) >= 0)
					ID3D11DeviceContext_DrawIndexed(R.ctx, k, first, base);
			} else if (ix) {
				if ((first = r11_put_indices(ix, ni)) >= 0) ID3D11DeviceContext_DrawIndexed(R.ctx, ni, first, base);
			} else ID3D11DeviceContext_Draw(R.ctx, nv, base);
		}
	}
	fb_swap(0);
	g_mlr_drawing = mlrd;
	return 1;
}

/* The game read the frame back (an Unlock of the back buffer): ours into its square of the sheet. */
static void fb_unlocked(void *s, LPRECT r)
{
	RECT q;
	D3D11_VIEWPORT v;
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11ShaderResourceView *none = NULL;
	DWORD bw, bh;
	int col, row;
	if (!FB.capturing || !FB.dev7 || !fb_main_target(FB.dev7, &bw, &bh)) return;
	{	/* that back buffer's? */
		LPDIRECTDRAWSURFACE7 rt = NULL;
		int mine = 0;
		if (SUCCEEDED(IDirect3DDevice7_GetRenderTarget((LPDIRECT3DDEVICE7)FB.dev7, &rt)) && rt) { mine = (void *)rt == s; IDirectDrawSurface7_Release(rt); }
		if (!mine) return;
	}
	FB.capturing = 0;
	if (r && r->right - r->left > 16) q = *r;
	else SetRect(&q, (FB.bw - FB_FRAME) / 2, (FB.bh - FB_FRAME) / 2, (FB.bw + FB_FRAME) / 2, (FB.bh + FB_FRAME) / 2);	/* (the square it read: 220,120 at 800x600) */
	if (FB.n >= 25) return;
	col = FB.n % (FB_SHEET / FB_FRAME); row = FB.n / (FB_SHEET / FB_FRAME);
	ID3D11DeviceContext_ResolveSubresource(R.ctx, (ID3D11Resource *)FB.res, 0, (ID3D11Resource *)FB.ms, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	/* into its square, opaque (the game's sheet has no alpha): the radar's copy shader */
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = v.Height = (float)(FB_SHEET * FB.S); v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &FB.sheet_rtv, NULL);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	ID3D11DeviceContext_VSSetShader(R.ctx, RR.vs_quad, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, RR.ps_quad, NULL, 0);
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)RR.cbq, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float d0x = (float)(col * FB_FRAME) / FB_SHEET, d0y = (float)(row * FB_FRAME) / FB_SHEET;
		float d1x = (float)((col + 1) * FB_FRAME) / FB_SHEET, d1y = (float)((row + 1) * FB_FRAME) / FB_SHEET;
		float qv[8] = { d0x * 2 - 1, 1 - d0y * 2, d1x * 2 - 1, 1 - d1y * 2,
				(float)q.left / FB.bw, (float)q.top / FB.bh, (float)q.right / FB.bw, (float)q.bottom / FB.bh };
		memcpy(m.pData, qv, sizeof qv);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)RR.cbq, 0);
	}
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 1, 1, &RR.cbq);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &FB.res_srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
	ID3D11DeviceContext_Draw(R.ctx, 4, 0);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &none);
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	if (++FB.n == 25) {
		ID3D11DeviceContext_GenerateMips(R.ctx, FB.sheet_srv);
		FB.ready = 1;
		say("d3d11: the radar's 'Mech flipbook drawn again at %dx (25 frames of %ldx%ld)", FB.S, q.right - q.left, q.bottom - q.top);
	}
}

/* A texture the renderer has just read: the game's flipbook sheet, its frames ours? 1: given ours. */
static int fb_sheet_for(struct r11_tex *t)
{
	if (!FB.ready || FB.assigned || t->w != FB_SHEET || t->h != FB_SHEET || t->am || !FB.sheet_srv) return 0;
	r11_tex_free(t);
	t->t = FB.sheet; ID3D11Texture2D_AddRef(t->t);
	t->srv = FB.sheet_srv; ID3D11ShaderResourceView_AddRef(t->srv);
	FB.assigned = 1;
	say("d3d11: the radar's flipbook %p is ours, %dx", (void *)t->s, FB.S);
	return 1;
}

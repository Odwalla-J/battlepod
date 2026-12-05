/* ------------------------------------------------ grass ([d3d11] grass)
 * MW4 has none. With MLR's world drawn by us (mlr_replace = 1), the ground
 * is known in world space: at a frame's end its terrain patches are drawn
 * from above into a map around the camera - each texel the ground's colour
 * (its texture) and height. The next frame's grass is made on the GPU from
 * nothing but that map: a blade (one triangle) per cell of a grid fixed in
 * the world, jittered, kept where the ground's texture is green and thinned
 * with distance; lit and fogged as MLR's world, swaying in a little wind. */

#define GRASS_MAP 512			/* the map's texels a side */

static struct {
	int ready, have_map, drawn;
	ID3D11Texture2D *map, *mdepth;
	ID3D11RenderTargetView *map_rtv;
	ID3D11ShaderResourceView *map_srv;
	ID3D11DepthStencilView *mdsv;
	ID3D11VertexShader *vs_map, *vs;
	ID3D11PixelShader *ps_map, *ps, *ps_water;
	ID3D11Buffer *cb;
	ID3D11RasterizerState *rs;
	float mx, mz, half;		/* the map as drawn: its centre (world x, z) and half its size (m) */
	float height, width, radius, green, spacing;
	int cells;			/* the grid's cells a side */
	int blades;			/* last frame's, for the log: drawn (the GPU keeps or drops each) */
	/* grass from models ([d3d11] grass_model, d3d11\clutter): the pack's clumps, one an instance */
	int model, mverts;		/* on; vertices a model (every kind padded to the most) */
	float msize, mdry;		/* their size; the dry kind's density (a share of the green's) */
	ID3D11VertexShader *vs_m;
	ID3D11PixelShader *ps_m;
	ID3D11Buffer *mv, *mcb;
	ID3D11ShaderResourceView *mv_srv, *mt_srv;
	ID3D11Texture2D *mt;
} GR;

#define GRASS_KINDS 2
static const char *const g_grass_kind[GRASS_KINDS] = { "grass_green.mesh", "grass_dry.mesh" };
static const float g_grass_tint[GRASS_KINDS][4] = { { 0.62f, 0.76f, 0.5f, 1 }, { 0.78f, 0.69f, 0.49f, 1 } };	/* the pack's materials' */

/* The models (tools\fbx2mesh.py's .mesh: triangles in metres, y up) as one buffer of triangle-list
 * vertices, 3 float4 each (pos, u; normal, v; texture slice), and their textures as one array. */
static int r11_grass_models(const char *dir)
{
	char path[MAX_PATH], tex[4][64];
	float *buf = NULL;
	uint32_t *pic[4] = { 0 };
	UINT w = 0, h = 0, pw, ph;
	int ntex = 0, k, most = 0, ok = 0;
	struct { float *v; int n; } kind[GRASS_KINDS];
	D3D11_BUFFER_DESC bd;
	D3D11_SUBRESOURCE_DATA sd;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	D3D11_TEXTURE2D_DESC td;
	HRESULT hr;

	memset(kind, 0, sizeof kind);
	for (k = 0; k < GRASS_KINDS; k++) {
		FILE *f;
		char hdr[4];
		uint32_t ver, nv, ni, nm, i;
		int slot[16];
		float *vv;
		uint32_t *ix;
		snprintf(path, sizeof path, "%s%s", dir, g_grass_kind[k]);
		if (!(f = fopen(path, "rb"))) { say("d3d11: grass: no %s", path); goto out; }
		if (fread(hdr, 1, 4, f) != 4 || memcmp(hdr, "M4MS", 4) || fread(&ver, 4, 1, f) != 1 || fread(&nv, 4, 1, f) != 1
		    || fread(&ni, 4, 1, f) != 1 || fread(&nm, 4, 1, f) != 1 || nv > 65536 || ni > 196608 || nm > 16) {
			fclose(f); say("d3d11: grass: %s unreadable", path); goto out;
		}
		vv = malloc((size_t)nv * 36);
		ix = malloc((size_t)ni * 4);
		for (i = 0; i < nm; i++) {
			char nm64[64], tx[64];
			int t;
			if (fread(nm64, 1, 64, f) != 64 || fread(tx, 1, 64, f) != 64) break;
			tx[63] = 0;
			for (t = 0; t < ntex && strcmp(tex[t], tx); t++) ;
			if (t == ntex && ntex < 4) strcpy(tex[ntex++], tx);
			slot[i] = t < 4 ? t : 0;
		}
		if (!vv || !ix || i < nm || fread(vv, 36, nv, f) != nv || fread(ix, 4, ni, f) != ni) {
			free(vv); free(ix); fclose(f); say("d3d11: grass: %s cut short", path); goto out;
		}
		fclose(f);
		kind[k].v = malloc((size_t)ni * 48);
		kind[k].n = (int)ni;
		for (i = 0; kind[k].v && i < ni; i++) {
			const float *a = vv + (ix[i] < nv ? ix[i] : 0) * 9;
			float *o = kind[k].v + i * 12;
			uint32_t mat;
			memcpy(&mat, a + 8, 4);
			o[0] = a[0]; o[1] = a[1]; o[2] = a[2]; o[3] = a[6];
			o[4] = a[3]; o[5] = a[4]; o[6] = a[5]; o[7] = a[7];
			o[8] = (float)(mat < nm ? slot[mat] : 0); o[9] = o[10] = o[11] = 0;
		}
		free(vv); free(ix);
		if (!kind[k].v) goto out;
		if (kind[k].n > most) most = kind[k].n;
	}
	if (!most || !ntex) goto out;
	if (!(buf = calloc((size_t)GRASS_KINDS * most, 48))) goto out;	/* padded with nothing (degenerate) */
	for (k = 0; k < GRASS_KINDS; k++) memcpy(buf + (size_t)k * most * 12, kind[k].v, (size_t)kind[k].n * 48);
	memset(&bd, 0, sizeof bd);
	bd.ByteWidth = GRASS_KINDS * most * 48;
	bd.Usage = D3D11_USAGE_IMMUTABLE;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = 16;
	sd.pSysMem = buf; sd.SysMemPitch = sd.SysMemSlicePitch = 0;
	hr = ID3D11Device_CreateBuffer(R.dev, &bd, &sd, &GR.mv);
	memset(&sv, 0, sizeof sv);
	sv.Format = DXGI_FORMAT_UNKNOWN; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = GRASS_KINDS * most * 3;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)GR.mv, &sv, &GR.mv_srv);
	if (FAILED(hr)) { say("d3d11: grass: no model buffer (%08lX)", (unsigned long)hr); goto out; }
	for (k = 0; k < ntex; k++) {
		snprintf(path, sizeof path, "%s%s", dir, tex[k]);
		if (!(pic[k] = r11_pic_load(path, &pw, &ph)) || (k && (pw != w || ph != h))) { say("d3d11: grass: %s unreadable or not %ux%u", path, w, h); goto out; }
		w = pw; h = ph;
	}
	memset(&td, 0, sizeof td);
	td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = ntex;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &GR.mt);
	memset(&sv, 0, sizeof sv);
	sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	sv.Texture2DArray.MipLevels = (UINT)-1; sv.Texture2DArray.ArraySize = ntex;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)GR.mt, &sv, &GR.mt_srv);
	if (FAILED(hr)) { say("d3d11: grass: no model textures (%08lX)", (unsigned long)hr); goto out; }
	{
		UINT mips = 1, s2 = w > h ? w : h;
		while (s2 > 1) { s2 >>= 1; mips++; }
		for (k = 0; k < ntex; k++) ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)GR.mt, k * mips, NULL, pic[k], w * 4, 0);
		ID3D11DeviceContext_GenerateMips(R.ctx, GR.mt_srv);
	}
	GR.mverts = most;
	ok = 1;
	say("d3d11: grass: models from %s, %d vertices each, %d textures of %ux%u", dir, most, ntex, w, h);
out:
	for (k = 0; k < GRASS_KINDS; k++) free(kind[k].v);
	for (k = 0; k < 4; k++) free(pic[k]);
	free(buf);
	return ok;
}

static void r11_grass_init(void)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_BUFFER_DESC bd;
	D3D11_RASTERIZER_DESC rd;
	ID3DBlob *b[4];
	HRESULT h = S_OK;
	char v[32];
	int k;

	cfg_str("d3d11", "grass_height", "1.2", v, sizeof v); GR.height = (float)atof(v);
	cfg_str("d3d11", "grass_width", "0.5", v, sizeof v); GR.width = (float)atof(v);
	cfg_str("d3d11", "grass_radius", "80", v, sizeof v); GR.radius = (float)atof(v);
	cfg_str("d3d11", "grass_green", "0.02", v, sizeof v); GR.green = (float)atof(v);
	cfg_str("d3d11", "grass_spacing", "0.4", v, sizeof v); GR.spacing = (float)atof(v);
	GR.model = cfg_int("d3d11", "grass_model", 1);
	if (GR.model) {
		char dir[MAX_PATH], p[MAX_PATH];
		cfg_str("d3d11", "grass_model_dir", "d3d11\\clutter", p, sizeof p);
		if (p[0] && p[1] == ':') snprintf(dir, sizeof dir, "%s\\", p);
		else snprintf(dir, sizeof dir, "%s%s\\", g_dir, p);
		cfg_str("d3d11", "grass_model_spacing", "0.9", v, sizeof v); GR.spacing = (float)atof(v);
		cfg_str("d3d11", "grass_model_size", "0.8", v, sizeof v); GR.msize = (float)atof(v);
		cfg_str("d3d11", "grass_model_dry", "0.5", v, sizeof v); GR.mdry = (float)atof(v);
		if (GR.msize <= 0.05f || GR.msize > 5) GR.msize = 0.8f;
		if (GR.mdry < 0 || GR.mdry > 1) GR.mdry = 0.5f;
		GR.model = r11_grass_models(dir);
	}
	if (GR.height <= 0 || GR.height > 20) GR.height = 1.2f;
	if (GR.width <= 0 || GR.width > 10) GR.width = 0.5f;
	if (GR.radius < 5 || GR.radius > 150) GR.radius = 80;
	if (GR.spacing < 0.1f || GR.spacing > 5) GR.spacing = 0.4f;
	GR.cells = (int)(2 * GR.radius / GR.spacing) + 2;
	if (GR.cells > 1024) GR.cells = 1024;
	GR.half = GR.radius + 20;

	b[0] = r11_compile("vs_gmap", "vs_5_0"); b[1] = r11_compile("ps_gmap", "ps_5_0");
	b[2] = r11_compile("vs_grass", "vs_5_0"); b[3] = r11_compile("ps_grass", "ps_5_0");
	for (k = 0; k < 4; k++) if (!b[k]) h = E_FAIL;
	if (SUCCEEDED(h)) h = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b[0]), ID3D10Blob_GetBufferSize(b[0]), NULL, &GR.vs_map);
	if (SUCCEEDED(h)) h = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b[1]), ID3D10Blob_GetBufferSize(b[1]), NULL, &GR.ps_map);
	if (SUCCEEDED(h)) h = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b[2]), ID3D10Blob_GetBufferSize(b[2]), NULL, &GR.vs);
	if (SUCCEEDED(h)) h = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b[3]), ID3D10Blob_GetBufferSize(b[3]), NULL, &GR.ps);
	for (k = 0; k < 4; k++) if (b[k]) ID3D10Blob_Release(b[k]);
	if (SUCCEEDED(h) && (b[0] = r11_compile("ps_gwater", "ps_5_0"))) {	/* the water, into the map: no blades */
		if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b[0]), ID3D10Blob_GetBufferSize(b[0]), NULL, &GR.ps_water))) GR.ps_water = NULL;
		ID3D10Blob_Release(b[0]);
	}

	memset(&td, 0, sizeof td);
	td.Width = td.Height = GRASS_MAP;
	td.MipLevels = td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	if (SUCCEEDED(h)) h = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &GR.map);
	if (SUCCEEDED(h)) h = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)GR.map, NULL, &GR.map_rtv);
	if (SUCCEEDED(h)) h = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)GR.map, NULL, &GR.map_srv);
	td.Format = DXGI_FORMAT_D32_FLOAT;
	td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	if (SUCCEEDED(h)) h = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &GR.mdepth);
	if (SUCCEEDED(h)) h = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)GR.mdepth, NULL, &GR.mdsv);

	memset(&bd, 0, sizeof bd);
	bd.ByteWidth = 8 * 16;
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (SUCCEEDED(h)) h = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &GR.cb);
	if (SUCCEEDED(h) && GR.model) {
		ID3DBlob *mv = r11_compile("vs_gmodel", "vs_5_0"), *mp = r11_compile("ps_gmodel", "ps_5_0");
		HRESULT hm = mv && mp ? S_OK : E_FAIL;
		if (SUCCEEDED(hm)) hm = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(mv), ID3D10Blob_GetBufferSize(mv), NULL, &GR.vs_m);
		if (SUCCEEDED(hm)) hm = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(mp), ID3D10Blob_GetBufferSize(mp), NULL, &GR.ps_m);
		bd.ByteWidth = 3 * 16;
		if (SUCCEEDED(hm)) hm = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &GR.mcb);
		if (mv) ID3D10Blob_Release(mv);
		if (mp) ID3D10Blob_Release(mp);
		if (FAILED(hm)) { say("d3d11: grass: no model shaders (%08lX); blades instead", (unsigned long)hm); GR.model = 0; }
	}

	memset(&rd, 0, sizeof rd);
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;		/* blades from both sides; the map's patches either way round */
	rd.DepthClipEnable = TRUE;
	if (SUCCEEDED(h)) h = ID3D11Device_CreateRasterizerState(R.dev, &rd, &GR.rs);

	if (FAILED(h)) { say("d3d11: no grass (%08lX)", (unsigned long)h); return; }
	GR.ready = 1;
	R.wl_want = 1;			/* the water's level, to keep blades out of it */
	say("d3d11: grass within %.0f m, %dx%d cells of %.2f m, %s %.2f; the ground's map %dx%d over %.0f m",
	    GR.radius, GR.cells, GR.cells, GR.spacing, GR.model ? "clumps (models) sized" : "blades tall", GR.model ? GR.msize : GR.height,
	    GRASS_MAP, GRASS_MAP, 2 * GR.half);
}

/* At a frame's end: the frame's terrain patches from above - colour and height. */
static void r11_grass_map(void)
{
	const float *c;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT vp;
	float *out, mx, mz, H = GR.half, step = 2 * GR.half / GRASS_MAP;
	float clear[4] = { 0, 0, 0, -1e9f };
	UINT n = 0, max = 300000, stride = 36, off = 0, wfirst;
	int i, k, t, nrun = 0;
	static struct r11_run run[1024];
	static DWORD told;
	int seen = 0, nod = 0, notex = 0, out_ = 0;

	GR.drawn = 0;
	if (!GR.ready || !(c = r11_view())) return;
	mlr_regions_forget();			/* (at the frame's end: some of its shapes may be gone) */
	mx = floorf(c[3] / step) * step;		/* on the texel grid: the map does not swim */
	mz = floorf(c[11] / step) * step;
	if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.mlrd_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
	out = m.pData;
	for (i = 0; i < g_mlr_nshapes && n + 3 <= max && nrun < 1024; i++) {
		const float *M = g_mlr_shapes[i].m;
		void **prims;
		int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims);
		for (k = 0; k < np && n + 3 <= max && nrun < 1024; k++) {
			const BYTE *tp = prims[k], *ix;
			const float *pv, *tf;
			float tu, tv;
			int nv, ni, d, first = n;
			DWORD h;
			LPDIRECTDRAWSURFACE7 surf;
			struct r11_tex *tex;
			if (!mlr_readable(tp, 0x188) || *(const DWORD *)tp != MLR_TERRAIN2_VT) continue;
			if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni) || ni < 3) continue;
			seen++;
			h = *(const DWORD *)(tp + 0x24) & 0xFFFF;
			for (d = 0; d < 8 && (*(const DWORD *)(tp + 0xA8 + 4 * d) & 0xFFFF) != h; d++) ;
			if (d == 8) { nod++; continue; }
			tf = (const float *)(tp + 0xC8 + 16 * d);
			tu = *(const float *)(tp + 0x148 + 4 * d);
			tv = *(const float *)(tp + 0x168 + 4 * d);
			if (!(surf = mlr_prim_surface(prims[k])) || !(tex = r11_texture(surf))) { notex++; continue; }
			for (t = 0; t + 2 < ni && n + 3 <= max; t += 3) {
				float q[3][9];
				int e;
				float lx = 1e9f, hx = -1e9f, lz = 1e9f, hz = -1e9f;
				for (e = 0; e < 3; e++) {
					const float *P;
					float wx, wy, wz;
					if (ix[t + e] >= nv) break;
					P = pv + ix[t + e] * 3;
					wx = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
					wy = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
					wz = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
					if (wx < lx) lx = wx; if (wx > hx) hx = wx; if (wz < lz) lz = wz; if (wz > hz) hz = wz;
					q[e][0] = (wx - mx) / H; q[e][1] = (wz - mz) / H;
					q[e][2] = (c[7] - 1.0f - wy) / 8000.0f; q[e][3] = 1;	/* the highest ground below the camera wins (not a canopy or overhang over it) */
					q[e][4] = 1.0f - (P[0] - tf[0]) * tu; q[e][5] = 1.0f - (P[2] - tf[1]) * tv;	/* as our ground's (r11.c): both run the other way */
					q[e][6] = wy; q[e][7] = 0; q[e][8] = 0;	/* its height, through the "normal" */
				}
				if (e == 3 && (hx < mx - H || lx > mx + H || hz < mz - H || lz > mz + H)) out_++;
				if (e < 3 || hx < mx - H || lx > mx + H || hz < mz - H || lz > mz + H) continue;	/* not over the map */
				memcpy(out + n * 9, q, sizeof q);
				n += 3;
			}
			if ((int)n > first) {
				run[nrun].first = first; run[nrun].n = n - first; run[nrun].srv = tex->srv;
				nrun++;
			}
		}
	}
	wfirst = n;
	for (i = 0; i < g_nwtri && n + 3 <= max; i++) {	/* the frame's water: above the ground there, no blades */
		int e;
		for (e = 0; e < 3; e++) {
			float *o = out + (n + e) * 9;
			o[0] = (g_wtri[i][e][0] - mx) / H; o[1] = (g_wtri[i][e][2] - mz) / H;
			o[2] = (c[7] - 1.0f - g_wtri[i][e][1]) / 8000.0f; o[3] = 1;
			o[4] = o[5] = 0; o[6] = g_wtri[i][e][1]; o[7] = o[8] = 0;
		}
		n += 3;
	}
	g_nwtri = 0;
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.mlrd_vb, 0);
	if (!n) return;

	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &GR.map_rtv, GR.mdsv);
	ID3D11DeviceContext_ClearRenderTargetView(R.ctx, GR.map_rtv, clear);
	ID3D11DeviceContext_ClearDepthStencilView(R.ctx, GR.mdsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	vp.TopLeftX = vp.TopLeftY = 0; vp.Width = vp.Height = GRASS_MAP; vp.MinDepth = 0; vp.MaxDepth = 1;
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &vp);
	ID3D11DeviceContext_RSSetState(R.ctx, GR.rs);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_less, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_mlr);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.mlrd_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, GR.vs_map, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, GR.ps_map, NULL, 0);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.smp_wrap);
	for (i = 0; i < nrun; i++) {
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &run[i].srv);
		ID3D11DeviceContext_Draw(R.ctx, run[i].n, run[i].first);
	}
	{ ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &nul); }
	if (n > wfirst && GR.ps_water) {
		ID3D11DeviceContext_PSSetShader(R.ctx, GR.ps_water, NULL, 0);
		ID3D11DeviceContext_Draw(R.ctx, n - wfirst, wfirst);
	}
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);	/* the map is read next frame */
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	GR.mx = mx; GR.mz = mz;
	GR.have_map = 1;
	if (GetTickCount() - told > 20000) {
		told = GetTickCount();
		say("d3d11: grass: the ground's map from %d patches, %u triangles (of %d patches: %d without their depth's texture, %d without a surface; %d triangles off the map); camera %.1f %.1f %.1f",
		    nrun, n / 3, seen, nod, notex, out_, c[3], c[7], c[11]);
	}
}

/* Into the scene, once a frame, after MLR's world: the blades. The scene's
 * targets are bound; MLR's lights and fog (b1, b3) are set. */
static void r11_grass_draw(void)
{
	const float *c, *P;
	D3D11_MAPPED_SUBRESOURCE m;
	float *g;
	ID3D11ShaderResourceView *nul = NULL;

	if (!GR.ready || !GR.have_map || GR.drawn) return;
	if (!r11_main_clipper() || !(c = r11_view())) return;
	P = (const float *)((const BYTE *)r11_main_clipper() + 0x74);
	if (!(P[0] > 0.1f && P[5] > 0.1f)) return;
	GR.drawn = 1;
	if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)GR.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
	g = m.pData;
	g[0] = c[3] - GR.cells / 2 * GR.spacing; g[1] = c[11] - GR.cells / 2 * GR.spacing; g[2] = GR.spacing; g[3] = (float)GR.cells;
	g[4] = GR.mx; g[5] = GR.mz; g[6] = 1.0f / GR.half; g[7] = GRASS_MAP;
	g[8] = c[0]; g[9] = c[4]; g[10] = c[8]; g[11] = R.wl;		/* the water's level near the camera, if any: no blades below it */
	g[12] = c[1]; g[13] = c[5]; g[14] = c[9]; g[15] = R.wl_ok ? 1.0f : 0.0f;
	g[16] = c[2]; g[17] = c[6]; g[18] = c[10]; g[19] = 0;
	g[20] = c[3]; g[21] = c[7]; g[22] = c[11]; g[23] = (GetTickCount() % 600000) / 1000.0f;
	g[24] = 2 * P[0]; g[25] = 2 * P[5]; g[26] = P[10]; g[27] = P[11];
	g[28] = GR.height; g[29] = GR.width; g[30] = GR.radius; g[31] = GR.green;
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)GR.cb, 0);

	ID3D11DeviceContext_RSSetState(R.ctx, GR.rs);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_less, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 4, 1, &GR.cb);
	ID3D11DeviceContext_VSSetShaderResources(R.ctx, 8, 1, &GR.map_srv);
	if (GR.model && SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)GR.mcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		float *k = m.pData;
		k[0] = (float)GR.mverts; k[1] = GR.msize; k[2] = GR.mdry; k[3] = 0;
		memcpy(k + 4, g_grass_tint, sizeof g_grass_tint);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)GR.mcb, 0);
		ID3D11DeviceContext_VSSetShader(R.ctx, GR.vs_m, NULL, 0);
		ID3D11DeviceContext_PSSetShader(R.ctx, GR.ps_m, NULL, 0);
		ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 6, 1, &GR.mcb);
		ID3D11DeviceContext_VSSetShaderResources(R.ctx, 10, 1, &GR.mv_srv);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 11, 1, &GR.mt_srv);
		ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.smp_wrap);
		ID3D11DeviceContext_DrawInstanced(R.ctx, GR.mverts, GR.cells * GR.cells, 0, 0);
		ID3D11DeviceContext_VSSetShaderResources(R.ctx, 10, 1, &nul);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 11, 1, &nul);
	} else {
		ID3D11DeviceContext_VSSetShader(R.ctx, GR.vs, NULL, 0);
		ID3D11DeviceContext_PSSetShader(R.ctx, GR.ps, NULL, 0);
		ID3D11DeviceContext_Draw(R.ctx, GR.cells * GR.cells * 3, 0);
	}
	ID3D11DeviceContext_VSSetShaderResources(R.ctx, 8, 1, &nul);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	GR.blades = GR.cells * GR.cells;
}

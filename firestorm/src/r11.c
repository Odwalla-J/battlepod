/* r11.c: the main view drawn by Direct3D 11 ([d3d11] enable=1).
 *
 * Included by ddraw.c, after d3dprobe.c, whose device hooks call in here.
 *
 * GameOS draws the main view through one IDirect3DDevice7 with pretransformed
 * vertices only (FVF 0x1C4: x, y, z, rhw, diffuse, specular whose alpha is
 * the fog, one texture coordinate), two texture stages at most, render and
 * stage states, and textures it fills itself (d3d7-probe-*.txt has the
 * census). Every one of those calls is replayed here on a Direct3D 11 device
 * - on the PC's high-performance adapter, multisampled, at a multiple of the
 * game's size if asked - and the result is presented in the main view's
 * window instead of the DirectDraw back buffer. The Direct3D 7 device goes on
 * drawing too unless [d3d11] d3d7_draws=0, so the game sees nothing change
 * and a snapshot can compare the two.
 *
 * What is not done here falls back by itself: until the first frame is
 * presented, or if anything fails, the window is drawn as before. */

#define D3DCOLORVALUE_DEFINED		/* d3dtypes.h has it, with the same layout */
#include <d3d11_1.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>

#define R11_VB_BYTES (8u << 20)
#define R11_IB_BYTES (2u << 20)
#define R11_TEXES 4096
static int g_r11_drawfast;			/* (defined with the scene pass, r11_mlr_draw) */
static void r11_gt_start(void);			/* (the GPU's timing, with r11_present: the frame's drawing begins; our world's draws) */
static void r11_gt_world(int end);
static int g_r11_shc = 1;
static int g_r11_gbfirst = 1;			/* the occlusion's normal from the G-buffer first (r11 gbfirst 0: from the distances always, as before) */
static UINT g_mlrvb_pos, g_fmapvb_pos, g_mlrdvb_pos;		/* the sun casters' vertex buffers as rings: the next free vertex (r11_mlr_shadow) */			/* the shadow casters kept on the card when made (r11 shcache 0: the CPU's, to compare) */
#define R11_LEVELS 13

struct r11_tex {
	LPDIRECTDRAWSURFACE7 s;			/* the game's texture (its top level) */
	LPDIRECTDRAWSURFACE7 lv[R11_LEVELS];	/* its levels, s first */
	int nlv;
	DWORD w, h, rm, gm, bm, am, bits;
	int cut;				/* alpha cut out (foliage, fences): lit from both sides (mlr_lit) */
	int ckey;				/* a source colour key: its texels (ckval) read as alpha 0, discarded */
	DWORD ckval;				/* when the colour key's on (D3DRENDERSTATE_COLORKEYENABLE) */
	int rendered;				/* another device draws into it: read every frame */
	DWORD gen, upgen;			/* changed / uploaded */
	DWORD used;				/* frame last used */
	DWORD upframe;				/* frame last uploaded */
	float mean[3];				/* its top level's average colour (0..1), when read: water is not red (Hotplate's lava) */
	char name[40];				/* its name (what it holds), when named: for the frame dump */
	int hd;					/* drawn as a picture (d3d11\textures) */
	ID3D11Texture2D *t;
	ID3D11ShaderResourceView *srv;
	ID3D11Texture2D *wt;			/* lit_windows: its window panes, each on or off (r11_tex_windows) */
	ID3D11ShaderResourceView *wsrv;
};

/* The pixel shader's constants: GameOS's state at a draw. */
struct r11_consts {
	float vp[4];		/* 2/W, -2/H, the half-pixel offset in game pixels */
	UINT st0[4];		/* colorop, colorarg1, colorarg2, alphaop */
	UINT st0b[4];		/* alphaarg1, alphaarg2, a texture bound, its colour key on */
	UINT st1[4];
	UINT st1b[4];
	float tfactor[4];
	float fog[4];		/* fog colour, fog on */
	UINT misc[4];		/* alpha test on, its function, its reference, flat shading */
	UINT misc2[4];		/* specular on; MLR's draw */
	float wa[4];		/* water ([d3d11] water): the world's up in view space, on */
	float wb[4];		/* towards the sun (view space), the glint's strength */
	float wc[4];		/* the sun's colour, the ripples' strength */
	float wd[4];		/* the sky's colour (the fog's), the reflection's strength */
	float we[4];		/* fx, fy (MLR's projection), a texel of the water's texture (u, v) */
	float wx[4];		/* the world's x and z axes in view space */
	float wz[4];
	float wf[4];		/* the scene's size (render pixels), its colour and distance copied for the water, - */
	float wr[4];		/* the water's ripples (the pack's ocean.bin): metres a tile, frames, the frame now, strength (0: none) */
};

static struct {
	int want, failed, active;
	int core, main_made;		/* r11_core done (the device); the main view's own made (r11_init) */
	void *dev7;			/* the IDirect3DDevice7 mirrored */
	struct dev *d;
	HWND hwnd;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11DeviceContext1 *ctx1;
	IDXGISwapChain1 *sc;
	UINT w, h;			/* the game's pixels */
	UINT rw, rh;			/* ours: w, h times scale */
	UINT msaa, scale, aniso;
	int terrain_fine;
	int ground_light;		/* level ground lit to its map's colour (the game's own ground is unlit) */
	float det_strength, det_fade, det_size;	/* the ground's detail: strength, distance it fades out by, tile (m) */
	float det_sharpen;		/* the map's soft patches: their edges' contrast raised by this, ragged by the grain */
	int det_n;			/* its materials (0: none) */
	float det_ref[8][4];		/* their colours */
	ID3D11Texture2D *det_tex;
	ID3D11ShaderResourceView *det_srv;
	ID3D11Buffer *cbd;		/* ps_mlr_ground's constants */
	ID3D11ShaderResourceView *wr_srv;	/* the water's ripples ([d3d11] water_ripples; the pack's ocean.bin) */
	ID3D11Texture2D *wr_tex;
	float wr_tile, wr_period, wr_strength;
	int wr_frames;		/* the ground from its finer depth (2.5 m a texel) where it has one */
	ID3D11Texture2D *rt, *ds, *resolved;
	ID3D11ShaderResourceView *ds_srv;	/* the depth, readable (multisampled): the water's copy of what is under it */
	ID3D11PixelShader *ps_wdist;
	ID3D11RenderTargetView *rtv;
	ID3D11DepthStencilView *dsv;
	ID3D11ShaderResourceView *resolved_srv;
	ID3D11VertexShader *vs, *vs_blit;
	ID3D11PixelShader *ps, *ps_blit;
	ID3D11InputLayout *il;
	ID3D11Buffer *vb, *ib, *cb;
	UINT vbpos, ibpos;
	ID3D11SamplerState *blit_sampler;
	/* ambient occlusion: each pixel's view distance, its copy, the occlusion */
	ID3D11Texture2D *rt2, *dres, *aot;
	ID3D11RenderTargetView *rtv2, *dres_rtv, *ao_rtv;
	ID3D11ShaderResourceView *rt2_srv, *dres_srv, *ao_srv;
	ID3D11PixelShader *ps_ao, *ps_post, *ps_dres, *ps_ao_h;
	int ao_half;		/* [d3d11] ao_half: the occlusion and sun-shadow pass at half the size, each sample with its distance */
	ID3D11Buffer *cbp;
	int ssao;
	float ao_radius, ao_strength, sharpen;
	int ao_taps;		/* [d3d11] ssao_taps: the occlusion's samples a pixel (4-12, 12 as before) */
	/* bloom: two quarter-size pictures, the bright part and its blur */
	ID3D11Texture2D *bla, *blb;
	ID3D11RenderTargetView *bla_rtv, *blb_rtv;
	ID3D11ShaderResourceView *bla_srv, *blb_srv;
	ID3D11PixelShader *ps_bright, *ps_blur_h, *ps_blur_v;
	float bloom, bloom_thr;
	/* sun shadows: MLR's sun (an MLRInfiniteLight, found by its vtable) and the camera */
	int sun_on, sh_water, bigwatch, mlr_unlit;
	float fog_scale, lookup_sun;
	int fxaa;			/* [d3d11] fxaa: the composite smooths the scene's edges (ps_post's fxaa) */
	float lt[8]; int lt_ok, shadow_relight, shadowlight_turn;	/* the frame's MLR ambient (0..2) and sun (4..6) colours, for the post's shadows */		/* [d3d11] fog_scale: the fog's clear and full distances times this (with far_clip) */
	float sun_strength, sun_len, sun_thick, sun_flip, sun_flipz;
	DWORD *sun_obj;			/* the light, once found */
	char *sun_scan;			/* the scan's place in memory; NULL when done */
	int sun_scanning;
	/* the shadow map: the frame's opaque draws, again, from the sun */
	int sun_map;			/* [d3d11] sun_method = map */
	UINT smap_size;
	float smap_range;
	double t_far_us, t_sh[2], t_spl[5], t_pnt; int t_shn[2], t_spln[5], t_pntn;	/* (t_spl: the searchlights' pass by how many cast, this run) */	/* the far map's draw (us, summed as t_us); the shadow map's without and with it, and their frames */
	UINT fmap_n; int fmap_on, fmap_ready;	/* the far map's vertices written, the last frame had it, written this frame */
	ID3D11Buffer *fmap_vb;			/* the far map's triangles, the last frame */
	ID3D11Texture2D *smap;
	ID3D11DepthStencilView *smap_dsv;
	ID3D11ShaderResourceView *smap_srv;
	UINT fmap_size;			/* [d3d11] sun_far_map_size, sun_far_range (0: none): a second, coarser map past the first */
	float fmap_range;
	ID3D11Texture2D *fmap;
	ID3D11DepthStencilView *fmap_dsv;
	ID3D11ShaderResourceView *fmap_srv;
	ID3D11VertexShader *vs_shadow;
	ID3D11PixelShader *ps_shadow;
	ID3D11Buffer *cbs;
	ID3D11RasterizerState *rs_shadow;
	ID3D11RasterizerState *rs_mlr;	/* MLR's meshes: both sides (the ground's patches wind the other way from the meshes') */
	ID3D11DepthStencilState *ds_shadow;
	ID3D11SamplerState *smp_cmp;
	ID3D11ShaderResourceView *cur_srv0;
	ID3D11SamplerState *cur_smp0;
	struct { D3D11_PRIMITIVE_TOPOLOGY topo; int base, first; UINT count; int indexed;
		 ID3D11ShaderResourceView *srv; ID3D11SamplerState *smp; float atest, aref; } sh[4096];
	int nsh;
	int wrapped;			/* the ring buffers started again during this frame */
	/* MLR's shapes drawn as lines over the picture ([d3d11] mlr_debug) */
	int mlr_debug;
	int mlr_shadows;		/* the shadow map from MLR's meshes ([d3d11] mlr_shadows) */
	ID3D11Buffer *mlr_vb;
	UINT mlr_tris;
	int fmap_shc;			/* the far map has the pool's casters this frame */
	UINT fmap_base;			/* its CPU-made casters' first vertex (the ring) */
	int shc_on;			/* [d3d11] shadow_cache: MLR's casters kept on the card (r11_shc_*) */
	ID3D11Buffer *shc_vb, *shc_mb, *shc_cb[2];	/* their vertices; each slot's matrices (near map, far map); which (0, 3) */
	ID3D11ShaderResourceView *shc_srv;
	ID3D11VertexShader *vs_shc;
	/* MLR's meshes drawn by us ([d3d11] mlr_draw, research) */
	int mlr_draw;
	ID3D11VertexShader *vs_mlr;
	ID3D11PixelShader *ps_mlr;
	ID3D11InputLayout *il_mlr;
	ID3D11Buffer *mlrd_vb;
	ID3D11Texture2D *mlr_ds;
	ID3D11DepthStencilView *mlr_dsv;
	ID3D11SamplerState *smp_wrap, *smp_clamp;	/* (clamp: the ground patches' pictures) */
	ID3D11SamplerState *smp_det[4];		/* the ground's detail ([d3d11] detail_aniso): trilinear, 2x, 4x anisotropic, as smp_wrap (8x) */
	int det_smp;				/* ... which */
	ID3D11DepthStencilState *ds_less;
	int mlr_gbuffer;
	int mlr_hide;			/* [d3d11] mlr_hide (research): MLR's own draws left out */
	int mlr_replace;		/* [d3d11] mlr_replace: MLR's opaque draws made by us, in world space */
	int mlr_lights;			/* [d3d11] mlr_lights: MLR's own light colours (else a fixed 0.6 + 0.5 N.L) */
	int mlr_upto;			/* the shapes drawn so far this frame */
	int mlr_in_runs, mlr_in_tris, mlr_in_notex;
	int mlr_kept;			/* MLR's opaque draws left to the game: textures we did not draw with */	/* drawn into the scene this frame */
	ID3D11Buffer *mlrf_vb;		/* the frame's in-scene vertices, copied as drawn: the G-buffer's */
	struct r11_run { int first, n; ID3D11ShaderResourceView *srv, *wsrv; int ground, water; float mu, mv; } frun[8192];
	int nfrun, mlrf_n, frun_ok;
	ID3D11PixelShader *ps_mlr_in, *ps_mlr_water, *ps_mlr_ground;	/* ... and its water (a flat 64x64 mesh: Jungle's) */
	ID3D11Buffer *cbf;		/* its fog: colour; a, b (fog = a + b * distance), on */
	double fs[5];			/* the fog's fit this frame: n, sum z, sum f, sum zz, sum zf */
	float fog_a, fog_b;
	int ground_fog;
	float layer_bias;
	float soft; int snow, sp_copied, sp_n, soft_dbg;
	float lod_boost;		/* [d3d11] lod_boost (m): the game's levels of detail kept this much further out */
	int lit_win, win_tex;		/* [d3d11] lit_windows (0 off); textures given window masks */
	float glow; int ngl;		/* [d3d11] weapon_glow: the frame's additive effects drawn again into the bloom, this bright; how many */
	struct { D3D11_PRIMITIVE_TOPOLOGY topo; int base, first, count, indexed; ID3D11ShaderResourceView *srv; ID3D11SamplerState *smp; } gl[512];
	ID3D11PixelShader *ps_glow; ID3D11BlendState *bs_add;	/* [d3d11] soft_particles (m, 0 off): effects fade where they meet the scene; this draw is one; the distance copied */
	int twoside;			/* [d3d11] twoside: cut-out foliage lit from both sides */
	int cut_shadows;		/* [d3d11] cut_shadows: cut-out primitives cast into the shadow map (whole cards) */
	DWORD thread;			/* the main view's draws' (the radar's must be the same: they share the context) */
	int ground_pl;			/* [d3d11] ground_lights: the point and projected lights on our ground (with ground_light) */
	int blobs, sun_mapped;		/* [d3d11] blob_shadows: the 'Mechs' blob shadows where the sun's map is not; the last frame had it */
	int beams;			/* [d3d11] beams (percent, 0 off): searchlights' beams in the air */
	int sky_amb;			/* [d3d11] sky_ambient (percent, 0 off): the ambient from the sky above, the ground below */
	int spl_on, spl_size;		/* [d3d11] searchlight_shadows (2: its shadows red), searchlight_shadow_size: the nearest projected light casts shadows */
	ID3D11Texture2D *spl_tex; ID3D11DepthStencilView *spl_dsv[4]; ID3D11ShaderResourceView *spl_srv;	/* one slice per searchlight */
	int spl_max, spl_n, spl_slot[4];	/* [d3d11] searchlight_shadow_count (1-4); this frame's casting searchlights: their places among the lights */
	float spl_rows[4][16], spl_w[4][3], spl_range[4];	/* each one's view -> its map, place in the world, range */
	int pnt_on, pnt_max, pnt_size, pnt_n, pnt_slot[4];	/* [d3d11] point_shadows (2: red), point_shadow_count, point_shadow_size; this frame's casting point lights */
	int pnt_allfaces;		/* research (r11 pntallfaces 1): every shape into all six faces, as before the face test */
	float pnt_rows[4][6][16], pnt_w[4][3], pnt_reach[4];	/* each one's view -> its cube's faces, place in the world, reach + 30 m */
	ID3D11Texture2D *pnt_tex; ID3D11DepthStencilView *pnt_dsv[24]; ID3D11ShaderResourceView *pnt_srv; ID3D11Buffer *pnt_vb;	/* six slices per light */
	int lookup_shadows;		/* [d3d11] lookup_shadows: the look-up sun's baked shadows (2 objects and the ground, 1 objects, 0 none, 3 as 2 with the ground's red) */
	ID3D11Texture2D *lk_tex; ID3D11ShaderResourceView *lk_srv; const void *lk_obj, *lk_zones; int lk_ok; float lk_c[5]; int lk_cur, lk_post;	/* its map (r11_lookup_grid); found this frame; in the post's sun shadows (the last frame) */
	int ground_tint, gtint_ok; float gtint[3]; DWORD gtint_at;	/* [d3d11] ground_tint: the game's ground vertex colour on ours */		/* [d3d11] layer_bias, per mille of the distance (r11_update_consts) */			/* [d3d11] ground_fog: the game's own fog where the ground is (r11_fog_*) */
	ID3D11Texture2D *fg_tex; ID3D11ShaderResourceView *fg_srv; ID3D11SamplerState *fg_smp;
	int mlr_n[4], mlr_t[4];		/* MLR's draws this frame: [0] opaque, [1] blended, [2] no z-write, [3] not MLR's */		/* [d3d11] mlr_gbuffer: exact normals and distances for the passes */
	ID3D11Texture2D *gb;
	ID3D11RenderTargetView *gb_rtv;
	ID3D11ShaderResourceView *gb_srv;
	ID3D11PixelShader *ps_gbuf;
	ID3D11VertexShader *vs_dbg;
	ID3D11PixelShader *ps_dbg;
	ID3D11InputLayout *il_dbg;
	ID3D11Buffer *dbg_vb;
	int fresh;			/* no draw yet this frame */
	/* GameOS's state, as last set */
	DWORD rs[256];
	DWORD tss[8][32];
	LPDIRECTDRAWSURFACE7 tex[8];
	D3DVIEWPORT7 vp;
	int dirty_cb;
	struct r11_consts c;
	/* state objects, made as they are met */
	struct { DWORD key; ID3D11BlendState *o; } blend[64];
	struct { DWORD key; ID3D11DepthStencilState *o; } depth[32];
	struct { DWORD key; ID3D11RasterizerState *o; } raster[16];
	struct { DWORD key; ID3D11SamplerState *o; } samp[64];
	int nblend, ndepth, nraster, nsamp;
	struct r11_tex tx[R11_TEXES];
	int ntx;
	DWORD frame, draws, tris, uploads, texfail;
	DWORD hd_made, hd_bc;		/* HD pictures made into textures; of them, from compressed DDS (r11tex.c) */
	double hd_mb;			/* the card's memory they take, MB */
	int water_on, wnow, w_ok, w_n;	/* [d3d11] water; this draw is water; the frame's view known; water draws this frame */
	DWORD wframe;
	float w_up[3], w_x[3], w_z[3], w_sun[3], w_col[3], w_fx, w_fy;
	int wl_want, wl_ok, wl_next_ok;	/* the water's level near the camera (for grass): wanted; last frame's; this frame's */
	float wl, wl_next;
	double t_us[6], tw[5], t_present, t_map, t_mapk[4]; int t_frames, t_calls;	/* (t_mapk: Map's time by buffer - our world's, the casters', their matrices, the rings) */	/* the world draw's parts (us, summed): texture scan, ground-normals pre-pass, main loop */	/* CPU time of our passes (us, summed): world, shadow map, G-buffer, grass map, grass, water copy */
	int dump_req, dump_now, dump_x, dump_y, dump_n;	/* the control port's "dump X Y": every draw of the next frame, and which cover (X, Y) */
	FILE *dump_f;
	int w_stage; float w_lastup;	/* the frame dump: how far a draw got in r11_is_water (2 camera, 3 HUD, 4 degenerate, 5 not flat, 6 water) */
	float wnear[3], wlow; DWORD wnear_at;	/* ... the lowest water seen: the sea */	/* the nearest water seen lately (world), when (the control port's "where") */
	int w_copied;
	float w_col_last[3];		/* the last water candidate's colour (for the log) */			/* this frame's scene copied for the water (colour: resolved, distance: dres) */
	int wl_n, wl_big;		/* flat see-through pieces within 150 m, counted for the log over 10 s; of them 25 m2 or more */
	float wl_maxa;
	DWORD tick;
	int d3d7_draws;
	int scene_drawn;		/* something drawn since the last present */
	int snap_post;			/* save the next presented picture too */
} R;

static void r11_save(ID3D11Texture2D *src, struct dev *d, const char *what);

/* ------------------------------------------------ shaders */

static const char R11_HLSL[] =
"cbuffer C : register(b0) {\n"
"  float4 vp; uint4 st0; uint4 st0b; uint4 st1; uint4 st1b; float4 tfactor; float4 fog; uint4 misc; uint4 misc2;\n"
"  float4 wa; float4 wb; float4 wc; float4 wd; float4 we; float4 wx; float4 wz; float4 wf; float4 wr;\n"
"};\n"
"Texture2D T0 : register(t0); Texture2D T1 : register(t1);\n"
"Texture2D WC : register(t10); Texture2D<float> WD : register(t11);\n"
"Texture2DArray<float2> WR : register(t14); SamplerState WS : register(s2);\n"	/* the ripples' slopes, frames of an FFT ocean (8 m, 5 s) */	/* the scene so far, its distance: under and around the water */
"SamplerState S0 : register(s0); SamplerState S1 : register(s1);\n"
"struct VI { float4 p : POSITION; float4 d : COLOR0; float4 s : COLOR1; float2 t : TEXCOORD0; };\n"
"struct VO { float4 p : SV_Position; float4 d : COLOR0; float4 s : COLOR1; float2 t : TEXCOORD0;\n"
"  nointerpolation float4 fd : COLOR2; nointerpolation float4 fs : COLOR3; float vw : TEXCOORD1; float3 vv : TEXCOORD2; };\n"
"struct PO { float4 c : SV_Target0; float4 vw : SV_Target1; };\n"
"VO vs_main(VI i) {\n"
"  VO o;\n"
"  float rhw = i.p.w > 1e-9 ? i.p.w : 1e-9;\n"
"  float w = 1.0 / rhw;\n"
"  float2 n = float2((i.p.x + vp.z) * vp.x - 1.0, (i.p.y + vp.w) * vp.y + 1.0);\n"
"  o.p = float4(n * w, max(saturate(i.p.z) - asfloat(misc2.z) * rhw, 0) * w, w);\n"
"  o.d = i.d; o.s = i.s; o.t = i.t; o.fd = i.d; o.fs = i.s;\n"
"  o.vw = i.p.w > 0.9999 && misc2.y == 0 ? 0.0 : w;\n"	/* rhw 1: the HUD and the rest of the 2D */
"  o.vv = wa.w > 0.5 || asfloat(misc2.w) != 0 ? float3(n.x / we.x * w, n.y / we.y * w, w) : 0;\n"	/* water: its place in view space */
"  return o;\n"
"}\n"
"float4 arg(uint a, float4 tex, float4 dif, float4 spe, float4 cur) {\n"
"  float4 r;\n"
"  uint k = a & 15;\n"
"  if (k == 0) r = dif; else if (k == 1) r = cur; else if (k == 2) r = tex; else if (k == 3) r = tfactor; else r = spe;\n"
"  if (a & 0x20) r = r.aaaa;\n"
"  if (a & 0x10) r = 1.0 - r;\n"
"  return r;\n"
"}\n"
"float4 op(uint o, float4 a1, float4 a2, float4 tex, float4 dif, float4 cur) {\n"
"  if (o == 2) return a1;\n"
"  if (o == 3) return a2;\n"
"  if (o == 4) return a1 * a2;\n"
"  if (o == 5) return saturate(a1 * a2 * 2);\n"
"  if (o == 6) return saturate(a1 * a2 * 4);\n"
"  if (o == 7) return saturate(a1 + a2);\n"
"  if (o == 8) return saturate(a1 + a2 - 0.5);\n"
"  if (o == 9) return saturate((a1 + a2 - 0.5) * 2);\n"
"  if (o == 10) return saturate(a1 - a2);\n"
"  if (o == 11) return saturate(a1 + a2 - a1 * a2);\n"
"  if (o == 12) return lerp(a2, a1, dif.a);\n"
"  if (o == 13) return lerp(a2, a1, tex.a);\n"
"  if (o == 15) return lerp(a2, a1, tfactor.a);\n"
"  if (o == 16) return saturate(a1 + a2 * (1 - tex.a));\n"
"  if (o == 17) return lerp(a2, a1, cur.a);\n"
"  if (o == 24) return saturate(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4).xxxx;\n"
"  return cur;\n"
"}\n"
"bool cmp(uint f, float a, float r) {\n"
"  if (f == 1) return false; if (f == 2) return a < r; if (f == 3) return a == r; if (f == 4) return a <= r;\n"
"  if (f == 5) return a > r; if (f == 6) return a != r; if (f == 7) return a >= r; return true;\n"
"}\n"
"PO ps_main(VO i) {\n"
"  PO o;\n"
"  float3 sdx = ddx(i.vv), sdy = ddy(i.vv);\n"	/* (soft particles: the surface's slope, before any branch) */
"  float4 dif = misc.w ? i.fd : i.d;\n"
"  float4 spe = misc.w ? i.fs : i.s;\n"
"  float4 t0 = st0b.z ? T0.Sample(S0, i.t) : float4(1, 1, 1, 1);\n"
"  if (st0b.w && t0.a < 0.5) discard;\n"	/* Direct3D 7's colour key: the key's texels (alpha 0 here) not drawn */
"  float4 cur = dif, c, a;\n"
"  c = op(st0.x, arg(st0.y, t0, dif, spe, cur), arg(st0.z, t0, dif, spe, cur), t0, dif, cur);\n"
"  a = op(st0.w, arg(st0b.x, t0, dif, spe, cur), arg(st0b.y, t0, dif, spe, cur), t0, dif, cur);\n"
"  if (st0.x == 1) c = dif;\n"
"  if (st0.w == 1) a = dif;\n"
"  cur = float4(c.rgb, a.a);\n"
"  if (st0.x != 1 && st1.x != 1) {\n"
"    float4 t1 = st1b.z ? T1.Sample(S1, i.t) : float4(1, 1, 1, 1);\n"
"    if (st1b.w && t1.a < 0.5) discard;\n"
"    c = op(st1.x, arg(st1.y, t1, dif, spe, cur), arg(st1.z, t1, dif, spe, cur), t1, dif, cur);\n"
"    a = st1.w == 1 ? cur : op(st1.w, arg(st1b.x, t1, dif, spe, cur), arg(st1b.y, t1, dif, spe, cur), t1, dif, cur);\n"
"    cur = float4(c.rgb, a.a);\n"
"  }\n"
"  if (misc2.x) cur.rgb = saturate(cur.rgb + spe.rgb);\n"
"  if (misc.x && !cmp(misc.y, round(cur.a * 255.0), (float)misc.z)) discard;\n"
"  if (wa.w > 0.5) {\n"	/* water: ripples from its texture, the sun's glint, the sky at a glancing view */
"    float h0 = dot(T0.Sample(S0, i.t).rgb, 0.333), hu = dot(T0.Sample(S0, i.t + float2(we.z, 0)).rgb, 0.333), hv = dot(T0.Sample(S0, i.t + float2(0, we.w)).rgb, 0.333);\n"
"    float3 N = normalize(wa.xyz - (hu - h0) * wc.w * wx.xyz - (hv - h0) * wc.w * wz.xyz);\n"
"    if (wr.w > 0) {\n"	/* the pack's ripples, at the water's place in the world, at two sizes (no repeat to see), animated */
"      float2 wp = float2(wx.w + dot(i.vv, wx.xyz), wz.w + dot(i.vv, wz.xyz));\n"
"      float f0 = floor(wr.z), fb = wr.z - f0, f1 = f0 + 1 >= wr.y ? 0 : f0 + 1;\n"
"      float2 g0 = wp / wr.x, g1 = wp / (wr.x * 3.7) + 0.37;\n"
"      float g2 = fmod(f0 + floor(wr.y * 0.5), wr.y), g3 = fmod(f1 + floor(wr.y * 0.5), wr.y);\n"
"      float2 sl = lerp(WR.Sample(WS, float3(g0, f0)), WR.Sample(WS, float3(g0, f1)), fb) * 2 - 1;\n"
"      sl += (lerp(WR.Sample(WS, float3(g1, g2)), WR.Sample(WS, float3(g1, g3)), fb) * 2 - 1) * 0.8;\n"
"      sl *= wr.w * saturate(1.5 - i.vv.z / 400);\n"	/* calmer far away (what the mips leave is the roughness) */
"      N = normalize(N - sl.x * wx.xyz - sl.y * wz.xyz);\n"
"    }\n"
"    float3 V = normalize(-i.vv);\n"
"    float fr = 0.02 + 0.98 * pow(1 - saturate(dot(N, V)), 5);\n"
"    float sp = pow(saturate(dot(N, normalize(wb.xyz + V))), 90) * wb.w;\n"
"    if (wf.z > 0.5) {\n"	/* the scene copied: through it, the shore, reflections of what is drawn */
"      int2 px = int2(i.p.xy), sz = int2(wf.xy) - 1;\n"
"      float w = i.vv.z, dB = WD.Load(int3(px, 0));\n"
"      float cosv = abs(dot(normalize(i.vv), wa.xyz));\n"
"      float depthV = dB > w ? (dB - w) * cosv : (dB > 0 ? 0 : 100);\n"	/* how deep, straight down */
"      float3 dN = N - wa.xyz;\n"
"      int2 rp = clamp(px + int2(float2(dot(dN, wx.xyz), -dot(dN, wz.xyz)) * wf.y * 0.04 * saturate(depthV)), 0, sz);\n"
"      if (WD.Load(int3(rp, 0)) < w) rp = px;\n"	/* bent only onto what is under the water */
"      float3 under = WC.Load(int3(rp, 0)).rgb;\n"
"      float3 deep = cur.rgb * 0.75;\n"
"      float3 body = lerp(deep, under * lerp(float3(1, 1, 1), cur.rgb * 1.6, 0.5), exp(-depthV / 2.5));\n"
"      float3 R = reflect(-V, N), refl = wd.rgb;\n"
"      [loop] for (int k = 0; k < 14 && fr > 0.05; k++) {\n"	/* along the reflected ray, on screen (not where it would hardly show) */
"        float t = 1.5 * pow(1.45, k);\n"
"        float3 P = i.vv + R * t;\n"
"        if (P.z < 1) break;\n"
"        float2 uv = float2(P.x * we.x / P.z * 0.5 + 0.5, 0.5 - P.y * we.y / P.z * 0.5);\n"
"        if (any(uv < 0) || any(uv > 1)) break;\n"
"        int2 q = int2(uv * wf.xy);\n"
"        float s = WD.Load(int3(q, 0));\n"
"        if (s > 0 && s < P.z && P.z - s < 0.35 * t + 2) { refl = WC.Load(int3(q, 0)).rgb; break; }\n"
"      }\n"
"      float3 col = lerp(body, refl, saturate(fr * 1.4)) + wc.rgb * sp;\n"
"      col = lerp(col, float3(0.9, 0.93, 0.95) * (0.3 + 0.7 * saturate(dot(wb.xyz, wa.xyz) + 0.3)), saturate(1 - depthV / 0.15) * saturate(h0 * 2.5) * 0.5);\n"	/* foam at the edge */
"      cur = float4(col, saturate(depthV / 0.08));\n"	/* the shore: soft */
"    } else {\n"
"      cur.rgb = lerp(cur.rgb, wd.rgb, saturate(fr * wd.w)) + wc.rgb * sp;\n"
"      cur.a = saturate(cur.a + fr * wd.w * 0.5 + sp);\n"
"    }\n"
"  }\n"
"  if (asfloat(misc2.w) != 0 && i.vw > 0) {\n"	/* soft particles: an effect fades over the last metres before the scene behind it -
									 * where it faces the camera (a card); a decal lying on the ground keeps */
"    float sd = asfloat(misc2.w), dB = WD.Load(int3(int2(i.p.xy), 0));\n"
"    float3 sn = cross(sdx, sdy); float sl = length(sn);\n"
"    float face = sl > 1e-12 ? abs(dot(sn / sl, normalize(i.vv))) : 1;\n"
"    float k = dB > 0 ? saturate((dB - i.vv.z) / abs(sd)) : 1;\n"
"    k = lerp(1, k, smoothstep(0.5, 0.8, face));\n"
"    if (sd < 0) cur.rgb *= k; else cur.a *= k;\n"
"    if (we.z > 0.5) cur = float4(lerp(float3(0, 0.6, 0), float3(1, 0, 0), 1 - k), 0.8);\n"	/* soft_debug: soft draws green, red where they fade */
	/* (additive: its colour; else its share) */
"  }\n"
"  if (fog.w > 0.5) cur.rgb = lerp(fog.rgb, cur.rgb, saturate(spe.a));\n"
"  o.c = cur; o.vw = float4(i.vw, 0, 0, cur.a);\n"	/* blended by its alpha when the colour is */
"  return o;\n"
"}\n"
"struct BO { float4 p : SV_Position; float2 t : TEXCOORD0; };\n"
"BO vs_blit(uint id : SV_VertexID) {\n"
"  BO o; float2 t = float2((id << 1) & 2, id & 2);\n"
"  o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.t = t; return o;\n"
"}\n"
"Texture2D B : register(t0); SamplerState BS : register(s0);\n"
"float4 ps_blit(BO i) : SV_Target { return float4(B.Sample(BS, i.t).rgb, 1); }\n"
/* Ambient occlusion and the composite, at the window's size. The view
 * distance of each pixel (0: nothing of the world there) gives its place:
 * x = ndc.x / fx * w, y = ndc.y / fy * w, z = w. */
"cbuffer P : register(b1) {\n"
"  float4 cam;\n"	/* fx, fy, our size / the window's (x, y) */
"  float4 out_size;\n"	/* the window's w, h, 1/w, 1/h */
"  float4 ao_p;\n"	/* radius (metres), strength, on, sharpen */
"  float4 ao_p2;\n"	/* the frame number, -, -, - */
"  float4 sun;\n"	/* towards the sun, in view space; how dark its shadow (0 = none) */
"  float4 sun_p;\n"	/* the longest shadow (m), an occluder's thickness (m), a shadow map (1), its texel */
"  float4 lrow0, lrow1, lrow2;\n"	/* view space to the shadow map's (x, y in -1..1, z in 0..1) */
"  float4 gb_p;\n"
"  float4 lt_amb, lt_sun;\n"	/* MLR's G-buffer on (x) */
"  float4 lk_r0, lk_r1, lk_r2, lk_r3;\n"	/* the look-up sun's baked shadows: view -> world x, z; the map's far corner, 1 / its size; on, the beams' strength (per metre) */
"  float4 frow0, frow1, frow2, far_p;\n"
"  float4 px_p;\n"	/* the far sun map: view space to its; on, where the near map ends (m), the far one's reach (m), its texel */
"};\n"	/* px_p: -, the occlusion's normal from the G-buffer first (y) */
"Texture2D GB : register(t7);\n"
"Texture2D<float> SF : register(t16);\n"
"Texture2D<float> SM : register(t6); SamplerComparisonState SC : register(s1);\n"
/* Sun shadow from the shadow map: the pixel in the map's space, 3x3 taps. */
"float sun_tap(Texture2D<float> T, float3 Q, float4 r0, float4 r1, float4 r2, float tx) {\n"	/* one map: 1 lit, 0 shadowed, -1 outside it */
"  float4 q = float4(Q, 1);\n"
"  float3 l = float3(dot(r0, q), dot(r1, q), dot(r2, q));\n"
"  float2 uv = float2(l.x * 0.5 + 0.5, 0.5 - l.y * 0.5);\n"
"  if (any(uv <= 0) || any(uv >= 1) || l.z >= 1) return -1;\n"
"  float s = 0;\n"
"  [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++)\n"
"    s += T.SampleCmpLevelZero(SC, uv + float2(x, y) * tx, l.z - 0.0015);\n"
"  return s / 9;\n"
"}\n"
"float sun_map(float3 P, float3 N) {\n"
"  float3 Q = P + N * (0.006 * P.z + 0.1) + sun.xyz * (0.4 + 0.008 * P.z);\n"	/* off the surface, towards the sun: the receiver is rebuilt from depth, the casters are exact */
"  float a = P.z < far_p.y ? sun_tap(SM, Q, lrow0, lrow1, lrow2, sun_p.w) : -1;\n"
"  if (far_p.x < 0.5 || P.z < far_p.y * 0.85) return a < 0 ? 1 : a;\n"
"  float tw = 2 * far_p.w / length(frow0.xyz);\n"	/* its texel in metres: the offset for its coarser texels (the slopes shadowed themselves) */
"  float b = sun_tap(SF, Q + N * (2.5 * tw) + sun.xyz * (1.5 * tw), frow0, frow1, frow2, far_p.w);\n"	/* past 85% of the near map: blended into the far one, which fades out at its end */
"  b = b < 0 ? 1 : lerp(b, 1, saturate((P.z - far_p.z * 0.85) / (far_p.z * 0.15)));\n"
"  if (a < 0) return b;\n"
"  return lerp(a, b, saturate((P.z - far_p.y * 0.85) / (far_p.y * 0.15)));\n"
"}\n"
"Texture2DMS<float> DM : register(t4);\n"
"float ps_dres(BO i) : SV_Target { return DM.Load(int2(i.p.xy), 0); }\n"
"float ps_wdist(BO i) : SV_Target { float z = DM.Load(int2(i.p.xy), 0); return z < 0.99999 ? 1.001 / max(1.001 - z, 1e-6) : 0; }\n"
"Texture2D<float> DS : register(t2);\n"
"float depth1(float2 uv) { int2 c = int2(uv * out_size.xy * cam.zw); return DS.Load(int3(c, 0)); }\n"
"float4 ps_glow(VO i) : SV_Target {\n"	/* weapon glow: an additive effect again, into the bloom's bright part (a quarter of the window) -
						 * where nothing of the scene is in front of it; its colour times its texture, this bright */
"  float d = depth1(i.p.xy * 4 * out_size.zw);\n"
"  if (d > 0 && i.vw > d * 1.02 + 0.5) discard;\n"
"  float4 t = T0.Sample(S0, i.t);\n"
"  return float4(t.rgb * t.a * i.d.rgb * i.d.a * lk_r3.z, 1);\n"
"}\n"
"float3 view_at(float2 uv, float w) { float2 n = float2(uv.x * 2 - 1, 1 - uv.y * 2); return float3(n.x / cam.x * w, n.y / cam.y * w, w); }\n"
/* Sun shadow, in screen space: from the pixel towards the sun, is anything
 * on screen in the way? Only what is drawn can cast; surfaces turned from
 * the sun are left to the game's own shading. */
"Texture2D<float> LK : register(t13);\n"
"float baked_sun(float3 P) {\n"	/* the look-up sun's baked shadows at view position P: 0..1 (r11_lookup_grid) */
"  if (lk_r3.x < 0.5) return 1;\n"
"  float4 q = float4(P, 1);\n"
"  return LK.SampleLevel(BS, (lk_r2.xy - float2(dot(lk_r0, q), dot(lk_r1, q))) * lk_r2.zw, 0);\n"
"}\n"
"float sun_vis0(float3 P, float3 N, float2 uv0, float noise) {\n"	/* how much of the sun reaches P: 0..1 */
"  if (sun.w <= 0 || P.z < 3) return 1;\n"
"  float nl = dot(N, sun.xyz);\n"
"  if (nl <= 0.05) return 1;\n"
"  if (sun_p.z > 0.5) return sun_map(P, N);\n"
"  const int S = 24;\n"
"  float len = sun_p.x;\n"
"  [loop] for (int s = 0; s < S; s++) {\n"
"    float t = (s + noise) / S; t = t * t;\n"
"    float3 Q = P + N * (0.02 * P.z) + sun.xyz * (0.3 + t * len);\n"
"    if (Q.z <= 0.5) break;\n"
"    float2 uv = float2(Q.x * cam.x / Q.z * 0.5 + 0.5, 0.5 - Q.y * cam.y / Q.z * 0.5);\n"
"    if (any(uv < 0) || any(uv > 1)) break;\n"
"    float d = depth1(uv);\n"
"    if (d > 0 && d < Q.z - 0.01 * Q.z && Q.z - d < sun_p.y) return 0;\n"
"  }\n"
"  return 1;\n"
"}\n"
"float sun_vis(float3 P, float3 N, float2 uv0, float noise) {\n"	/* and the darker of that and the baked shadows (the map misses what lies beyond it, and terrain) */
"  if (sun.w <= 0 || dot(N, sun.xyz) <= 0.05) return 1;\n"
"  return min(sun_vis0(P, N, uv0, noise), baked_sun(P));\n"
"}\n"
"float ao_at(BO i, float2 pix, float2 npix, out float wo) {\n"	/* the occlusion and sun shadow at i.t (pix: the window's pixel there; npix: where its rotation comes from); wo its distance */
"  wo = depth1(i.t);\n"
"  if (ao_p2.y > 2.5 && ao_p2.y < 4.5 && sun_p.z > 0.5) {\n"	/* ssao_debug=3: each pixel's depth from the sun against the map's (grey = equal, white = in front) */
"    float w0 = depth1(i.t); if (w0 <= 0) return 0;\n"
"    float4 q = float4(view_at(i.t, w0), 1);\n"
"    float3 l = float3(dot(lrow0, q), dot(lrow1, q), dot(lrow2, q));\n"
"    float2 uv = float2(l.x * 0.5 + 0.5, 0.5 - l.y * 0.5);\n"
"    if (any(uv <= 0) || any(uv >= 1)) return 0.1;\n"
"    float m = SM.Load(int3(int2(uv / sun_p.w), 0));\n"
"    return saturate(0.5 + (m - l.z) * 200);\n"
"  }\n"
"  if (ao_p2.y > 1.5 && ao_p2.y < 2.5 && sun_p.z > 0.5) { float m = SM.Load(int3(int2(i.t / sun_p.w), 0)); return m < 1 ? 0.2 + 0.8 * frac(m * 8) : 1; }\n"	/* ssao_debug=2: the map */
"  if (ao_p.z < 0.5 && sun.w <= 0) return 1;\n"
"  float w = wo;\n"
"  if (w <= 0) return 1;\n"
"  float3 P = view_at(i.t, w), N = 0;\n"
"  float2 px = out_size.zw;\n"
"  float kind = 0;\n"	/* the G-buffer's kind (0: not ours) */
"  if (gb_p.x > 0.5) {\n"	/* MLR's own surface here, where it agrees with the game's depth: exact */
"    float4 g = GB.Load(int3(int2(pix), 0));\n"
"    if (g.w > 0 && abs(g.w - w) < 0.03 * w + 0.3) { P = view_at(i.t, g.w); kind = length(g.xyz); N = g.xyz / max(kind, 1e-4); if (N.z > 0) N = -N; }\n"
"  }\n"
"  [branch] if (kind == 0 || px_p.y < 0.5) {\n"	/* none: from the distances about the pixel (the nearer side each way) - four reads the G-buffer saves */
"    float wr = depth1(i.t + float2(px.x, 0)), wl = depth1(i.t - float2(px.x, 0));\n"
"    float wd = depth1(i.t + float2(0, px.y)), wu = depth1(i.t - float2(0, px.y));\n"
"    float3 Pw = view_at(i.t, w);\n"
"    float3 dx = abs(wr - w) < abs(wl - w) ? view_at(i.t + float2(px.x, 0), wr) - Pw : Pw - view_at(i.t - float2(px.x, 0), wl);\n"
"    float3 dy = abs(wd - w) < abs(wu - w) ? view_at(i.t + float2(0, px.y), wd) - Pw : Pw - view_at(i.t - float2(0, px.y), wu);\n"
"    float3 Nd = normalize(cross(dx, dy));\n"
"    if (Nd.z > 0) Nd = -Nd;\n"
"    if (kind == 0) N = Nd;\n"
"  }\n"
"  if (ao_p2.y > 4.5) return sun_vis(P, N, i.t, 0.5);\n"	/* ssao_debug=5: the sun's shadows alone */
"  if (ao_p2.y > 3.5) return saturate(dot(N, sun.xyz));\n"	/* ssao_debug=4: how squarely each surface faces the sun */
"  float noise = frac(52.9829189 * frac(dot(npix, float2(0.06711056, 0.00583715))) + ao_p2.x * 0.618034);\n"
"  float vis = sun_vis(P, N, i.t, noise), shadow = lerp(1 - sun.w, 1, vis);\n"
"  if (kind > 0.5 && kind < 1.5 && lt_amb.w > 0.5 && vis < 1) {\n"	/* a lit object: the shadow takes the sun's light away, as the game's baked shade does */
"    float nl = saturate(dot(N, sun.xyz)), la = dot(lt_amb.rgb, 0.333), ls = dot(lt_sun.rgb, 0.333) * nl;\n"
"    shadow = (la + ls * vis) / max(la + ls, 1e-3);\n"
"  }\n"
"  float R = ao_p.x;\n"
"  float rpx = R * cam.x * 0.5 * out_size.x / w;\n"
"  if (ao_p.z < 0.5 || rpx < 2) return shadow;\n"
"  rpx = min(rpx, 80);\n"
"  float sum = 0; int K = lk_r3.w > 0.5 ? (int)clamp(lk_r3.w, 4, 12) : 12;\n"	/* [d3d11] ssao_taps */
"  [unroll] for (int k = 0; k < 12; k++) { if (k >= K) break;\n"
"    float a = (k + noise) * 2.39996323;\n"
"    float r = sqrt((k + 0.5) / K) * rpx;\n"
"    float2 uv = i.t + float2(cos(a), sin(a)) * r * px;\n"
"    float ws = depth1(uv);\n"
"    if (ws <= 0) continue;\n"
"    float3 v = view_at(uv, ws) - P;\n"
"    float vv = dot(v, v);\n"
"    if (vv > 4 * R * R) continue;\n"
"    sum += max(0, dot(v, N) - 0.01 * w) / (vv + 0.01);\n"
"  }\n"
"  return saturate(1 - ao_p.y * 2.0 * sum / K) * shadow;\n"
"}\n"
"float ps_ao(BO i) : SV_Target { float w; return ao_at(i, i.p.xy, i.p.xy, w); }\n"
"float2 ps_ao_h(BO i) : SV_Target {\n"	/* half size, with its distance: each sample on the centre of the window pixel whose distance it
					 * takes (the 2x2's top left) - at the 2x2's centre, half a pixel off, the ground rebuilt from
					 * depth came out striped (24 December 2026) */
"  float2 pix = floor(i.p.xy) * 2 + 0.5; BO j = i; j.t = pix * out_size.zw;\n"
"  float w; float a = ao_at(j, pix, i.p.xy, w); return float2(a, w);\n"	/* (its rotation from the half-size pixel: from the window's, every second one, it lined up into diagonal hatching) */
"}\n"
/* MLR's drawing constants (b3), here for the post's searchlight beams too. */
"cbuffer MF : register(b3) { float4 mf_fog; float4 mf_fp; float4 mf_amb; float4 mf_sun;\n"	/* fog colour; fog a, b, on; MLR's ambient and sun colours */
"  float4 mf_vp; float4 mf_nl; float4 mf_lp[16]; float4 mf_lc[16]; float4 mf_ld[16];\n"
"  float4 mf_fw0; float4 mf_fw1; float4 mf_fw2;\n"
"  float4 mf_lk0; float4 mf_lk1; float4 mf_lk2; float4 mf_lk3; float4 mf_lk4;\n"
"  float4 mf_sp[16]; float4 mf_spk; float4 mf_spp;\n"
"  float4 mf_up; float4 mf_skyc; float4 mf_gndc;\n"
"  float4 mf_bn; float4 mf_bp[8]; float4 mf_bf[8]; float4 mf_pk; float4 mf_pp; float4 mf_win; };\n"	/* point lights' shadows: their lights' numbers; how many, 1 / a face's size, red, the faces' 1 / tan */
	/* blob shadows: how many; view position, inner radius; 1 / (outer - inner), darkness */	/* sky_ambient: the world's up in view space, on; the ambient's colour facing up and facing down */	/* the searchlights' shadows: view -> each one's map (perspective, 4 rows each); their lights' numbers; how many, 1 / a map's size, red */	/* the look-up sun's baked shadows: view -> world x, z; the map's far corner, 1 / its size; in shadow, on, on the ground, red; -, in the post's sun shadows instead, their strength */	/* view -> world x, z; the ground fog grid's corner, 1 / its size, on */	/* pixel -> view; the lights: view position, inner radius; colour, 1 / (outer - inner); spot axis, cos of the cone (-2 none) */
"Texture2DArray<float> SPM : register(t12);\n"
"int spl_map(int k) {\n"	/* light k's searchlight shadow map, -1 none */
"  [unroll] for (int j = 0; j < 4; j++) if (j < (int)mf_spp.x && (int)mf_spk[j] == k) return j;\n"
"  return -1;\n"
"}\n"
"float4 spl_at(float3 p, int j) {\n"	/* view position p in map j: uv, depth, 1 (0: outside it) */
"  float4 q = float4(p, 1); float w = dot(mf_sp[j * 4 + 3], q); if (w < 1) return 0;\n"
"  float3 c = float3(dot(mf_sp[j * 4], q), dot(mf_sp[j * 4 + 1], q), dot(mf_sp[j * 4 + 2], q)) / w;\n"
"  float2 uv = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);\n"
"  if (any(uv <= 0) || any(uv >= 1) || c.z >= 1) return 0;\n"
"  return float4(uv, c.z, 1);\n"
"}\n"
"Texture2D AO : register(t3); SamplerState LS : register(s0);\n"
"Texture2D BL : register(t5);\n"
"float beam_vis(float3 p, int j) {\n"	/* searchlight map j at view position p, one (filtered) tap */
"  float4 a = spl_at(p, j); if (a.w < 0.5) return 1;\n"
"  return SPM.SampleCmpLevelZero(SC, float3(a.xy, j), a.z);\n"
"}\n"
"float3 beams(float2 uv, float2 px) {\n"	/* [d3d11] beams: light scattered towards the eye along the view ray within each cone (projected, spot), up to the surface */
"  float w = depth1(uv);\n"
"  float3 dir = normalize(view_at(uv, 1));\n"
"  float tmax = w > 0 ? length(view_at(uv, w)) : 2000;\n"
"  float jit = frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))) + ao_p2.x * 0.618034);\n"
"  float3 sum = 0;\n"
"  for (int k = 0; k < (int)mf_nl.x; k++) {\n"
"    if (mf_ld[k].w < -1.5) continue;\n"
"    float range = mf_lp[k].w + 1 / mf_lc[k].w, tc = dot(mf_lp[k].xyz, dir);\n"
"    float t0 = max(0.5, tc - range), t1 = min(tmax, tc + range);\n"
"    if (t1 <= t0) continue;\n"
"    float dt = (t1 - t0) / 32, acc = 0;\n"
"    int sj = spl_map(k);\n"
"    [loop] for (int s = 0; s < 32; s++) {\n"
"      float3 p = dir * (t0 + (s + jit) * dt);\n"
"      float3 l = mf_lp[k].xyz - p; float d = length(l); l /= max(d, 1e-4);\n"
"      float a = saturate(1 - (d - mf_lp[k].w) * mf_lc[k].w) * smoothstep(0, 1, saturate((dot(-l, mf_ld[k].xyz) - mf_ld[k].w) / (1 - mf_ld[k].w)));\n"	/* (soft across the whole cone: its rim had shown as a hard-edged slab seen from inside) */
"      a *= a;\n"	/* (gathered near the lamp) */
"      if (sj >= 0 && a > 0) a *= beam_vis(p, sj);\n"
"      a *= 1.25 / pow(1.16 - 0.8 * dot(l, dir), 1.5);\n"	/* Henyey-Greenstein, g 0.4, 1 seen from the side: brighter looking into the light */
"      acc += a;\n"
"    }\n"
"    sum += mf_lc[k].rgb * acc * dt;\n"
"  }\n"
"  return sum * lk_r3.y;\n"
"}\n"
/* FXAA ([d3d11] fxaa, lt_sun.w): the scene's colour smoothed along its edges as the composite reads it - five
 * reads find an edge by brightness, four more along it (the classic FXAA of Timothy Lottes, its PC console
 * form); the occlusion, shadows and bloom go on top as before. No pass or target of its own: the R5 430's memory
 * is the dear part. */
"float fxl(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
"float3 fxaa(float2 uv) {\n"
"  float2 px = out_size.zw / cam.zw;\n"
"  float3 nw = B.SampleLevel(LS, uv + float2(-0.5, -0.5) * px, 0).rgb, ne = B.SampleLevel(LS, uv + float2(0.5, -0.5) * px, 0).rgb;\n"
"  float3 sw = B.SampleLevel(LS, uv + float2(-0.5, 0.5) * px, 0).rgb, se = B.SampleLevel(LS, uv + float2(0.5, 0.5) * px, 0).rgb;\n"
"  float3 m = B.SampleLevel(LS, uv, 0).rgb;\n"
"  float lnw = fxl(nw), lne = fxl(ne), lsw = fxl(sw), lse = fxl(se), lm = fxl(m);\n"
"  float lo = min(lm, min(min(lnw, lne), min(lsw, lse))), hi = max(lm, max(max(lnw, lne), max(lsw, lse)));\n"
"  if (hi - lo < max(0.0312, hi * 0.125)) return m;\n"	/* no edge here */
"  float2 d = float2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n"
"  float r = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128);\n"
"  d = clamp(d / (min(abs(d.x), abs(d.y)) + r), -8, 8) * px;\n"
"  float3 a = 0.5 * (B.SampleLevel(LS, uv - d / 6, 0).rgb + B.SampleLevel(LS, uv + d / 6, 0).rgb);\n"
"  float3 b = a * 0.5 + 0.25 * (B.SampleLevel(LS, uv - d * 0.5, 0).rgb + B.SampleLevel(LS, uv + d * 0.5, 0).rgb);\n"
"  float lb = fxl(b);\n"
"  return lb < lo || lb > hi ? a : b;\n"
"}\n"
"float4 ps_post(BO i) : SV_Target {\n"
"  float3 c = lt_sun.w > 0.5 && depth1(i.t) > 1.02 ? fxaa(i.t) : B.Sample(LS, i.t).rgb;\n"	/* (not on the HUD - its distance 0, or 1 m: the target
								 * boxes' quads - nor the sky: it had softened the HUD's digits) */
"  if (ao_p.w > 0) {\n"	/* sharpen: the picture minus its blur, a little */
"    float2 o = out_size.zw;\n"
"    float3 n = B.Sample(LS, i.t + float2(o.x, 0)).rgb + B.Sample(LS, i.t - float2(o.x, 0)).rgb\n"
"             + B.Sample(LS, i.t + float2(0, o.y)).rgb + B.Sample(LS, i.t - float2(0, o.y)).rgb;\n"
"    c = saturate(c + (c - n * 0.25) * ao_p.w);\n"
"  }\n"
"  if (ao_p.z > 0.5 || sun.w > 0) {\n"	/* occlusion and sun shadow, blurred across pixels at about the same distance */
"    float w = depth1(i.t), s = 0, n = 0, ao;\n"
"    if (gb_p.y > 0.5) {\n"	/* ao_half: the 3x3 half-size samples about the pixel, each weighed by how near its distance is to the pixel's
					 * (the same reach as the 5x5 below in 9 reads instead of 50) */
"      float2 hp = i.t * gb_p.zw - 0.25;\n"	/* (half-size sample k stands at k + 0.25: its 2x2's top-left pixel, ps_ao_h) */
"      int2 c = int2(floor(hp + 0.5)), hi = int2(gb_p.zw) - 1;\n"
"      float2 a0 = AO.Load(int3(clamp(c, 0, hi), 0)).xy;\n"
"      [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) {\n"
"        float2 a = AO.Load(int3(clamp(c + int2(x, y), 0, hi), 0)).xy;\n"
"        float2 d = abs(float2(c + int2(x, y)) - hp);\n"
"        float k = saturate(1.5 - d.x) * saturate(1.5 - d.y);\n"	/* a tent by where the sample stands: the 2x2 blocks' edges smoothed */
"        k *= (w <= 0 || a.y <= 0) ? (w <= 0 && a.y <= 0 ? 1 : 0) : exp(-abs(a.y - w) / (0.05 * w + 0.01));\n"
"        s += a.x * k; n += k;\n"
"      }\n"
"      ao = n > 1e-3 ? s / n : a0.x;\n"	/* (a pixel unlike all of them - a thin edge: its own sample) */
"    } else {\n"
"      [unroll] for (int y = -2; y <= 2; y++) [unroll] for (int x = -2; x <= 2; x++) {\n"
"        float2 uv = i.t + float2(x, y) * out_size.zw;\n"
"        float ww = depth1(uv);\n"
"        float k = (w <= 0 || ww <= 0) ? (w <= 0 && ww <= 0 ? 1 : 0) : exp(-abs(ww - w) / (0.05 * w + 0.01));\n"
"        s += AO.Load(int3(int2(uv * out_size.xy), 0)) * k; n += k;\n"
"      }\n"
"      ao = n > 0 ? s / n : 1;\n"
"    }\n"
"    if (ao_p2.y > 0) return float4(ao, ao, ao, 1);\n"
"    c *= ao;\n"
"  }\n"
"  if (lk_r3.y > 0) c += beams(i.t, i.p.xy);\n"	/* searchlight beams */
"  if (ao_p2.z > 0) c += BL.Sample(LS, i.t).rgb * ao_p2.z;\n"	/* bloom */
"  return float4(c, 1);\n"
"}\n"
/* Bloom: the bright part at a quarter of the window, blurred twice. */
"float4 ps_bright(BO i) : SV_Target {\n"
"  float2 o = out_size.zw;\n"	/* the window's pixel: four taps cover 4x4 of them */
"  float3 c = (B.Sample(LS, i.t + o * float2(-1, -1)).rgb + B.Sample(LS, i.t + o * float2(1, -1)).rgb\n"
"            + B.Sample(LS, i.t + o * float2(-1, 1)).rgb + B.Sample(LS, i.t + o * float2(1, 1)).rgb) * 0.25;\n"
"  float l = dot(c, float3(0.299, 0.587, 0.114));\n"
"  return float4(c * saturate((l - ao_p2.w) / max(1 - ao_p2.w, 0.01)), 1);\n"
"}\n"
"float4 blur(float2 uv, float2 d) {\n"
"  float3 c = BL.Sample(LS, uv).rgb * 0.2270270;\n"
"  c += (BL.Sample(LS, uv + d * 1.3846154).rgb + BL.Sample(LS, uv - d * 1.3846154).rgb) * 0.3162162;\n"
"  c += (BL.Sample(LS, uv + d * 3.2307692).rgb + BL.Sample(LS, uv - d * 3.2307692).rgb) * 0.0702703;\n"
"  return float4(c, 1);\n"
"}\n"
"float4 ps_blur_h(BO i) : SV_Target { return blur(i.t, float2(out_size.z * 4, 0)); }\n"
"float4 ps_blur_v(BO i) : SV_Target { return blur(i.t, float2(0, out_size.w * 4)); }\n"
/* The shadow map: the frame's opaque triangles again, turned back from the
 * screen into view space (x = ndc.x / fx * w ...) and on into the sun's. */
"cbuffer SH : register(b2) {\n"
"  float4 sh_vp;\n"	/* 2/W, -2/H, fx, fy */
"  float4 sh_r0, sh_r1, sh_r2;\n"	/* view to the map */
"  float4 sh_at;\n"	/* alpha test on, its reference (0..1), -, - */
"};\n"
"struct SO { float4 p : SV_Position; float2 t : TEXCOORD0; };\n"
"SO vs_shadow(VI i) {\n"
"  SO o;\n"
"  float rhw = i.p.w > 1e-9 ? i.p.w : 1e-9;\n"
"  float w = 1.0 / rhw;\n"
"  float2 n = float2((i.p.x + 0.5) * sh_vp.x - 1.0, (i.p.y + 0.5) * sh_vp.y + 1.0);\n"
"  float4 v = float4(n.x / sh_vp.z * w, n.y / sh_vp.w * w, w, 1);\n"
"  o.p = float4(dot(sh_r0, v), dot(sh_r1, v), dot(sh_r2, v), 1);\n"
"  if (i.p.w > 0.9999 || w < 3) o.p = float4(0, 0, -1, 1);\n"	/* the 2D and the cockpit: none */
"  o.t = i.t;\n"
"  return o;\n"
"}\n"
"Texture2D ST : register(t0); SamplerState SS : register(s0);\n"
"void ps_shadow(SO i) { if (sh_at.x > 0.5 && ST.Sample(SS, i.t).a <= sh_at.y) discard; }\n"
/* Debug lines (MLR's shapes, [d3d11] mlr_debug): clip-space points, one colour. */
"float4 vs_dbg(float4 p : POSITION) : SV_Position { return p; }\n"
/* The shadow casters kept on the card (shadow_cache): a vertex in its shape's own space, w its slot; the slot's
 * matrix (6 rows: the near map's, the far map's) takes it into the map. */
"Buffer<float4> SHM : register(t11);\n"
"cbuffer SHK : register(b7) { uint4 shk; };\n"
"float4 vs_shc(float4 p : POSITION) : SV_Position { uint b = (uint)p.w * 6 + shk.x; float4 q = float4(p.xyz, 1);\n"
"  return float4(dot(SHM[b], q), dot(SHM[b + 1], q), dot(SHM[b + 2], q), 1); }\n"
"float4 ps_dbg() : SV_Target { return float4(0.2, 1, 0.2, 1); }\n"
/* MLR's meshes drawn by us ([d3d11] mlr_draw): textured, lit by the sun. */
"struct MV { float4 p : POSITION; float2 t : TEXCOORD0; float3 n : NORMAL; };\n"
"struct MO { float4 p : SV_Position; float2 t : TEXCOORD0; float3 n : NORMAL; float vz : TEXCOORD1; };\n"
"MO vs_mlr(MV i) { MO o; o.p = i.p; o.t = i.t; o.n = i.n; o.vz = i.p.w; return o; }\n"
"Texture2D MT : register(t0); SamplerState MS : register(s0);\n"
"SamplerState MSC : register(s4);\n"	/* clamped: a ground patch's own picture, which ends at its patch (wrapped, its far edge bled in: seams) */
"float3 mlr_vpos(float4 p, float vz) { return float3((p.x * mf_vp.x + mf_vp.y) * vz, (p.y * mf_vp.z + mf_vp.w) * vz, vz); }\n"
"Texture2D<float> FG : register(t15); SamplerState FGS : register(s3);\n"
"float mlr_fog(float4 p, float vz) {\n"	/* the fitted line, plus the game's own fog's difference from it where the ground is (r11_fog_end) */
"  float f = mf_fp.x + mf_fp.y * vz;\n"
"  if (mf_fw2.w > 0.5) { float3 v = mlr_vpos(p, vz);\n"
"    float2 w = float2(dot(v, mf_fw0.xyz) + mf_fw0.w, dot(v, mf_fw1.xyz) + mf_fw1.w);\n"
"    f += FG.SampleLevel(FGS, (w - mf_fw2.xy) * mf_fw2.z, 0); }\n"
"  return saturate(f);\n"
"}\n"
"float mlr_splvis(float3 v, float3 n, float3 l, float d, int j) {\n"	/* how much of searchlight map j's light reaches view position v (l towards it, d away) */
"  float4 a = spl_at(v + (dot(n, l) < 0 ? -n : n) * (0.05 + 0.004 * d) + l * (0.15 + 0.01 * d), j);\n"	/* off the surface, towards the light */
"  if (a.w < 0.5) return 1;\n"
"  float s = 0;\n"
"  [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) s += SPM.SampleCmpLevelZero(SC, float3(a.xy + float2(x, y) * mf_spp.y, j), a.z);\n"
"  return s / 9;\n"
"}\n"
"Texture2DArray<float> PCM : register(t17);\n"
"static const float3 PFX[6] = { float3(0, 0, -1), float3(0, 0, 1), float3(1, 0, 0), float3(1, 0, 0), float3(1, 0, 0), float3(-1, 0, 0) };\n"	/* the cube's faces: their x, y, z (r11_pnt_face) */
"static const float3 PFY[6] = { float3(0, 1, 0), float3(0, 1, 0), float3(0, 0, -1), float3(0, 0, 1), float3(0, 1, 0), float3(0, 1, 0) };\n"
"static const float3 PFZ[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };\n"
"int pnt_map(int k) {\n"	/* light k's cube, -1 none */
"  [unroll] for (int j = 0; j < 4; j++) if (j < (int)mf_pp.x && (int)mf_pk[j] == k) return j;\n"
"  return -1;\n"
"}\n"
"float mlr_cubevis(float3 v, float3 n, float3 l, float d, int k, int j) {\n"	/* how much of point light k (cube j) reaches view position v */
"  float3 r = v + (dot(n, l) < 0 ? -n : n) * (0.05 + 0.008 * d) + l * (0.1 + 0.015 * d) - mf_lp[k].xyz;\n"	/* off the surface, towards the light */
"  float3 a = abs(r);\n"
"  int f = a.x >= a.y && a.x >= a.z ? (r.x > 0 ? 0 : 1) : a.y >= a.z ? (r.y > 0 ? 2 : 3) : (r.z > 0 ? 4 : 5);\n"
"  float w = dot(r, PFZ[f]); if (w < 1) return 1;\n"
"  float o = mf_lp[k].w + 1 / mf_lc[k].w, fa = o / (o - 1), z = fa - fa / w;\n"
"  if (z >= 1) return 1;\n"
"  float2 c = float2(dot(r, PFX[f]), dot(r, PFY[f])) * mf_pp.w / w;\n"
"  float2 uv = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);\n"
"  float s = 0;\n"
"  [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) s += PCM.SampleCmpLevelZero(SC, float3(uv + float2(x, y) * mf_pp.y, j * 6 + f), z);\n"
"  return s / 9;\n"
"}\n"
"float3 mlr_pl(float3 n, float3 v, float two) {\n"	/* the point and projected lights (n normalised) */
"  float3 c = 0;\n"
"  for (int k = 0; k < (int)mf_nl.x; k++) {\n"
"    float3 l = mf_lp[k].xyz - v; float d = length(l); l /= max(d, 1e-4);\n"
"    float a = saturate(1 - (d - mf_lp[k].w) * mf_lc[k].w);\n"
"    if (mf_ld[k].w > -1.5) a *= saturate((dot(-l, mf_ld[k].xyz) - mf_ld[k].w) / (1 - mf_ld[k].w) * 3);\n"
"    int sj = a > 0 ? spl_map(k) : -1;\n"
"    if (sj >= 0) {\n"
"      float sv = mlr_splvis(v, n, l, d, sj); a *= sv;\n"
"      if (mf_spp.z > 0.5) c += float3(2, 0, 0) * (1 - sv);\n"	/* searchlight_shadows=2: its shadows red */
"    }\n"
"    int pj = a > 0 && sj < 0 ? pnt_map(k) : -1;\n"
"    if (pj >= 0) {\n"
"      float pv = mlr_cubevis(v, n, l, d, k, pj); a *= pv;\n"
"      if (mf_pp.z > 0.5) c += float3(0, 0, 2) * (1 - pv) * (dot(n, l) > 0);\n"	/* point_shadows=2: their shadows blue */
"    }\n"
"    c += mf_lc[k].rgb * a * saturate(two > 0.5 ? abs(dot(n, l)) : dot(n, l));\n"
"  }\n"
"  return c;\n"
"}\n"
"float mlr_bmask(float3 v) {\n"	/* on a look-up sun's map, how much of the sun reaches view position v by its baked shadows: 0..1 (r11_lookup_grid) */
"  if (mf_lk3.y < 0.5) return 1;\n"
"  float2 w = float2(dot(v, mf_lk0.xyz) + mf_lk0.w, dot(v, mf_lk1.xyz) + mf_lk1.w);\n"
"  return LK.SampleLevel(MSC, (mf_lk2.xy - w) * mf_lk2.zw, 0);\n"
"}\n"
"float mlr_bsun(float3 v) {\n"
"  return mf_lk4.y > 0.5 ? 1 : mlr_bmask(v);\n"	/* (the post's sun shadows have them when on: both would darken twice) */
"}\n"
"float mlr_baked(float3 v) { return lerp(mf_lk3.x, 1, mlr_bsun(v)); }\n"	/* the sun's share there, as the game lights its objects (its shadow intensity in shadow) */
"float3 mlr_sunlit(float3 n, float b) { n = normalize(n); return saturate(mf_amb.rgb + mf_sun.rgb * b * saturate(dot(n, sun.xyz))); }\n"
"float3 mlr_lit(float3 n, float3 v) {\n"
"  float l2 = dot(n, n);\n"
"  if (l2 > 4) return 1;\n"
"  float two = l2 > 1.15 && l2 < 2.5 ? 1 : 0;\n"	/* (a normal 1.2 long: cut-out foliage, lit from either side - Jungle's palms had dark fronds) */	/* the game's lighting off (a normal 4 times long): white, as it draws it */
"  n = normalize(n);\n"
"  float ns = dot(n, sun.xyz);\n"
"  float3 amb = mf_amb.rgb;\n"
"  if (mf_up.w > 0.5) amb *= lerp(mf_gndc.rgb, mf_skyc.rgb, dot(n, mf_up.xyz) * 0.5 + 0.5);\n"	/* sky_ambient: lit from the sky above, the ground below */
"  float3 c = amb + mf_sun.rgb * mlr_baked(v) * saturate(two > 0.5 ? abs(ns) : ns);\n"
"  return saturate(c + mlr_pl(n, v, two));\n"
"}\n"
"float4 ps_mlr(MO i) : SV_Target {\n"
"  float4 c = MT.Sample(MS, i.t);\n"
"  clip(c.a - 0.3);\n"
"  return float4(c.rgb * mlr_lit(i.n, mlr_vpos(i.p, i.vz)), 1);\n"
"}\n"
/* MLR's opaque meshes into the scene itself ([d3d11] mlr_replace): both targets, fogged as the game's. */

"Texture2D<float> WM : register(t18);\n"
"PO ps_mlr_in(MO i) {\n"
"  PO o;\n"
"  float4 c = MT.Sample(MS, i.t);\n"
"  clip(c.a - 0.3);\n"
"  float3 col = c.rgb * mlr_lit(i.n, mlr_vpos(i.p, i.vz));\n"
"  if (mf_win.w > 0.5) {\n"	/* lit windows: a lit pane of the texture's mask glows warm at night */
"    uint ww, wh; WM.GetDimensions(ww, wh);\n"
"    if (ww > 1) col = lerp(col, mf_win.rgb, WM.SampleLevel(MS, i.t, 0));\n"	/* (filtered: the panes' edges smooth up close) */
"  }\n"
"  if (mf_fp.z > 0.5) col = lerp(mf_fog.rgb, col, mlr_fog(i.p, i.vz));\n"
"  o.c = float4(col, 1); o.vw = float4(i.vz, 0, 0, 1);\n"
"  return o;\n"
"}\n"
/* The ground ([d3d11] ground_detail, ground_light): its map's colour times the grain of the two materials
 * (d3d11\detail) whose colour is nearest, at two sizes, fading with distance; lit so that level ground is its
 * map's colour (the game's own ground is unlit), slopes lighter or darker by the sun. */
"Texture2DArray DT : register(t9); SamplerState MSD : register(s5);\n"	/* (its own sampler: detail_aniso) */
"cbuffer DC : register(b5) { float4 dc_par; float4 dc_up; float4 dc_run; float4 dc_ref[8]; float4 dc_tint; float4 dc_rf[8]; };\n"
	/* strength, fade (m), materials, light level ground to 1; view-space up; metres per u, per v, tile sizes; colours */
"float3 dc_feat(float3 c) { return float3(c.rg / (dot(c, 1) + 0.05) * 6, dot(c, float3(0.3, 0.59, 0.11)) * 1.5); }\n"
"float vhash(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }\n"
"float vnoise(float2 p) { float2 i = floor(p), f = frac(p); f = f * f * (3 - 2 * f);\n"
"  return lerp(lerp(vhash(i), vhash(i + float2(1, 0)), f.x), lerp(vhash(i + float2(0, 1)), vhash(i + float2(1, 1)), f.x), f.y); }\n"
"PO ps_mlr_ground(MO i) {\n"
"  PO o;\n"
"  float4 c = MT.Sample(MSC, i.t);\n"
"  float3 v = mlr_vpos(i.p, i.vz);\n"
"  float3 lit = mlr_lit(i.n, v) * dc_tint.rgb;\n"
"  if (dc_par.w > 0.5) lit = min(dot(mlr_sunlit(i.n, 1), 0.333) / max(dot(mlr_sunlit(dc_up.xyz, 1), 0.333), 0.2), 1.4) * dc_tint.rgb\n"
"                           * (mf_lk3.z > 0.5 ? lerp(1 - mf_lk4.z, 1, mlr_bsun(v)) : 1)\n"	/* the baked shadows as dark as the shadow map's on the ground (sun_strength):
								 * the game's own share (Cantina's 0.02) left the far ground black */
"                           + mlr_pl(normalize(i.n), v, 0) * dc_tint.w;\n"	/* level ground at its map's colour by the sun; the point and projected lights on top
								 * (in the ratio they had cancelled out; the game lights its ground with light maps instead) */
"  float3 base = c.rgb;\n"
"  float fade = saturate(1 - i.vz / dc_par.y) * dc_par.x;\n"
"  if (dc_up.w != 0 && fade > 0 && dc_par.z > 1.5 && (dc_up.w > 0 || i.p.x > out_size.x * cam.z * 0.5)) {\n"	/* ground_sharpen: the map's soft patches (snow and grass, sand and rock) given crisp, ragged edges (< 0: the right half only, to compare) */
"    float3 f = dc_feat(base);\n"
"    int g0 = 0, g1 = 0; float q0 = -1e9, q1 = -1e9;\n"
"    for (int j = 0; j < (int)dc_par.z; j++) {\n"
"      float3 d = f - dc_rf[j].xyz; float s = -dot(d, d);\n"	/* (dc_rf: the materials' dc_feat, made once on the CPU, not per pixel twice over) */
"      if (s > q0) { q1 = q0; g1 = g0; q0 = s; g0 = j; } else if (s > q1) { q1 = s; g1 = j; }\n"
"    }\n"
"    float3 r0 = dc_ref[g0].rgb, r1 = dc_ref[g1].rgb, dr = r0 - r1;\n"
"    float t = saturate(dot(base - r1, dr) / max(dot(dr, dr), 1e-4));\n"	/* where the map's colour lies between the two */
"    float conf = saturate(1.5 - length(base - (r1 + dr * t)) / 0.06);\n"	/* only where the colour lies on the line between the two (Hotplate's red rock does not: it was pushed to other colours) */
"    float2 m = i.t * dc_run.xy;\n"							/* metres */
"    float nz = vnoise(m / 2.2) * 0.65 + vnoise(m / 0.7) * 0.35 - 0.5;\n"	/* ragged edges, about a metre */
"    float ks = abs(dc_up.w) * saturate(fade / max(dc_par.x, 1e-3)) * conf;\n"
"    float e = 0.5 / (1 + 6 * ks);\n"
"    float t2 = smoothstep(0.5 - e, 0.5 + e, t + nz * 0.45 * saturate(ks));\n"
"    base = max(base + dr * (t2 - t) * saturate(ks), 0);\n"
"  }\n"
"  if (fade > 0 && dc_par.z > 0.5) {\n"
"    float3 f = dc_feat(base);\n"
"    int b0 = 0, b1 = 0; float s0 = -1e9, s1 = -1e9;\n"
"    for (int k = 0; k < (int)dc_par.z; k++) {\n"
"      float3 d = f - dc_rf[k].xyz; float s = -dot(d, d);\n"
"      if (s > s0) { s1 = s0; b1 = b0; s0 = s; b0 = k; } else if (s > s1) { s1 = s; b1 = k; }\n"
"    }\n"
"    float a = 1 / (1 + exp((s1 - s0) * 6));\n"	/* the nearer's share: a half when both are as near */
"    float2 m = i.t * dc_run.xy;\n"			/* metres */
"    float3 d0 = DT.Sample(MSD, float3(m / dc_run.z, b0)).rgb + DT.Sample(MSD, float3(m / dc_run.w, b0)).rgb, d1 = d0;\n"
"    [branch] if (a < 0.98) d1 = DT.Sample(MSD, float3(m / dc_run.z, b1)).rgb + DT.Sample(MSD, float3(m / dc_run.w, b1)).rgb;\n"	/* (the second material only where it shows) */
"    float3 d = max(lerp(d1, d0, a) * (255.0 / 256.0), 0.05);\n"	/* stored halved: the two sizes' sum is their mean */
"    base *= exp2(clamp(log2(d), -2, 2) * fade);\n"			/* stronger than 1 without going below 0 */
"  }\n"
"  float3 col = base * lit;\n"
"  for (int b = 0; b < (int)mf_bn.x; b++)\n"	/* blob shadows (r11_blobs): darker by its darkness inside the inner radius, none past the outer */
"    col *= 1 - mf_bf[b].y * saturate(1 - (length(v - mf_bp[b].xyz) - mf_bp[b].w) * mf_bf[b].x);\n"
"  if (mf_lk3.w > 0.5) col = lerp(col, float3(1, 0, 0), 0.7 * (1 - mlr_bmask(v)));\n"	/* lookup_shadows=3: the baked shadows red */
"  if (mf_fp.z > 0.5) col = lerp(mf_fog.rgb, col, mlr_fog(i.p, i.vz));\n"
"  o.c = float4(col, 1); o.vw = float4(i.vz, 0, 0, 1);\n"
"  return o;\n"
"}\n"
/* Water drawn as a mesh ([d3d11] water; Jungle's): ripples from its texture, the sky (the fog's colour) at a
 * glancing view, the sun's glint. */
"PO ps_mlr_water(MO i) {\n"
"  PO o;\n"
"  float4 c = MT.Sample(MS, i.t);\n"
"  float3 v = mlr_vpos(i.p, i.vz), V = normalize(-v);\n"
"  float h = dot(c.rgb, 0.333);\n"
"  float3 N = normalize(normalize(i.n) + float3(ddx(h), 0, ddy(h)) * 6);\n"
"  if (dot(N, V) < 0) N = -N;\n"
"  float fr = 0.02 + 0.98 * pow(1 - saturate(dot(N, V)), 5);\n"
"  float sp = pow(saturate(dot(N, normalize(sun.xyz + V))), 90);\n"
"  float3 col = c.rgb * mlr_lit(i.n, v);\n"
"  col = lerp(col, mf_fog.rgb, saturate(fr * 0.8)) + sp * mf_sun.rgb;\n"
"  if (mf_fp.z > 0.5) col = lerp(mf_fog.rgb, col, saturate(mf_fp.x + mf_fp.y * i.vz));\n"
"  o.c = float4(col, 1); o.vw = float4(i.vz, 0, 0, 1);\n"
"  return o;\n"
"}\n"
/* The G-buffer: the view-space normal and distance, alpha-cut like the colour. */
"float4 ps_gbuf(MO i) : SV_Target { clip(MT.Sample(MS, i.t).a - 0.3);\n"
"  float l2 = dot(i.n, i.n), k = l2 > 4 ? 3 : (l2 > 1.5 ? 2 : 1);\n"	/* the kind: 1 lit object, 2 ground, 3 unlit (the game's lighting off) */
"  return float4(normalize(i.n) * k, i.vz); }\n"
/* Grass ([d3d11] grass, r11grass.c): the ground from above (colour, height), then blades made from nothing. */
"struct GMO { float4 p : SV_Position; float2 t : TEXCOORD0; float h : TEXCOORD1; };\n"
"GMO vs_gmap(MV i) { GMO o; o.p = i.p; o.t = i.t; o.h = i.n.x; return o; }\n"
"float4 ps_gmap(GMO i) : SV_Target { return float4(MT.Sample(MS, i.t).rgb, i.h); }\n"
"float4 ps_gwater(GMO i) : SV_Target { return float4(0, 0, 0, -1e9); }\n"
"cbuffer GR : register(b4) { float4 gr_org; float4 gr_map; float4 gr_c0; float4 gr_c1; float4 gr_c2; float4 gr_cam; float4 gr_proj; float4 gr_par; };\n"
	/* the grid's corner (x, z), cell, cells; the map's centre, 1 / half size, texels; the view's axes; the camera, time; fx, fy, zm, za; height, width, radius, green */
"Texture2D GM : register(t8);\n"
"struct GO { float4 p : SV_Position; float3 c : COLOR0; float3 n : NORMAL; float vz : TEXCOORD1; };\n"
"float gh(uint x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return (x & 0xFFFFFF) / 16777216.0; }\n"
"GO vs_grass(uint id : SV_VertexID) {\n"
"  GO o; o.p = float4(0, 0, -1, 1); o.c = 0; o.n = float3(0, 1, 0); o.vz = 0;\n"
"  uint b = id / 3, k = id % 3, N = (uint)gr_org.w;\n"
"  int gx = (int)floor(gr_org.x / gr_org.z) + (int)(b % N), gz = (int)floor(gr_org.y / gr_org.z) + (int)(b / N);\n"	/* a cell of the world's grid */
"  uint s = ((uint)gx * 73856093u) ^ ((uint)gz * 19349663u);\n"
"  float2 w = (float2(gx, gz) + float2(gh(s), gh(s + 1u))) * gr_org.z;\n"
"  float dist = length(w - gr_cam.xz);\n"
"  if (dist > gr_par.z) return o;\n"
"  float2 m = (w - gr_map.xy) * gr_map.z;\n"
"  if (any(abs(m) >= 0.995)) return o;\n"
"  float4 g = GM.Load(int3(int((m.x * 0.5 + 0.5) * gr_map.w), int((0.5 - m.y * 0.5) * gr_map.w), 0));\n"
"  if (g.a < -1e5 || (gr_c1.w > 0.5 && g.a < gr_c0.w + 0.15)) return o;\n"
"  float green = g.g - max(g.r, g.b);\n"
"  float keep = saturate((green - gr_par.w) * 25) * saturate((green / max(g.g, 0.05) - 0.12) * 10) * saturate((gr_par.z - dist) / (gr_par.z * 0.35));\n"	/* green, and not a pale tint of it */
"  if (gh(s + 2u) >= keep) return o;\n"
"  float yaw = gh(s + 3u) * 6.2832;\n"
"  float2 side = float2(cos(yaw), sin(yaw)) * gr_par.y * (0.6 + 0.6 * gh(s + 4u)) * 0.5 * (1 + dist / 40);\n"
"  float hgt = gr_par.x * (0.6 + 0.8 * gh(s + 5u)) * (1 + dist / 60);\n"
"  float3 P = float3(w.x, g.a, w.y), col = g.rgb * (0.85 + 0.3 * gh(s + 6u));\n"
"  if (k == 0) { P.xz -= side; col *= 0.6; }\n"
"  else if (k == 1) { P.xz += side; col *= 0.6; }\n"
"  else { P.y += hgt; P.xz += float2(sin(gr_cam.w * 1.7 + w.x * 0.21 + w.y * 0.13), cos(gr_cam.w * 1.3 + w.x * 0.17 - w.y * 0.11)) * 0.15 * hgt; col *= 1.2; }\n"
"  float3 d = P - gr_cam.xyz;\n"
"  float3 v = float3(dot(d, gr_c0.xyz), dot(d, gr_c1.xyz), dot(d, gr_c2.xyz));\n"
"  o.p = float4(v.x * gr_proj.x, v.y * gr_proj.y, gr_proj.z * v.z + gr_proj.w, v.z);\n"
"  o.c = col; o.vz = v.z;\n"
"  o.n = float3(gr_c0.y, gr_c1.y, gr_c2.y);\n"	/* the world's up, in view space */
"  return o;\n"
"}\n"
"PO ps_grass(GO i) {\n"
"  PO o;\n"
"  float3 col = i.c * mlr_lit(i.n, mlr_vpos(i.p, i.vz));\n"
"  if (mf_fp.z > 0.5) col = lerp(mf_fog.rgb, col, saturate(mf_fp.x + mf_fp.y * i.vz));\n"
"  o.c = float4(col, 1); o.vw = float4(i.vz, 0, 0, 1);\n"
"  return o;\n"
"}\n"
/* Grass from models ([d3d11] grass_model; d3d11\clutter: the pack's grass clumps): an instance per cell, the
 * green clump where the ground is green, the dry one where it is straw or brown; tinted by the ground. */
"StructuredBuffer<float4> GV : register(t10);\n"	/* per kind, per vertex: pos, u; normal, v; slice */
"Texture2DArray GT : register(t11);\n"
"cbuffer GK : register(b6) { float4 gk_par; float4 gk_tint[2]; };\n"	/* vertices a model, size, dry density, -; the kinds' colours */
"struct GMV { float4 p : SV_Position; float3 uvs : TEXCOORD0; float3 c : COLOR0; float vz : TEXCOORD1; float3 n : NORMAL; };\n"
"GMV vs_gmodel(uint vid : SV_VertexID, uint iid : SV_InstanceID) {\n"
"  GMV o; o.p = float4(0, 0, -1, 1); o.uvs = 0; o.c = 0; o.vz = 0; o.n = float3(0, 1, 0);\n"
"  uint N = (uint)gr_org.w;\n"
"  int gx = (int)floor(gr_org.x / gr_org.z) + (int)(iid % N), gz = (int)floor(gr_org.y / gr_org.z) + (int)(iid / N);\n"
"  uint s = ((uint)gx * 73856093u) ^ ((uint)gz * 19349663u);\n"
"  float2 w = (float2(gx, gz) + float2(gh(s), gh(s + 1u))) * gr_org.z;\n"
"  float dist = length(w - gr_cam.xz);\n"
"  if (dist > gr_par.z) return o;\n"
"  float2 m = (w - gr_map.xy) * gr_map.z;\n"
"  if (any(abs(m) >= 0.995)) return o;\n"
"  float4 g = GM.Load(int3(int((m.x * 0.5 + 0.5) * gr_map.w), int((0.5 - m.y * 0.5) * gr_map.w), 0));\n"
"  if (g.a < -1e5) return o;\n"	/* water (drawn into the map): none in it - and no cut by a level, which a big flat decal could set */
"  float green = g.g - max(g.r, g.b);\n"
"  float far = saturate((gr_par.z - dist) / (gr_par.z * 0.25));\n"
"  float kg = saturate((green - gr_par.w) * 40) * saturate((green / max(g.g, 0.05) - 0.18) * 10);\n"	/* green, not a pale tint of it (nor the faint green of BigCity's grey asphalt) */
"  float hi = max(g.r, max(g.g, g.b)), lo = min(g.r, min(g.g, g.b)), straw = min(g.r, g.g) - g.b;\n"
"  float kd = saturate((straw - 0.12) * 15) * saturate(((hi - lo) / max(hi, 0.05) - 0.45) * 8) * saturate(1 - green * 30) * saturate((0.6 - hi) * 8) * gk_par.z;\n"	/* straw or brown: saturated, not green, not pale */
"  float r = gh(s + 2u);\n"
"  uint kind = r < kg * far ? 0u : (r < (kg + kd) * far ? 1u : 2u);\n"	/* thinned out towards the radius */
"  if (kind > 1u) return o;\n"
"  float4 a = GV[(kind * (uint)gk_par.x + vid) * 3], b = GV[(kind * (uint)gk_par.x + vid) * 3 + 1], c = GV[(kind * (uint)gk_par.x + vid) * 3 + 2];\n"
"  float yaw = gh(s + 3u) * 6.2832, cy = cos(yaw), sy = sin(yaw);\n"
"  float sc = gk_par.y * (0.55 + 0.65 * gh(s + 4u)) * (0.5 + 0.5 * far);\n"	/* and smaller: no edge */
"  float3 lp = a.xyz * sc;\n"
"  float3 P = float3(w.x + cy * lp.x - sy * lp.z, g.a - 0.03 + lp.y, w.y + sy * lp.x + cy * lp.z);\n"
"  P.xz += float2(sin(gr_cam.w * 1.7 + w.x * 0.21 + w.y * 0.13), cos(gr_cam.w * 1.3 + w.x * 0.17 - w.y * 0.11)) * 0.12 * lp.y;\n"	/* sway: the top, not the root */
"  float3 d = P - gr_cam.xyz;\n"
"  float3 v = float3(dot(d, gr_c0.xyz), dot(d, gr_c1.xyz), dot(d, gr_c2.xyz));\n"
"  o.p = float4(v.x * gr_proj.x, v.y * gr_proj.y, gr_proj.z * v.z + gr_proj.w, v.z);\n"
"  o.uvs = float3(a.w, b.w, c.x);\n"
"  o.c = lerp(gk_tint[kind].rgb, g.rgb * 2.2, 0.6) * (0.85 + 0.3 * gh(s + 6u)) * lerp(0.7, 1.1, saturate(lp.y / max(sc, 0.01)));\n"	/* the ground's colour mostly; darker at the root */
"  o.vz = v.z;\n"
"  o.n = float3(gr_c0.y, gr_c1.y, gr_c2.y);\n"
"  return o;\n"
"}\n"
"PO ps_gmodel(GMV i) {\n"
"  PO o;\n"
"  float4 t = GT.Sample(MS, i.uvs);\n"
"  float lod = GT.CalculateLevelOfDetail(MS, i.uvs.xy);\n"
"  clip(t.a * (1 + max(lod, 0) * 0.3) - 0.45);\n"	/* coverage kept as the mips average the blades' alpha away */
"  float3 col = t.rgb * i.c * mlr_lit(i.n, mlr_vpos(i.p, i.vz));\n"
"  if (mf_fp.z > 0.5) col = lerp(mf_fog.rgb, col, saturate(mf_fp.x + mf_fp.y * i.vz));\n"
"  o.c = float4(col, 1); o.vw = float4(i.vz, 0, 0, 1);\n"
"  return o;\n"
"}\n";

typedef HRESULT (WINAPI *D3DCompile_t)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
				       LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

static ID3DBlob *r11_compile_src(const char *src, size_t len, const char *entry, const char *target);
static ID3DBlob *r11_compile(const char *entry, const char *target)
{
	return r11_compile_src(R11_HLSL, sizeof R11_HLSL - 1, entry, target);
}

static ID3DBlob *r11_compile_src(const char *src, size_t len, const char *entry, const char *target)
{
	static D3DCompile_t compile;
	ID3DBlob *code = NULL, *err = NULL;
	HRESULT hr;

	if (!compile) {
		HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
		if (m) compile = (D3DCompile_t)GetProcAddress(m, "D3DCompile");
		if (!compile) { say("d3d11: no d3dcompiler_47.dll"); return NULL; }
	}
	hr = compile(src, len, "r11", NULL, NULL, entry, target,
		     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
	if (FAILED(hr)) {
		say("d3d11: shader %s does not compile (%08lX): %s", entry, (unsigned long)hr,
		    err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
		if (err) ID3D10Blob_Release(err);
		return NULL;
	}
	if (err) ID3D10Blob_Release(err);
	return code;
}

/* ------------------------------------------------ the device */

static void r11_fail(const char *what, HRESULT hr)
{
	say("d3d11: %s failed (%08lX); the main view goes back to DirectDraw", what, (unsigned long)hr);
	R.failed = 1;
	R.active = 0;
}

static IDXGIAdapter1 *r11_adapter(IDXGIFactory1 *f1)
{
	IDXGIFactory6 *f6 = NULL;
	IDXGIAdapter1 *a = NULL;
	char want[16];

	cfg_str("d3d11", "gpu", "high", want, sizeof want);
	if (_stricmp(want, "default") && SUCCEEDED(IDXGIFactory1_QueryInterface(f1, &IID_IDXGIFactory6, (void **)&f6))) {
		DXGI_GPU_PREFERENCE pref = _stricmp(want, "low") ? DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE : DXGI_GPU_PREFERENCE_MINIMUM_POWER;
		IDXGIFactory6_EnumAdapterByGpuPreference(f6, 0, pref, &IID_IDXGIAdapter1, (void **)&a);
		IDXGIFactory6_Release(f6);
	}
	if (!a) IDXGIFactory1_EnumAdapters1(f1, 0, &a);
	return a;
}

static int r11_targets(void)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	HRESULT hr;
	UINT q = 0;

	if (R.rtv) { ID3D11RenderTargetView_Release(R.rtv); R.rtv = NULL; }
	if (R.dsv) { ID3D11DepthStencilView_Release(R.dsv); R.dsv = NULL; }
	if (R.rt) { ID3D11Texture2D_Release(R.rt); R.rt = NULL; }
	if (R.ds_srv) { ID3D11ShaderResourceView_Release(R.ds_srv); R.ds_srv = NULL; }
	if (R.ds) { ID3D11Texture2D_Release(R.ds); R.ds = NULL; }
	if (R.resolved_srv) { ID3D11ShaderResourceView_Release(R.resolved_srv); R.resolved_srv = NULL; }
	if (R.resolved) { ID3D11Texture2D_Release(R.resolved); R.resolved = NULL; }
#define R11_REL(x, T) if (x) { T##_Release(x); x = NULL; }
	R11_REL(R.rtv2, ID3D11RenderTargetView) R11_REL(R.dres_rtv, ID3D11RenderTargetView) R11_REL(R.ao_rtv, ID3D11RenderTargetView)
	R11_REL(R.rt2_srv, ID3D11ShaderResourceView) R11_REL(R.dres_srv, ID3D11ShaderResourceView) R11_REL(R.ao_srv, ID3D11ShaderResourceView)
	R11_REL(R.rt2, ID3D11Texture2D) R11_REL(R.dres, ID3D11Texture2D) R11_REL(R.aot, ID3D11Texture2D)
	R11_REL(R.bla_rtv, ID3D11RenderTargetView) R11_REL(R.blb_rtv, ID3D11RenderTargetView)
	R11_REL(R.bla_srv, ID3D11ShaderResourceView) R11_REL(R.blb_srv, ID3D11ShaderResourceView)
	R11_REL(R.bla, ID3D11Texture2D) R11_REL(R.blb, ID3D11Texture2D)

	while (R.msaa > 1 && (FAILED(ID3D11Device_CheckMultisampleQualityLevels(R.dev, DXGI_FORMAT_B8G8R8A8_UNORM, R.msaa, &q)) || !q))
		R.msaa /= 2;
	memset(&td, 0, sizeof td);
	td.Width = R.rw;
	td.Height = R.rh;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = R.msaa;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.rt);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.rt, NULL, &R.rtv);
	if (FAILED(hr)) { r11_fail("the render target", hr); return 0; }
	td.Format = DXGI_FORMAT_R24G8_TYPELESS;	/* readable too, for the water (else as before) */
	td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	hr = R.msaa > 1 ? ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.ds) : E_FAIL;
	if (SUCCEEDED(hr)) {
		D3D11_DEPTH_STENCIL_VIEW_DESC dv;
		D3D11_SHADER_RESOURCE_VIEW_DESC zv;
		memset(&dv, 0, sizeof dv);
		dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
		hr = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.ds, &dv, &R.dsv);
		memset(&zv, 0, sizeof zv);
		zv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		zv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
		if (SUCCEEDED(hr) && FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.ds, &zv, &R.ds_srv))) R.ds_srv = NULL;
		if (FAILED(hr)) { ID3D11Texture2D_Release(R.ds); R.ds = NULL; }
	}
	if (FAILED(hr)) {
		td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.ds);
		if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.ds, NULL, &R.dsv);
	}
	if (FAILED(hr)) { r11_fail("the depth buffer", hr); return 0; }
	/* The picture, single-sampled at our size, for the step down to the window's. */
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.resolved);
	memset(&sv, 0, sizeof sv);
	sv.Format = td.Format;
	sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	sv.Texture2D.MipLevels = 1;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.resolved, &sv, &R.resolved_srv);
	if (FAILED(hr)) { r11_fail("the resolve texture", hr); return 0; }
	/* view distance: beside the colour (its samples), then a copy of sample 0 */
	td.Format = DXGI_FORMAT_R32_FLOAT;
	td.SampleDesc.Count = R.msaa;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.rt2);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.rt2, NULL, &R.rtv2);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.rt2, NULL, &R.rt2_srv);
	if (SUCCEEDED(hr) && R.msaa > 1) {
		td.SampleDesc.Count = 1;
		hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.dres);
		if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.dres, NULL, &R.dres_rtv);
		if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.dres, NULL, &R.dres_srv);
	}
	if (FAILED(hr)) { r11_fail("the distance target", hr); return 0; }
	/* The occlusion and sun shadow: at the window's size, or ([d3d11] ao_half) at half of it each way, with each
	 * sample's distance beside it for the composite's depth-aware 3x3 - on the pods' R5 430 the full-size pass
	 * and the composite's 5x5 over it were ~12 ms of a frame (24 December 2026). */
	R.ao_half = cfg_int("d3d11", "ao_half", 0) != 0;
	td.Width = R.ao_half ? (R.w + 1) / 2 : R.w;
	td.Height = R.ao_half ? (R.h + 1) / 2 : R.h;
	td.Format = R.ao_half ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R8_UNORM;
	td.SampleDesc.Count = 1;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.aot);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.aot, NULL, &R.ao_rtv);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.aot, NULL, &R.ao_srv);
	if (FAILED(hr)) { r11_fail("the occlusion target", hr); return 0; }
	td.Width = R.w / 4 ? R.w / 4 : 1;
	td.Height = R.h / 4 ? R.h / 4 : 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.bla);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.blb);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.bla, NULL, &R.bla_rtv);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.blb, NULL, &R.blb_rtv);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.bla, NULL, &R.bla_srv);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.blb, NULL, &R.blb_srv);
	if (FAILED(hr)) { r11_fail("the bloom targets", hr); return 0; }
	return 1;
}

/* The swap chain on the main view's window. Made for each mission and let go
 * after it, so that DirectDraw's picture (the menus, Ready) shows there again. */
static int r11_swapchain(void)
{
	IDXGIDevice *xd = NULL;
	IDXGIAdapter *xa = NULL;
	IDXGIFactory2 *f2 = NULL;
	DXGI_SWAP_CHAIN_DESC1 sd;
	HRESULT hr;

	hr = ID3D11Device_QueryInterface(R.dev, &IID_IDXGIDevice, (void **)&xd);
	if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(xd, &xa);
	if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(xa, &IID_IDXGIFactory2, (void **)&f2);
	if (SUCCEEDED(hr)) {
		memset(&sd, 0, sizeof sd);
		sd.Width = R.w;
		sd.Height = R.h;
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		sd.SampleDesc.Count = 1;
		sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount = 2;
		sd.Scaling = DXGI_SCALING_STRETCH;
		sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		hr = IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown *)R.dev, R.hwnd, &sd, NULL, NULL, &R.sc);
		if (SUCCEEDED(hr)) IDXGIFactory2_MakeWindowAssociation(f2, R.hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
	}
	if (f2) IDXGIFactory2_Release(f2);
	if (xa) IDXGIAdapter_Release(xa);
	if (xd) IDXGIDevice_Release(xd);
	if (FAILED(hr)) { r11_fail("the swap chain", hr); return 0; }
	return 1;
}

static void r11_grass_init(void);
static void r11_detail_init(void);
static void r11_ripples_init(void);
static int r11_sun_view(float *out);
static int r11_surf_was_drawn(LPDIRECTDRAWSURFACE7 s);
static const float *r11_view(void);

/* The Direct3D 11 device, and what every drawing on it needs (the main view's and the radar's: shaders,
 * buffers, the blit sampler). Made once, by whichever needs it first - the radar can be drawn before the
 * main view's first mission display (its pre-match 'Mech, 6 December 2026). why: who asked. */
static int r11_core(const char *why)
{
	static const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	IDXGIFactory1 *f1 = NULL;
	IDXGIFactory2 *f2 = NULL;
	IDXGIAdapter1 *a = NULL;
	DXGI_ADAPTER_DESC1 ad;
	D3D11_BUFFER_DESC bd;
	D3D11_INPUT_ELEMENT_DESC ie[4];
	D3D11_SAMPLER_DESC smp;
	ID3DBlob *b;
	HRESULT hr;
	char name[128];

	if (R.core) return 1;
	if (R.failed) return 0;
	hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f1);
	if (FAILED(hr)) { r11_fail("CreateDXGIFactory1", hr); return 0; }
	a = r11_adapter(f1);
	memset(&ad, 0, sizeof ad);
	if (a) IDXGIAdapter1_GetDesc1(a, &ad);
	WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, NULL, NULL);
	hr = D3D11CreateDevice((IDXGIAdapter *)a, a ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL,
			       D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION, &R.dev, NULL, &R.ctx);
	if (FAILED(hr))
		hr = D3D11CreateDevice((IDXGIAdapter *)a, a ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL,
				       D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl + 1, 1, D3D11_SDK_VERSION, &R.dev, NULL, &R.ctx);
	if (FAILED(hr)) { r11_fail("D3D11CreateDevice", hr); goto out; }
	ID3D11DeviceContext_QueryInterface(R.ctx, &IID_ID3D11DeviceContext1, (void **)&R.ctx1);
	say("d3d11: the device on %s (%lu MB), made for the %s", name, (unsigned long)(ad.DedicatedVideoMemory >> 20), why);

	if (!(b = r11_compile("vs_main", "vs_5_0"))) { r11_fail("the vertex shader", E_FAIL); goto out; }
	hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &R.vs);
	memset(ie, 0, sizeof ie);
	ie[0].SemanticName = "POSITION"; ie[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT; ie[0].AlignedByteOffset = 0;
	ie[1].SemanticName = "COLOR"; ie[1].SemanticIndex = 0; ie[1].Format = DXGI_FORMAT_B8G8R8A8_UNORM; ie[1].AlignedByteOffset = 16;
	ie[2].SemanticName = "COLOR"; ie[2].SemanticIndex = 1; ie[2].Format = DXGI_FORMAT_B8G8R8A8_UNORM; ie[2].AlignedByteOffset = 20;
	ie[3].SemanticName = "TEXCOORD"; ie[3].Format = DXGI_FORMAT_R32G32_FLOAT; ie[3].AlignedByteOffset = 24;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(R.dev, ie, 4, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &R.il);
	ID3D10Blob_Release(b);
	if (FAILED(hr)) { r11_fail("the input layout", hr); goto out; }
	if (!(b = r11_compile("ps_main", "ps_5_0"))) { r11_fail("the pixel shader", E_FAIL); goto out; }
	hr = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &R.ps);
	ID3D10Blob_Release(b);
	if (FAILED(hr)) { r11_fail("the pixel shader", hr); goto out; }
	if (!(b = r11_compile("vs_blit", "vs_5_0"))) { r11_fail("the blit shader", E_FAIL); goto out; }
	hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &R.vs_blit);
	ID3D10Blob_Release(b);
	if (!(b = r11_compile("ps_blit", "ps_5_0"))) { r11_fail("the blit shader", E_FAIL); goto out; }
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &R.ps_blit);
	ID3D10Blob_Release(b);
	if (FAILED(hr)) { r11_fail("the blit shader", hr); goto out; }
	{
		static const char *const names[9] = { "ps_ao", "ps_post", "ps_dres", "ps_bright", "ps_blur_h", "ps_blur_v", "ps_wdist", "ps_glow", "ps_ao_h" };
		ID3D11PixelShader **outs[9] = { &R.ps_ao, &R.ps_post, &R.ps_dres, &R.ps_bright, &R.ps_blur_h, &R.ps_blur_v, &R.ps_wdist, &R.ps_glow, &R.ps_ao_h };
		int k;
		for (k = 0; k < 9; k++) {
			if (!(b = r11_compile(names[k], "ps_5_0"))) { r11_fail("a post shader", E_FAIL); goto out; }
			hr = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, outs[k]);
			ID3D10Blob_Release(b);
			if (FAILED(hr)) { r11_fail("a post shader", hr); goto out; }
		}
	}

	memset(&bd, 0, sizeof bd);
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	bd.ByteWidth = R11_VB_BYTES;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	hr = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.vb);
	bd.ByteWidth = R11_IB_BYTES;
	bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.ib);
	bd.ByteWidth = sizeof(struct r11_consts);
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.cb);
	bd.ByteWidth = 336;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.cbp);
	bd.ByteWidth = 80;
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.cbs);
	if (FAILED(hr)) { r11_fail("the buffers", hr); goto out; }
	R.vbpos = R11_VB_BYTES;			/* the first draw starts a fresh buffer */
	R.ibpos = R11_IB_BYTES;

	memset(&smp, 0, sizeof smp);
	smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	smp.MaxLOD = D3D11_FLOAT32_MAX;
	hr = ID3D11Device_CreateSamplerState(R.dev, &smp, &R.blit_sampler);
	if (FAILED(hr)) { r11_fail("the blit sampler", hr); goto out; }
	R.core = 1;
out:
	if (f2) IDXGIFactory2_Release(f2);
	if (a) IDXGIAdapter1_Release(a);
	if (f1) IDXGIFactory1_Release(f1);
	return R.core;
}

/* The main view's own: its window's swap chain, its targets, the sun's shadow map, MLR's drawing. */
static int r11_init(void)
{
	if (!r11_core("main view")) return 0;
	say("d3d11: the main view %lux%lu drawn at %lux%lu, %ux MSAA, %ux anisotropic",
	    (unsigned long)R.w, (unsigned long)R.h, (unsigned long)R.rw, (unsigned long)R.rh, R.msaa, R.aniso);

	if (!r11_swapchain()) goto out;

	if (!r11_targets()) goto out;

	if (R.sun_map) {			/* the shadow map's pieces; without them, the screen-space shadow */
		D3D11_TEXTURE2D_DESC td;
		D3D11_DEPTH_STENCIL_VIEW_DESC dv;
		D3D11_SHADER_RESOURCE_VIEW_DESC sv;
		D3D11_RASTERIZER_DESC rd;
		D3D11_DEPTH_STENCIL_DESC dd;
		D3D11_SAMPLER_DESC cs;
		ID3DBlob *bv = r11_compile("vs_shadow", "vs_5_0"), *bp = r11_compile("ps_shadow", "ps_5_0");
		HRESULT h2 = bv && bp ? S_OK : E_FAIL;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &R.vs_shadow);
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &R.ps_shadow);
		if (bv) ID3D10Blob_Release(bv);
		if (bp) ID3D10Blob_Release(bp);
		memset(&td, 0, sizeof td);
		td.Width = td.Height = R.smap_size;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_TYPELESS;
		td.SampleDesc.Count = 1;
		td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.smap);
		memset(&dv, 0, sizeof dv);
		dv.Format = DXGI_FORMAT_D32_FLOAT;
		dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.smap, &dv, &R.smap_dsv);
		memset(&sv, 0, sizeof sv);
		sv.Format = DXGI_FORMAT_R32_FLOAT;
		sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sv.Texture2D.MipLevels = 1;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.smap, &sv, &R.smap_srv);
		memset(&rd, 0, sizeof rd);
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthBias = 200;
		rd.SlopeScaledDepthBias = 2.0f;
		rd.DepthClipEnable = TRUE;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateRasterizerState(R.dev, &rd, &R.rs_shadow);
		memset(&dd, 0, sizeof dd);
		dd.DepthEnable = TRUE;
		dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		dd.DepthFunc = D3D11_COMPARISON_LESS;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.ds_shadow);
		memset(&cs, 0, sizeof cs);
		cs.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
		cs.AddressU = cs.AddressV = cs.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
		cs.BorderColor[0] = cs.BorderColor[1] = cs.BorderColor[2] = cs.BorderColor[3] = 1.0f;
		cs.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
		cs.MaxLOD = D3D11_FLOAT32_MAX;
		if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateSamplerState(R.dev, &cs, &R.smp_cmp);
		if (FAILED(h2)) { say("d3d11: no shadow map (%08lX) - the screen-space sun shadow instead", (unsigned long)h2); R.sun_map = 0; }
		else say("d3d11: sun shadows from a %ux%u map over %.0f m", R.smap_size, R.smap_size, R.smap_range);
		if (SUCCEEDED(h2) && R.fmap_range > 0) {	/* the far map: as the near one */
			td.Width = td.Height = R.fmap_size;
			h2 = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.fmap);
			if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.fmap, &dv, &R.fmap_dsv);
			if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.fmap, &sv, &R.fmap_srv);
			if (SUCCEEDED(h2)) {
				D3D11_BUFFER_DESC fb;
				memset(&fb, 0, sizeof fb);
				fb.ByteWidth = 600000 * 16; fb.Usage = D3D11_USAGE_DYNAMIC;
				fb.BindFlags = D3D11_BIND_VERTEX_BUFFER; fb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				h2 = ID3D11Device_CreateBuffer(R.dev, &fb, NULL, &R.fmap_vb);
			}
			if (FAILED(h2)) { say("d3d11: no far sun map (%08lX)", (unsigned long)h2); R.fmap_range = 0; R.fmap_srv = NULL; }
			else say("d3d11: far sun shadows from a %ux%u map out to %.0f m", R.fmap_size, R.fmap_size, R.fmap_range);
		}
	}

	if (R.mlr_debug || R.mlr_shadows) {
		D3D11_INPUT_ELEMENT_DESC de;
		D3D11_BUFFER_DESC db;
		ID3DBlob *bv = r11_compile("vs_dbg", "vs_5_0"), *bp = r11_compile("ps_dbg", "ps_5_0");
		HRESULT h3 = bv && bp ? S_OK : E_FAIL;
		memset(&de, 0, sizeof de);
		de.SemanticName = "POSITION";
		de.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		if (SUCCEEDED(h3)) h3 = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &R.vs_dbg);
		if (SUCCEEDED(h3)) h3 = ID3D11Device_CreateInputLayout(R.dev, &de, 1, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), &R.il_dbg);
		if (SUCCEEDED(h3)) h3 = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &R.ps_dbg);
		if (bv) ID3D10Blob_Release(bv);
		if (bp) ID3D10Blob_Release(bp);
		memset(&db, 0, sizeof db);
		db.ByteWidth = 400000 * 16;
		db.Usage = D3D11_USAGE_DYNAMIC;
		db.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		db.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (SUCCEEDED(h3)) h3 = ID3D11Device_CreateBuffer(R.dev, &db, NULL, &R.dbg_vb);
		db.ByteWidth = 600000 * 16;
		if (SUCCEEDED(h3)) h3 = ID3D11Device_CreateBuffer(R.dev, &db, NULL, &R.mlr_vb);
		if (FAILED(h3)) { say("d3d11: no MLR debug lines or shadows (%08lX)", (unsigned long)h3); R.mlr_debug = R.mlr_shadows = 0; }
	}

	if (R.mlr_draw) {
		D3D11_INPUT_ELEMENT_DESC de[3];
		D3D11_BUFFER_DESC db;
		D3D11_TEXTURE2D_DESC td;
		D3D11_SAMPLER_DESC sw;
		D3D11_DEPTH_STENCIL_DESC dd;
		ID3DBlob *bv = r11_compile("vs_mlr", "vs_5_0"), *bp = r11_compile("ps_mlr", "ps_5_0");
		HRESULT h4 = bv && bp ? S_OK : E_FAIL;
		memset(de, 0, sizeof de);
		de[0].SemanticName = "POSITION"; de[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT; de[0].AlignedByteOffset = 0;
		de[1].SemanticName = "TEXCOORD"; de[1].Format = DXGI_FORMAT_R32G32_FLOAT; de[1].AlignedByteOffset = 16;
		de[2].SemanticName = "NORMAL"; de[2].Format = DXGI_FORMAT_R32G32B32_FLOAT; de[2].AlignedByteOffset = 24;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &R.vs_mlr);
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateInputLayout(R.dev, de, 3, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), &R.il_mlr);
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &R.ps_mlr);
		if (bv) ID3D10Blob_Release(bv);
		if (bp) ID3D10Blob_Release(bp);
		memset(&db, 0, sizeof db);
		db.ByteWidth = 300000 * 36;
		db.Usage = D3D11_USAGE_DYNAMIC;
		db.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		db.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateBuffer(R.dev, &db, NULL, &R.mlrd_vb);
		if (SUCCEEDED(h4) && cfg_int("d3d11", "mlr_replace", 0) == 1) {
			db.Usage = D3D11_USAGE_DEFAULT;
			db.CPUAccessFlags = 0;
			if (FAILED(ID3D11Device_CreateBuffer(R.dev, &db, NULL, &R.mlrf_vb))) R.mlrf_vb = NULL;
		}
		memset(&td, 0, sizeof td);
		td.Width = R.w; td.Height = R.h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_D32_FLOAT; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.mlr_ds);
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.mlr_ds, NULL, &R.mlr_dsv);
		memset(&sw, 0, sizeof sw);
		sw.Filter = D3D11_FILTER_ANISOTROPIC; sw.MaxAnisotropy = 8;
		sw.AddressU = sw.AddressV = sw.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		sw.MaxLOD = D3D11_FLOAT32_MAX;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateSamplerState(R.dev, &sw, &R.smp_wrap);
		sw.AddressU = sw.AddressV = sw.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateSamplerState(R.dev, &sw, &R.smp_clamp);
		if (SUCCEEDED(h4)) {	/* The ground's detail: a fine grain, faded with distance - its four samples a pixel through the 8x
					 * anisotropic sampler were ~1.7 ms of the R5 430's GPU at 1920x1080 against 2x (24 December 2026) */
			int k, a = cfg_int("d3d11", "detail_aniso", 8);
			sw.AddressU = sw.AddressV = sw.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			for (k = 0; k < 3; k++) {
				sw.Filter = k ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
				sw.MaxAnisotropy = k ? 2 * k : 1;
				if (FAILED(ID3D11Device_CreateSamplerState(R.dev, &sw, &R.smp_det[k]))) R.smp_det[k] = NULL;
			}
			R.smp_det[3] = R.smp_wrap;
			R.det_smp = a <= 0 ? 0 : a <= 2 ? 1 : a <= 4 ? 2 : 3;
			if (!R.smp_det[R.det_smp]) R.det_smp = 3;
		}
		memset(&dd, 0, sizeof dd);
		dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
		if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.ds_less);
		if (SUCCEEDED(h4)) {
			D3D11_RASTERIZER_DESC rm;
			memset(&rm, 0, sizeof rm);
			rm.FillMode = D3D11_FILL_SOLID;
			rm.CullMode = D3D11_CULL_NONE;
			rm.DepthClipEnable = TRUE;
			if (FAILED(ID3D11Device_CreateRasterizerState(R.dev, &rm, &R.rs_mlr))) R.rs_mlr = NULL;
		}
		if (SUCCEEDED(h4) && R.mlr_gbuffer) {
			ID3DBlob *bg = r11_compile("ps_gbuf", "ps_5_0");
			h4 = bg ? ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bg), ID3D10Blob_GetBufferSize(bg), NULL, &R.ps_gbuf) : E_FAIL;
			if (bg) ID3D10Blob_Release(bg);
			td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.gb);
			if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)R.gb, NULL, &R.gb_rtv);
			if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.gb, NULL, &R.gb_srv);
		}
		if (SUCCEEDED(h4)) {
			D3D11_BUFFER_DESC fb;
			ID3DBlob *bi = r11_compile("ps_mlr_in", "ps_5_0");
			h4 = bi ? ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bi), ID3D10Blob_GetBufferSize(bi), NULL, &R.ps_mlr_in) : E_FAIL;
			if (bi) ID3D10Blob_Release(bi);
			if (SUCCEEDED(h4) && (bi = r11_compile("ps_mlr_water", "ps_5_0"))) {	/* not fatal */
				if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bi), ID3D10Blob_GetBufferSize(bi), NULL, &R.ps_mlr_water))) R.ps_mlr_water = NULL;
				ID3D10Blob_Release(bi);
			}
			memset(&fb, 0, sizeof fb);
			fb.ByteWidth = 96 + 16 * 48 + 48 + 80 + 288 + 48 + 16 + 256 + 32 + 16;
			fb.Usage = D3D11_USAGE_DYNAMIC;
			fb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			fb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			if (SUCCEEDED(h4)) h4 = ID3D11Device_CreateBuffer(R.dev, &fb, NULL, &R.cbf);
			if (SUCCEEDED(h4) && (bi = r11_compile("ps_mlr_ground", "ps_5_0"))) {	/* the ground's own (not fatal) */
				fb.ByteWidth = 16 * 20;
				if (FAILED(ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(bi), ID3D10Blob_GetBufferSize(bi), NULL, &R.ps_mlr_ground))
				    || FAILED(ID3D11Device_CreateBuffer(R.dev, &fb, NULL, &R.cbd))) R.ps_mlr_ground = NULL;
				ID3D10Blob_Release(bi);
				R.ground_light = cfg_int("d3d11", "ground_light", 1);
				R.det_strength = cfg_int("d3d11", "ground_detail", 250) / 100.0f;
				R.det_fade = (float)cfg_int("d3d11", "ground_detail_fade", 250);
				R.det_size = cfg_int("d3d11", "ground_detail_size", 400) / 100.0f;
				R.det_sharpen = cfg_int("d3d11", "ground_sharpen", 0) / 100.0f;
				if (R.det_size < 0.5f) R.det_size = 0.5f;
				if (R.ps_mlr_ground) r11_detail_init();
				if (R.water_on) r11_ripples_init();	/* (the device made: here, not where the settings are read) */
			}
		}
		if (FAILED(h4)) { say("d3d11: no MLR drawing (%08lX)", (unsigned long)h4); R.mlr_draw = R.mlr_gbuffer = R.mlr_replace = 0; }
		else if (R.mlr_replace == 1 && cfg_int("d3d11", "grass", 0)) r11_grass_init();
		else { g_mlr_tscan = (char *)0x10000; g_mlr_tscan_at = GetTickCount(); }	/* find MLR's textures */
	}

	R.active = 1;
	R.main_made = 1;
out:
	return R.active;
}

static void r11r_device_created(void *dev7, LPDIRECTDRAWSURFACE7 rt);
static void r11r_device_gone(void *dev7);
static int r11r_is(void *dev7);
static int r11r_state(void *dev7, int what, DWORD a, DWORD b, const void *p);
static void r11r_draw(D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni);
static void r11r_clear(DWORD n, LPD3DRECT rects, DWORD flags, D3DCOLOR color);

/* A new device of GameOS's: the main view's, if its render target is the
 * main view's back buffer. */
static void r11_device_created(void *dev7, LPDIRECTDRAWSURFACE7 rt)
{
	struct dev *d = NULL;
	int i;

	static int read;
	if (!read) {
		read = 1;
		R.want = cfg_int("d3d11", "enable", 0);
		R.d3d7_draws = cfg_int("d3d11", "d3d7_draws", 1);
	}
	r11r_device_created(dev7, rt);		/* (the radar's, [d3d11] radar) */
	if (!R.want || R.failed) return;
	for (i = 0; i < MAX_DEVS; i++)
		if (g_dev[i].dd && g_dev[i].kind == K_MAIN && (g_dev[i].back == rt || g_dev[i].prim == rt)) d = &g_dev[i];
	if (!d) return;
	if (d->w <= 800 && !cfg_int("d3d11", "menus", 0)) {
		if (R.dev7 == NULL) say("d3d11: main view %lux%lu - the menus stay on DirectDraw", (unsigned long)d->w, (unsigned long)d->h);
		R.dev7 = NULL;
		return;
	}
	R.dev7 = dev7;
	R.d = d;
	memset(R.rs, 0, sizeof R.rs);
	memset(R.tss, 0, sizeof R.tss);
	memset(R.tex, 0, sizeof R.tex);
	/* Direct3D 7's defaults, for the states GameOS never sets */
	R.rs[D3DRENDERSTATE_ZENABLE] = 1;
	R.rs[D3DRENDERSTATE_ZWRITEENABLE] = 1;
	R.rs[D3DRENDERSTATE_ZFUNC] = D3DCMP_LESSEQUAL;
	R.rs[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_ONE;
	R.rs[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_ZERO;
	R.rs[D3DRENDERSTATE_CULLMODE] = D3DCULL_CCW;
	R.rs[D3DRENDERSTATE_SHADEMODE] = D3DSHADE_GOURAUD;
	R.rs[D3DRENDERSTATE_ALPHAFUNC] = D3DCMP_ALWAYS;
	R.rs[D3DRENDERSTATE_FILLMODE] = D3DFILL_SOLID;
	R.rs[D3DRENDERSTATE_TEXTUREFACTOR] = 0xFFFFFFFF;
	for (i = 0; i < 8; i++) {
		R.tss[i][D3DTSS_COLOROP] = i ? D3DTOP_DISABLE : D3DTOP_MODULATE;
		R.tss[i][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
		R.tss[i][D3DTSS_COLORARG2] = D3DTA_CURRENT;
		R.tss[i][D3DTSS_ALPHAOP] = i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
		R.tss[i][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
		R.tss[i][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
		R.tss[i][D3DTSS_ADDRESSU] = R.tss[i][D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
		R.tss[i][D3DTSS_MAGFILTER] = D3DTFG_POINT;
		R.tss[i][D3DTSS_MINFILTER] = D3DTFN_POINT;
		R.tss[i][D3DTSS_MIPFILTER] = D3DTFP_NONE;
	}
	if (R.main_made && (R.w != d->w || R.h != d->h)) {
		say("d3d11: the main view is %lux%lu now; the device was made for %ux%u - staying with it",
		    (unsigned long)d->w, (unsigned long)d->h, R.w, R.h);
		R.dev7 = NULL;
		return;
	}
	if (R.main_made && !R.sc) {
		R.hwnd = d->hwnd;
		if (!r11_swapchain()) return;
	}
	if (!R.main_made) {
		R.w = d->w;
		R.h = d->h;
		R.scale = cfg_int("d3d11", "scale", 1);
		if (R.scale < 1 || R.scale > 4) R.scale = 1;
		R.rw = R.w * R.scale;
		R.rh = R.h * R.scale;
		R.msaa = cfg_int("d3d11", "msaa", 4);
		if (R.msaa < 1) R.msaa = 1;
		R.aniso = cfg_int("d3d11", "anisotropic", 16);
		{
			char v[32];
			R.ssao = cfg_int("d3d11", "ssao", 1);
			cfg_str("d3d11", "ssao_radius", "3.0", v, sizeof v); R.ao_radius = (float)atof(v);
			cfg_str("d3d11", "ssao_strength", "1.5", v, sizeof v); R.ao_strength = (float)atof(v);
			R.ao_taps = cfg_int("d3d11", "ssao_taps", 12);
			if (R.ao_taps < 4) R.ao_taps = 4;
			if (R.ao_taps > 12) R.ao_taps = 12;
			cfg_str("d3d11", "sharpen", "0", v, sizeof v); R.sharpen = (float)atof(v);
			R.fxaa = cfg_int("d3d11", "fxaa", 0);
			cfg_str("d3d11", "bloom", "0.12", v, sizeof v); R.bloom = (float)atof(v);
			cfg_str("d3d11", "bloom_threshold", "0.85", v, sizeof v); R.bloom_thr = (float)atof(v);
			R.sun_on = cfg_int("d3d11", "sun_shadows", 1);
			R.bigwatch = cfg_int("d3d11", "bigwatch", 0);
			R.mlr_unlit = cfg_int("d3d11", "mlr_unlit", 1);
			R.shadow_relight = cfg_int("d3d11", "shadow_relight", 1);
			R.shadowlight_turn = cfg_int("d3d11", "shadowlight_turn", 1);
			R.ground_fog = cfg_int("d3d11", "ground_fog", 1);
			R.layer_bias = cfg_int("d3d11", "layer_bias", 10) / 1000.0f;
			{ char sv[16]; cfg_str("d3d11", "soft_particles", "3", sv, sizeof sv); R.soft = (float)atof(sv); if (R.soft < 0) R.soft = 0; }
			R.lit_win = cfg_int("d3d11", "lit_windows", 0);
			{ char sv[16]; cfg_str("d3d11", "weapon_glow", "1.5", sv, sizeof sv); R.glow = (float)atof(sv); if (R.glow < 0) R.glow = 0; }
			{ char sv[16]; cfg_str("d3d11", "lod_boost", "150", sv, sizeof sv); R.lod_boost = (float)atof(sv); }
			R.twoside = cfg_int("d3d11", "twoside", 1);
			R.cut_shadows = cfg_int("d3d11", "cut_shadows", 0);
			R.ground_tint = cfg_int("d3d11", "ground_tint", 1);
			R.ground_pl = cfg_int("d3d11", "ground_lights", 1);
			R.lookup_shadows = cfg_int("d3d11", "lookup_shadows", 2);
			R.spl_on = cfg_int("d3d11", "searchlight_shadows", 1);
			R.spl_size = cfg_int("d3d11", "searchlight_shadow_size", 2048);
			R.sky_amb = cfg_int("d3d11", "sky_ambient", 0);
			R.beams = cfg_int("d3d11", "beams", 0);
			R.blobs = cfg_int("d3d11", "blob_shadows", 1);
			if (R.spl_size < 256 || R.spl_size > 8192) R.spl_size = 2048;
			R.spl_max = cfg_int("d3d11", "searchlight_shadow_count", 4);
			if (R.spl_max < 1 || R.spl_max > 4) R.spl_max = 4;
			R.pnt_on = cfg_int("d3d11", "point_shadows", 1);
			g_lamps_on = cfg_int("d3d11", "street_lamps", 1);
			g_lamps_inject = cfg_int("d3d11", "street_lamps_draw", 1);
			R.pnt_max = cfg_int("d3d11", "point_shadow_count", 4);
			if (R.pnt_max < 1 || R.pnt_max > 4) R.pnt_max = 4;
			R.pnt_size = cfg_int("d3d11", "point_shadow_size", 512);
			if (R.pnt_size < 128 || R.pnt_size > 2048) R.pnt_size = 512;
			cfg_str("d3d11", "lookup_sun", "1", v, sizeof v); R.lookup_sun = (float)atof(v);
			cfg_str("d3d11", "fog_scale", "1", v, sizeof v); R.fog_scale = (float)atof(v);
			if (!(R.fog_scale >= 0.25f && R.fog_scale <= 10.0f)) R.fog_scale = 1.0f;
			cfg_str("d3d11", "sun_strength", "0.35", v, sizeof v); R.sun_strength = (float)atof(v);
			cfg_str("d3d11", "sun_length", "30", v, sizeof v); R.sun_len = (float)atof(v);
			cfg_str("d3d11", "sun_thickness", "8", v, sizeof v); R.sun_thick = (float)atof(v);
			R.sun_flip = cfg_int("d3d11", "sun_flip_x", 0) ? -1.0f : 1.0f;
			R.sun_flipz = cfg_int("d3d11", "sun_flip_z", 0) ? -1.0f : 1.0f;	/* the camera looks along its +Z (MLR's meshes line up so) */
			cfg_str("d3d11", "sun_method", "screen", v, sizeof v); R.sun_map = !_stricmp(v, "map");
			R.smap_size = cfg_int("d3d11", "sun_map_size", 4096);
			if (R.smap_size < 512 || R.smap_size > 8192) R.smap_size = 4096;
			cfg_str("d3d11", "sun_map_range", "400", v, sizeof v); R.smap_range = (float)atof(v);
			if (R.smap_range < 20) R.smap_range = 400;
			R.fmap_size = cfg_int("d3d11", "sun_far_map_size", 2048);
			if (R.fmap_size < 512 || R.fmap_size > 8192) R.fmap_size = 2048;
			cfg_str("d3d11", "sun_far_range", "1500", v, sizeof v); R.fmap_range = (float)atof(v);
			if (R.fmap_range < R.smap_range * 1.2f) R.fmap_range = 0;
			if (cfg_int("d3d11", "mlr", 0) || cfg_int("d3d11", "mlr_debug", 0)) mlr_install();
			if (cfg_int("d3d11", "mlr_shadows", 0)) mlr_install();
			R.mlr_debug = cfg_int("d3d11", "mlr_debug", 0) && g_mlr_on;
			R.mlr_shadows = cfg_int("d3d11", "mlr_shadows", 0) && g_mlr_on;
			R.shc_on = cfg_int("d3d11", "shadow_cache", 1);
			g_mlr_keep_on = R.mlr_shadows && cfg_int("d3d11", "mlr_keep", 1);
			R.mlr_gbuffer = cfg_int("d3d11", "mlr_gbuffer", 0);
			R.mlr_hide = cfg_int("d3d11", "mlr_hide", 0);
			R.mlr_replace = cfg_int("d3d11", "mlr_replace", 0);
			R.mlr_lights = cfg_int("d3d11", "mlr_lights", 1);
			g_scene_lights_on = cfg_int("d3d11", "scene_lights", 1);
			if (R.mlr_lights && g_scene_lights_on) mlr_lights_install();
			if (cfg_int("d3d11", "lightmap_hook", 1)) mlr_lightmaps_install();
			g_lightmaps_on = cfg_int("d3d11", "game_lightmaps", R.mlr_replace ? 0 : 1);	/* ours light our ground (the game's, on its own coarser ground, showed in slivers) */
			R.water_on = cfg_int("d3d11", "water", 0);
			R.terrain_fine = cfg_int("d3d11", "terrain_fine", 1);
			if (R.water_on) { mlr_install(); mlr_sort_install(); }
			if (R.mlr_replace) { mlr_install(); mlr_tex_install(); R.mlr_draw = g_mlr_on; }
			if (g_mlr_on && cfg_int("d3d11", "vm_cache", 1)) mlr_vm_hooks();	/* (the memory checks' regions kept while the memory map holds) */
			if (R.mlr_hide || R.mlr_replace || cfg_int("d3d11", "mlr_sort", 0)) mlr_sort_install();
			R.mlr_replace = R.mlr_replace && g_mlr_on && g_mlr_sd[0];
			if (cfg_int("d3d11", "mlr_draw", 0) || R.mlr_gbuffer) { mlr_install(); mlr_tex_install(); }
			R.mlr_draw = (cfg_int("d3d11", "mlr_draw", 0) || R.mlr_gbuffer || R.mlr_replace) && g_mlr_on;
			R.mlr_gbuffer = R.mlr_gbuffer && g_mlr_on;
		}
		R.hwnd = d->hwnd;
		if (!r11_init()) return;
	}
	say("d3d11: mirroring device %p (the main view, %lux%lu)", dev7, (unsigned long)d->w, (unsigned long)d->h);
}

static void r11_device_gone(void *dev7)
{
	r11r_device_gone(dev7);
	if (dev7 && dev7 == R.dev7) {
		say("d3d11: device %p released; the window back to DirectDraw", dev7);
		R.dev7 = NULL;
		R.sun_obj = NULL;
		R.sun_scanning = 0;
		if (R.sc) {
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
			ID3D11DeviceContext_Flush(R.ctx);
			IDXGISwapChain1_Release(R.sc);
			R.sc = NULL;
		}
	}
}

static int r11_mine(void *dev7)
{
	return R.active && dev7 && dev7 == R.dev7;
}

/* ------------------------------------------------ textures */

static int r11_shift(DWORD m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int r11_bits(DWORD m) { int b = 0; while (m) { b += m & 1; m >>= 1; } return b; }

static int gt_atlas_hd(struct r11_tex *t, const uint32_t *px);	/* (gditext.c) */
static void fb_clear(void *dev7, DWORD flags, D3DCOLOR color);	/* (r11flip.c: the radar's 'Mech flipbook) */
static int fb_draw(void *dev7, D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni);
static void fb_unlocked(void *s, LPRECT r);
static int fb_sheet_for(struct r11_tex *t);

/* The textures by surface: an open-addressed index into R.tx (entry + 1; 0 empty). A walk of the whole list per
 * lookup was 10% of the game thread on BigCity with every setting at its highest (11 Dec 2026). Entries are
 * added as R.tx grows; a slot reused for another surface (the list full) or a shorter list means it is built
 * again. A hit is the entry whose surface it is - a stale index slot is passed over. */
#define R11_TXH 16384
static unsigned short g_txh[R11_TXH];
static int g_txh_n = -1;		/* the entries indexed (R.ntx when built); -1: build it again */

static unsigned r11_txh_slot(const void *s)
{
	return (unsigned)(((ULONG_PTR)s >> 3) * 2654435761u) >> 18;	/* (14 bits) */
}

static void r11_txh_put(int i)
{
	unsigned h = r11_txh_slot(R.tx[i].s);
	while (g_txh[h]) h = (h + 1) & (R11_TXH - 1);
	g_txh[h] = (unsigned short)(i + 1);
}

static struct r11_tex *r11_find(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h;
	int i;
	if (g_txh_n != R.ntx) {			/* (built again: a slot reused, or the list not as indexed) */
		memset(g_txh, 0, sizeof g_txh);
		for (i = 0; i < R.ntx; i++) r11_txh_put(i);
		g_txh_n = R.ntx;
	}
	for (h = r11_txh_slot(s); g_txh[h]; h = (h + 1) & (R11_TXH - 1)) {
		i = g_txh[h] - 1;
		if (i < R.ntx && R.tx[i].s == s) return &R.tx[i];
	}
	return NULL;
}

/* A surface the game wrote: whatever texture it is a level of has changed. (Whenever the device is up -
 * the radar's pre-match readout is redrawn before the main view has its own: stale copies of it, half
 * drawn, showed dark boxes behind its text.) */
static void r11_surface_written(void *s)
{
	int i, k;
	if (!R.core) return;
	for (i = 0; i < R.ntx; i++)
		for (k = 0; k < R.tx[i].nlv; k++)
			if (R.tx[i].lv[k] == s) { R.tx[i].gen++; return; }
}

/* IDirectDrawSurface7 Blt (5), BltFast (7), Unlock (32): a texture written. */
typedef HRESULT (WINAPI *R11Blt_t)(void *, LPRECT, LPDIRECTDRAWSURFACE7, LPRECT, DWORD, LPDDBLTFX);
typedef HRESULT (WINAPI *R11BltFast_t)(void *, DWORD, DWORD, LPDIRECTDRAWSURFACE7, LPRECT, DWORD);
typedef HRESULT (WINAPI *R11Unlock_t)(void *, LPRECT);
typedef HRESULT (WINAPI *R11ReleaseDC_t)(void *, HDC);
static struct vtpatch g_r11sf[8];
static int g_nr11sf;

static void r11r_blit(void *dst, LPRECT dr, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD f, LPDDBLTFX fx, int fast);

static HRESULT WINAPI r11_Blt(void *s, LPRECT dr, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD f, LPDDBLTFX fx)
{
	HRESULT hr = ((R11Blt_t)orig_in(g_r11sf, g_nr11sf, s, 5))(s, dr, src, sr, f, fx);
	r11_surface_written(s);
	if (SUCCEEDED(hr)) r11r_blit(s, dr, src, sr, f, fx, 0);	/* (into the radar's: ours too) */
	return hr;
}

static HRESULT WINAPI r11_BltFast(void *s, DWORD x, DWORD y, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD f)
{
	HRESULT hr = ((R11BltFast_t)orig_in(g_r11sf, g_nr11sf, s, 7))(s, x, y, src, sr, f);
	r11_surface_written(s);
	if (SUCCEEDED(hr) && src) {
		RECT d, r;
		if (sr) r = *sr;
		else {
			DDSURFACEDESC2 sd;
			memset(&sd, 0, sizeof sd); sd.dwSize = sizeof sd;
			if (FAILED(IDirectDrawSurface7_GetSurfaceDesc(src, &sd))) return hr;
			SetRect(&r, 0, 0, sd.dwWidth, sd.dwHeight);
		}
		SetRect(&d, x, y, x + r.right - r.left, y + r.bottom - r.top);
		r11r_blit(s, &d, src, &r, f, NULL, 1);
	}
	return hr;
}

static HRESULT WINAPI r11_Unlock(void *s, LPRECT r)
{
	HRESULT hr = ((R11Unlock_t)orig_in(g_r11sf, g_nr11sf, s, 32))(s, r);
	r11_surface_written(s);
	fb_unlocked(s, r);		/* (a flipbook frame read back) */
	return hr;
}

/* ReleaseDC (26): GDI drawing on a surface done - the radar's aerial map is BitBlt from hsh\<map>.bmp into its panel
 * picture this way, once a mission (GUIRadarManager::vf00 -> 0x41FE40): without this the D3D11 radar kept the copy
 * made before it, and its MAP square stayed black (9 Dec 2026). */
static HRESULT WINAPI r11_ReleaseDC(void *s, HDC dc)
{
	HRESULT hr = ((R11ReleaseDC_t)orig_in(g_r11sf, g_nr11sf, s, 26))(s, dc);
	static int told;
	r11_surface_written(s);
	if (told < 8 && R.core) {
		DDSURFACEDESC2 sd;
		told++;
		memset(&sd, 0, sizeof sd); sd.dwSize = sizeof sd;
		IDirectDrawSurface7_GetSurfaceDesc((LPDIRECTDRAWSURFACE7)s, &sd);
		say("d3d11: GDI drew on surface %p (%lux%lu)%s", s, sd.dwWidth, sd.dwHeight, r11_find(s) ? ", a texture we hold: read again" : "");
	}
	return hr;
}

static void r11_hook_surface(void *s)
{
	static const int slots[] = { 5, 7, 26, 32 };
	static void *const fns[] = { r11_Blt, r11_BltFast, r11_ReleaseDC, r11_Unlock };
	hook_vtable(g_r11sf, &g_nr11sf, s, 4, slots, fns, "IDirectDrawSurface7 (textures)");
}

static void r11_tex_free(struct r11_tex *t)
{
	if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
	if (t->t) ID3D11Texture2D_Release(t->t);
	if (t->wsrv) ID3D11ShaderResourceView_Release(t->wsrv);
	if (t->wt) ID3D11Texture2D_Release(t->wt);
	t->srv = NULL;
	t->t = NULL;
	t->wsrv = NULL;
	t->wt = NULL;
}

/* Lit windows ([d3d11] lit_windows, 0 off): a texture's window panes - 4-connected regions of dark, blue-grey
 * texels (BigCity's facades: navy squares on grey), 6 to 1/16 of the texture - each lit or not (about a third, by
 * a hash), as an R8 mask beside it; the MLR meshes' shader lights the lit panes warm at night. Only for textures
 * with at least 6 panes that are not mostly pane (water, the sky). */
static void r11_tex_windows(struct r11_tex *t, const uint32_t *px)
{
	DWORD w = t->w, h = t->h, i, n = 0;
	BYTE *win, *m;
	int *st, panes = 0, lit = 0;
	D3D11_TEXTURE2D_DESC td;
	D3D11_SUBRESOURCE_DATA sd;
	if (!R.lit_win || w < 64 || h < 64 || w > 1024 || h > 1024 || t->rendered || t->cut) return;
	if (!(win = calloc(w * h, 1)) || !(m = calloc(w * h, 1)) || !(st = malloc(w * h * sizeof *st))) { free(win); return; }
	for (i = 0; i < w * h; i++) {
		int r = (px[i] >> 16) & 255, g = (px[i] >> 8) & 255, b = px[i] & 255, lum = (r * 3 + g * 6 + b) / 10;
		{ int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
		  if ((lum < 60 && b >= r + 20 && b >= g + 8) || (mx < 34 && mx - mn < 14)) { win[i] = 1; n++; } }	/* blue panes; or near-black, grey ones */
	}
	if (n * 3 < w * h) {
		for (i = 0; i < w * h; i++) {
			int sp = 0, area = 0;
			DWORD j;
			unsigned hsh;
			int x0 = (int)w, x1 = -1, y0 = (int)h, y1 = -1;
			if (win[i] != 1) continue;
			st[sp++] = (int)i; win[i] = 2;
			while (sp) {			/* the pane: flood fill (and its box) */
				int q = st[--sp], x = q % (int)w, y = q / (int)w;
				area++;
				if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
				m[q] = 1;
				if (x > 0 && win[q - 1] == 1) { win[q - 1] = 2; st[sp++] = q - 1; }
				if (x + 1 < (int)w && win[q + 1] == 1) { win[q + 1] = 2; st[sp++] = q + 1; }
				if (y > 0 && win[q - w] == 1) { win[q - w] = 2; st[sp++] = q - w; }
				if (y + 1 < (int)h && win[q + w] == 1) { win[q + w] = 2; st[sp++] = q + w; }
			}
			hsh = (unsigned)i * 2654435761u ^ (unsigned)(ULONG_PTR)t->s;
			hsh ^= hsh >> 15; hsh *= 2246822519u; hsh ^= hsh >> 13;
			{	/* its size from the fill; lit or not: the fill's texels (marked 1) relabelled - found again from i on */
				int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
				int on = area >= 6 && (DWORD)area <= w * h / 64 && bw <= 3 * bh && bh <= 3 * bw	/* a window's shape: not a ribbon or a strip */
				    && y1 < (int)h - 1 - (int)h / 32, li = on && (hsh % 100) < 35;	/* and not at the texture's foot: a doorway */
				BYTE v = on ? (li ? 255 : 2) : 3;
				int left = area;
				for (j = i; j < w * h && left; j++) if (m[j] == 1) { m[j] = v; left--; }
				if (li && (x1 - x0 + 1) * (y1 - y0 + 1) <= area * 2) {	/* a lit pane: its whole box (texels within it that missed the colour test, its ragged edge) */
					int yy, xx;
					for (yy = y0; yy <= y1; yy++) for (xx = x0; xx <= x1; xx++) m[yy * w + xx] = 255;
				}
				panes += on; lit += li;
			}
		}
	}
	for (i = 0; i < w * h; i++) m[i] = m[i] == 255 ? 255 : 0;
	free(win); free(st);
	if (panes < 6) { free(m); return; }
	memset(&td, 0, sizeof td);
	td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8_UNORM; td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	sd.pSysMem = m; sd.SysMemPitch = w; sd.SysMemSlicePitch = 0;
	if (SUCCEEDED(ID3D11Device_CreateTexture2D(R.dev, &td, &sd, &t->wt)))
		ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->wt, NULL, &t->wsrv);
	free(m);
	if (R.win_tex++ < 4) say("d3d11: lit windows: a %lux%lu texture, %d panes, %d lit (%s)", (unsigned long)w, (unsigned long)h, panes, lit, t->name);
}

#include "r11tex.c"

/* Read one level of a texture into 0xAARRGGBB. */
static int r11_read_level(LPDIRECTDRAWSURFACE7 s, uint32_t *out, DWORD w, DWORD h, struct r11_tex *t)
{
	DDSURFACEDESC2 sd;
	DWORD x, y;
	int rs = r11_shift(t->rm), gs = r11_shift(t->gm), bs = r11_shift(t->bm), as = r11_shift(t->am);
	int rb = r11_bits(t->rm), gb = r11_bits(t->gm), bb = r11_bits(t->bm), ab = r11_bits(t->am);

	memset(&sd, 0, sizeof sd);
	sd.dwSize = sizeof sd;
	if (FAILED(IDirectDrawSurface7_Lock(s, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY | DDLOCK_NOSYSLOCK, NULL))) return 0;
	for (y = 0; y < h && y < sd.dwHeight; y++) {
		const uint8_t *row = (const uint8_t *)sd.lpSurface + y * sd.lPitch;
		uint32_t *o = out + y * w;
		for (x = 0; x < w && x < sd.dwWidth; x++) {
			DWORD p = t->bits == 32 ? ((const uint32_t *)row)[x] : t->bits == 16 ? ((const uint16_t *)row)[x] : row[x];
			DWORD r = rb ? ((p & t->rm) >> rs) * 255 / ((1u << rb) - 1) : 0;
			DWORD g = gb ? ((p & t->gm) >> gs) * 255 / ((1u << gb) - 1) : 0;
			DWORD b = bb ? ((p & t->bm) >> bs) * 255 / ((1u << bb) - 1) : 0;
			DWORD a = ab ? ((p & t->am) >> as) * 255 / ((1u << ab) - 1) : 255;
			if (t->ckey && (t->bits == 16 ? (p & 0xFFFF) == (t->ckval & 0xFFFF) : p == t->ckval)) { o[x] = 0; continue; }
			o[x] = a << 24 | r << 16 | g << 8 | b;
		}
	}
	if (s == t->s && w && h) {			/* the average colour, on a sparse grid */
		double sr = 0, sg = 0, sb = 0;
		DWORD n = 0, holes = 0, sx = w > 16 ? w / 16 : 1, sy = h > 16 ? h / 16 : 1;
		for (y = 0; y < h; y += sy)
			for (x = 0; x < w; x += sx) {
				uint32_t c = out[y * w + x];
				sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255; n++;
				if ((c >> 24) < 128) holes++;
			}
		t->mean[0] = (float)(sr / n / 255); t->mean[1] = (float)(sg / n / 255); t->mean[2] = (float)(sb / n / 255);
		t->cut = holes * 50 > n;		/* (more than 2% see-through) */
	}
	if (g_nr11sf) ((R11Unlock_t)orig_in(g_r11sf, g_nr11sf, s, 32))(s, NULL);
	else IDirectDrawSurface7_Unlock(s, NULL);
	return 1;
}

static struct r11_tex *r11_texture(LPDIRECTDRAWSURFACE7 s)
{
	struct r11_tex *t = r11_find(s);
	DDSURFACEDESC2 sd;
	D3D11_TEXTURE2D_DESC td;
	D3D11_SUBRESOURCE_DATA init[R11_LEVELS];
	uint32_t *px[R11_LEVELS];
	DDSCAPS2 caps;
	HRESULT hr;
	int k, ok = 1;

	memset(&sd, 0, sizeof sd);
	sd.dwSize = sizeof sd;
	if (FAILED(IDirectDrawSurface7_GetSurfaceDesc(s, &sd))) return NULL;
	if (t && (t->w != sd.dwWidth || t->h != sd.dwHeight || t->rm != sd.ddpfPixelFormat.dwRBitMask ||
		  t->am != sd.ddpfPixelFormat.dwRGBAlphaBitMask)) {
		r11_tex_free(t);		/* another texture at a freed one's address */
		t->nlv = 0;
	}
	if (!t) {
		if (R.ntx == R11_TEXES) {		/* full: forget the longest unused */
			int i, old = 0;
			for (i = 1; i < R.ntx; i++)
				if (R.tx[i].used < R.tx[old].used) old = i;
			r11_tex_free(&R.tx[old]);
			t = &R.tx[old];
			g_txh_n = -1;			/* (another surface in that slot: the index built again) */
		} else t = &R.tx[R.ntx++];
		memset(t, 0, sizeof *t);
		t->s = s;
		t->gen = 1;
		if (g_txh_n >= 0 && g_txh_n == R.ntx - 1 && t == &R.tx[R.ntx - 1]) { r11_txh_put(R.ntx - 1); g_txh_n = R.ntx; }
	}
	t->used = R.frame;
	if (t->srv && t->gen == t->upgen && (!t->rendered || t->upframe == R.frame)) return t;
	if (!t->nlv) {
		LPDIRECTDRAWSURFACE7 cur = s, next;
		t->w = sd.dwWidth;
		t->h = sd.dwHeight;
		t->bits = sd.ddpfPixelFormat.dwRGBBitCount;
		t->rm = sd.ddpfPixelFormat.dwRBitMask;
		t->gm = sd.ddpfPixelFormat.dwGBitMask;
		t->bm = sd.ddpfPixelFormat.dwBBitMask;
		t->am = (sd.ddpfPixelFormat.dwFlags & DDPF_ALPHAPIXELS) ? sd.ddpfPixelFormat.dwRGBAlphaBitMask : 0;
		t->rendered = (sd.ddsCaps.dwCaps & DDSCAPS_3DDEVICE) != 0;
		{	/* Direct3D 7's colour keying: the radar's text glyphs sit on black, keyed out (ours drew
			 * them as black boxes, 6 December 2026) */
			DDCOLORKEY ck;
			t->ckey = SUCCEEDED(IDirectDrawSurface7_GetColorKey(s, DDCKEY_SRCBLT, &ck));
			t->ckval = t->ckey ? ck.dwColorSpaceLowValue : 0;
		}
		t->lv[t->nlv++] = s;
		r11_hook_surface(s);
		memset(&caps, 0, sizeof caps);
		caps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP;
		while (t->nlv < R11_LEVELS && SUCCEEDED(IDirectDrawSurface7_GetAttachedSurface(cur, &caps, &next)) && next) {
			t->lv[t->nlv++] = next;
			IDirectDrawSurface7_Release(next);	/* the chain holds it; we only name it */
			cur = next;
		}
		if (sd.ddpfPixelFormat.dwFlags & DDPF_FOURCC) {
			if (R.texfail++ < 10) say("d3d11: texture %p is %.4s - not read", (void *)s, (char *)&sd.ddpfPixelFormat.dwFourCC);
			return NULL;
		}
	}
	if (t->nlv > 1) {	/* the mip levels found again from the surface itself: GameOS destroys textures whatever their count
			 * and may make another of the same size at the same address - the levels kept were the old one's,
			 * destroyed (a Lock on one faulted, BigCity at every setting's highest, 11 Dec 2026) */
		LPDIRECTDRAWSURFACE7 cur = s, next;
		DDSCAPS2 c2;
		memset(&c2, 0, sizeof c2);
		c2.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP;
		t->lv[0] = s;
		t->nlv = 1;
		while (t->nlv < R11_LEVELS && SUCCEEDED(IDirectDrawSurface7_GetAttachedSurface(cur, &c2, &next)) && next) {
			t->lv[t->nlv++] = next;
			IDirectDrawSurface7_Release(next);
			cur = next;
		}
	}
	for (k = 0; k < t->nlv; k++) {
		DWORD w = t->w >> k ? t->w >> k : 1, h = t->h >> k ? t->h >> k : 1;
		px[k] = malloc((size_t)w * h * 4);
		if (!px[k] || !r11_read_level(t->lv[k], px[k], w, h, t)) { ok = 0; if (px[k]) free(px[k]); t->nlv = k; break; }
		init[k].pSysMem = px[k];
		init[k].SysMemPitch = w * 4;
		init[k].SysMemSlicePitch = 0;
	}
	if (ok && t->nlv && !t->rendered && fb_sheet_for(t)) {	/* the radar's 'Mech flipbook: ours (r11flip.c) */
		ok = 2;
		t->hd = 1;
	} else if (ok && t->nlv && !t->rendered && t->am && gt_atlas_hd(t, px[0])) {	/* a glyph atlas (read again whenever the game writes it): drawn sharper (gditext.c) */
		ok = 2;
		t->hd = 1;
	} else if (ok && t->nlv && !t->rendered && t->gen == 1) {	/* named by what it holds (not ones the game rewrites, like the HUD's text) */
		char name[48];
		r11_tex_name(name, sizeof name, px[0], t->w, t->h);
		snprintf(t->name, sizeof t->name, "%s", name);
		r11_tex_dump(name, px[0], t->w, t->h);
		if (r11_tex_replace(t, name)) ok = 2;
		t->hd = ok == 2;
	}
	if (ok == 2) {
		if (!t->wsrv && t->nlv && !t->rendered) r11_tex_windows(t, px[0]);	/* (a picture drawn instead - the HD pack's: the panes from the game's own texels) */
		t->upgen = t->gen;
		t->upframe = R.frame;
		R.uploads++;
	} else if (ok && t->nlv) {
		r11_tex_free(t);
		memset(&td, 0, sizeof td);
		td.Width = t->w;
		td.Height = t->h;
		td.MipLevels = t->nlv;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		hr = ID3D11Device_CreateTexture2D(R.dev, &td, init, &t->t);
		if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)t->t, NULL, &t->srv);
		if (FAILED(hr) && R.texfail++ < 10) say("d3d11: texture %lux%lu not made (%08lX)", (unsigned long)t->w, (unsigned long)t->h, (unsigned long)hr);
		else if (!t->wsrv) r11_tex_windows(t, px[0]);
		t->upgen = t->gen;
		t->upframe = R.frame;
		R.uploads++;
	} else if (R.texfail++ < 10) say("d3d11: texture %p could not be read", (void *)s);
	for (k = 0; k < t->nlv; k++) free(px[k]);
	return t->srv ? t : NULL;
}

/* ------------------------------------------------ state objects */

static ID3D11BlendState *r11_blend(void)
{
	DWORD on = R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] != 0, src = R.rs[D3DRENDERSTATE_SRCBLEND], dst = R.rs[D3DRENDERSTATE_DESTBLEND];
	DWORD zw = R.rs[D3DRENDERSTATE_ZENABLE] && R.rs[D3DRENDERSTATE_ZWRITEENABLE];
	DWORD key = on << 16 | src << 8 | dst;
	D3D11_BLEND_DESC bd;
	int i;

	if (!on) key = 0;
	key |= zw << 20;
	for (i = 0; i < R.nblend; i++)
		if (R.blend[i].key == key) return R.blend[i].o;
	if (R.nblend == 64) return R.blend[0].o;
	memset(&bd, 0, sizeof bd);
	bd.RenderTarget[0].BlendEnable = on;
	if (src == D3DBLEND_BOTHSRCALPHA) { src = D3DBLEND_SRCALPHA; dst = D3DBLEND_INVSRCALPHA; }
	if (src == D3DBLEND_BOTHINVSRCALPHA) { src = D3DBLEND_INVSRCALPHA; dst = D3DBLEND_SRCALPHA; }
	if (src < 1 || src > 11) src = D3DBLEND_ONE;
	if (dst < 1 || dst > 11) dst = D3DBLEND_ZERO;
	bd.RenderTarget[0].SrcBlend = (D3D11_BLEND)src;		/* D3DBLEND and D3D11_BLEND share 1..11 */
	bd.RenderTarget[0].DestBlend = (D3D11_BLEND)dst;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	bd.IndependentBlendEnable = TRUE;
	/* the distance: written where the depth is, blended by the pixel's
	 * alpha when the colour is blended - GameOS draws much of its solid
	 * geometry with blending on */
	bd.RenderTarget[1].BlendEnable = on;
	bd.RenderTarget[1].SrcBlend = bd.RenderTarget[1].SrcBlendAlpha = on ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_ONE;
	bd.RenderTarget[1].DestBlend = bd.RenderTarget[1].DestBlendAlpha = on ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_ZERO;
	bd.RenderTarget[1].BlendOp = bd.RenderTarget[1].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[1].RenderTargetWriteMask = zw ? D3D11_COLOR_WRITE_ENABLE_RED : 0;
	R.blend[R.nblend].key = key;
	if (FAILED(ID3D11Device_CreateBlendState(R.dev, &bd, &R.blend[R.nblend].o))) return NULL;
	return R.blend[R.nblend++].o;
}

static ID3D11DepthStencilState *r11_depth(void)
{
	DWORD on = R.rs[D3DRENDERSTATE_ZENABLE] != 0, wr = R.rs[D3DRENDERSTATE_ZWRITEENABLE] != 0, fn = R.rs[D3DRENDERSTATE_ZFUNC];
	DWORD key = on << 16 | wr << 8 | fn;
	D3D11_DEPTH_STENCIL_DESC dd;
	int i;

	for (i = 0; i < R.ndepth; i++)
		if (R.depth[i].key == key) return R.depth[i].o;
	if (R.ndepth == 32) return R.depth[0].o;
	memset(&dd, 0, sizeof dd);
	dd.DepthEnable = on;
	dd.DepthWriteMask = wr ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	dd.DepthFunc = fn >= 1 && fn <= 8 ? (D3D11_COMPARISON_FUNC)fn : D3D11_COMPARISON_LESS_EQUAL;
	R.depth[R.ndepth].key = key;
	if (FAILED(ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.depth[R.ndepth].o))) return NULL;
	return R.depth[R.ndepth++].o;
}

static ID3D11RasterizerState *r11_raster(void)
{
	DWORD cull = R.rs[D3DRENDERSTATE_CULLMODE], fill = R.rs[D3DRENDERSTATE_FILLMODE];
	DWORD key = cull << 8 | fill;
	D3D11_RASTERIZER_DESC rd;
	int i;

	for (i = 0; i < R.nraster; i++)
		if (R.raster[i].key == key) return R.raster[i].o;
	if (R.nraster == 16) return R.raster[0].o;
	memset(&rd, 0, sizeof rd);
	rd.FillMode = fill == D3DFILL_WIREFRAME ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
	/* Direct3D 7 culls the triangles wound as the mode says, on screen;
	 * Direct3D 11 with clockwise fronts culls the back (counter-clockwise). */
	rd.CullMode = cull == D3DCULL_CCW ? D3D11_CULL_BACK : cull == D3DCULL_CW ? D3D11_CULL_FRONT : D3D11_CULL_NONE;
	rd.DepthClipEnable = FALSE;		/* pretransformed: Direct3D 7 did not clip them by z */
	rd.ScissorEnable = TRUE;
	rd.MultisampleEnable = R.msaa > 1;
	rd.AntialiasedLineEnable = FALSE;
	R.raster[R.nraster].key = key;
	if (FAILED(ID3D11Device_CreateRasterizerState(R.dev, &rd, &R.raster[R.nraster].o))) return NULL;
	return R.raster[R.nraster++].o;
}

static ID3D11SamplerState *r11_sampler(int st)
{
	DWORD mag = R.tss[st][D3DTSS_MAGFILTER], min = R.tss[st][D3DTSS_MINFILTER], mip = R.tss[st][D3DTSS_MIPFILTER];
	DWORD au = R.tss[st][D3DTSS_ADDRESSU], av = R.tss[st][D3DTSS_ADDRESSV];
	DWORD key = mag << 24 | min << 16 | mip << 12 | au << 4 | av;
	D3D11_SAMPLER_DESC sd;
	int i, lin;

	for (i = 0; i < R.nsamp; i++)
		if (R.samp[i].key == key) return R.samp[i].o;
	if (R.nsamp == 64) return R.samp[0].o;
	memset(&sd, 0, sizeof sd);
	lin = min != D3DTFN_POINT || mag != D3DTFG_POINT;
	if (lin && R.aniso > 1) {
		sd.Filter = D3D11_FILTER_ANISOTROPIC;
		sd.MaxAnisotropy = R.aniso;
	} else if (lin)
		sd.Filter = mip == D3DTFP_LINEAR ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	else
		sd.Filter = mip == D3DTFP_LINEAR ? D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
	sd.AddressU = au >= 1 && au <= 4 ? (D3D11_TEXTURE_ADDRESS_MODE)au : D3D11_TEXTURE_ADDRESS_WRAP;
	sd.AddressV = av >= 1 && av <= 4 ? (D3D11_TEXTURE_ADDRESS_MODE)av : D3D11_TEXTURE_ADDRESS_WRAP;
	sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sd.MaxLOD = mip == D3DTFP_NONE ? 0 : D3D11_FLOAT32_MAX;
	sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
	R.samp[R.nsamp].key = key;
	if (FAILED(ID3D11Device_CreateSamplerState(R.dev, &sd, &R.samp[R.nsamp].o))) return NULL;
	return R.samp[R.nsamp++].o;
}

/* ------------------------------------------------ GameOS's calls */

static void r11_set_render_state(void *dev7, DWORD s, DWORD v)
{
	if (r11r_state(dev7, 0, s, v, NULL)) return;
	if (!r11_mine(dev7) || s >= 256) return;
	R.rs[s] = v;
}

static void r11_set_tss(void *dev7, DWORD st, DWORD t, DWORD v)
{
	if (r11r_state(dev7, 1, st, t, &v)) return;
	if (!r11_mine(dev7) || st >= 8 || t >= 32) return;
	R.tss[st][t] = v;
	if (t == D3DTSS_ADDRESS) R.tss[st][D3DTSS_ADDRESSU] = R.tss[st][D3DTSS_ADDRESSV] = v;
}

static void r11_set_texture(void *dev7, DWORD st, LPDIRECTDRAWSURFACE7 s)
{
	if (r11r_state(dev7, 2, st, 0, s)) return;
	if (!r11_mine(dev7) || st >= 8) return;
	R.tex[st] = s;
}

static void r11_set_viewport(void *dev7, LPD3DVIEWPORT7 vp)
{
	if (r11r_state(dev7, 3, 0, 0, vp)) return;
	if (!r11_mine(dev7) || !vp) return;
	if (memcmp(&R.vp, vp, 16)) {	/* research: the main device's viewports (the pod's MFD target view, 9 Dec 2026) */
		static struct { DWORD x, y, w, h; } seen[16];
		static int nseen;
		int i;
		for (i = 0; i < nseen && (seen[i].x != vp->dwX || seen[i].y != vp->dwY || seen[i].w != vp->dwWidth || seen[i].h != vp->dwHeight); i++) ;
		if (i == nseen && nseen < 16) {
			seen[nseen].x = vp->dwX; seen[nseen].y = vp->dwY; seen[nseen].w = vp->dwWidth; seen[nseen].h = vp->dwHeight; nseen++;
			say("d3d11: viewport %lu,%lu %lux%lu (z %.2f-%.2f) set from %08lX", vp->dwX, vp->dwY, vp->dwWidth, vp->dwHeight,
			    vp->dvMinZ, vp->dvMaxZ, (unsigned long)(DWORD)__builtin_return_address(1));
		}
	}
	R.vp = *vp;
}

static void r11_bind_targets(void)
{
	D3D11_VIEWPORT v;
	v.TopLeftX = 0;
	v.TopLeftY = 0;
	v.Width = (float)R.rw;
	v.Height = (float)R.rh;
	v.MinDepth = 0;
	v.MaxDepth = 1;
	ID3D11RenderTargetView *rtv[2] = { R.rtv, R.rtv2 };
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 2, rtv, R.dsv);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
}

static void r11_clear(void *dev7, DWORD n, LPD3DRECT rects, DWORD flags, D3DCOLOR color, D3DVALUE z, DWORD stencil)
{
	float c[4];
	if (r11r_is(dev7)) { r11r_clear(n, rects, flags, color); return; }
	fb_clear(dev7, flags, color);	/* (a flipbook frame begun) */
	static int probe_radar = -1;		/* (read once: each Clear of the radar's and MFDs' read shim.ini from disk) */
	if (probe_radar < 0) probe_radar = cfg_int("probe", "radar", 0);
	if ((flags & D3DCLEAR_ZBUFFER) && !r11_mine(dev7) && probe_radar == 2) {	/* PROBE: the flipbook's frames */
		static int nc;
		if (nc++ < 40) say("probe: device %p Clear flags %lX %lu rect(s) [%ld,%ld-%ld,%ld] colour %08lX", dev7, (unsigned long)flags, (unsigned long)n,
				   n && rects ? rects[0].x1 : -1, n && rects ? rects[0].y1 : -1, n && rects ? rects[0].x2 : -1, n && rects ? rects[0].y2 : -1, (unsigned long)color);
	}
	if (!r11_mine(dev7)) return;
	r11_gt_start();
	c[0] = ((color >> 16) & 255) / 255.0f;
	c[1] = ((color >> 8) & 255) / 255.0f;
	c[2] = (color & 255) / 255.0f;
	c[3] = (color >> 24) / 255.0f;
	r11_bind_targets();
	if (n && rects && R.ctx1 && (flags & D3DCLEAR_TARGET)) {
		D3D11_RECT r[16];
		DWORD i, k = n < 16 ? n : 16;
		for (i = 0; i < k; i++) {
			r[i].left = rects[i].x1 * R.scale; r[i].top = rects[i].y1 * R.scale;
			r[i].right = rects[i].x2 * R.scale; r[i].bottom = rects[i].y2 * R.scale;
		}
		float zero[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext1_ClearView(R.ctx1, (ID3D11View *)R.rtv, c, r, k);
		ID3D11DeviceContext1_ClearView(R.ctx1, (ID3D11View *)R.rtv2, zero, r, k);
	} else if (flags & D3DCLEAR_TARGET) {
		float zero[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext_ClearRenderTargetView(R.ctx, R.rtv, c);
		ID3D11DeviceContext_ClearRenderTargetView(R.ctx, R.rtv2, zero);
	}
	if (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))	/* a part of it: all of it (GameOS clears it whole) */
		ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.dsv,
			((flags & D3DCLEAR_ZBUFFER) ? D3D11_CLEAR_DEPTH : 0) | ((flags & D3DCLEAR_STENCIL) ? D3D11_CLEAR_STENCIL : 0),
			z, (UINT8)stencil);
}

static void r11_stage_consts(int st, UINT *a, UINT *b)
{
	a[0] = R.tss[st][D3DTSS_COLOROP];
	a[1] = R.tss[st][D3DTSS_COLORARG1];
	a[2] = R.tss[st][D3DTSS_COLORARG2];
	a[3] = R.tss[st][D3DTSS_ALPHAOP];
	b[0] = R.tss[st][D3DTSS_ALPHAARG1];
	b[1] = R.tss[st][D3DTSS_ALPHAARG2];
	b[2] = 0;
	b[3] = 0;
}

/* Bind everything a draw needs; 0 if it cannot be drawn. */
static int r11_prepare(void)
{
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11ShaderResourceView *srv[2] = { NULL, NULL };
	ID3D11SamplerState *smp[2] = { NULL, NULL };
	struct r11_consts *c = &R.c;
	DWORD fc = R.rs[D3DRENDERSTATE_FOGCOLOR];
	D3D11_RECT sc;
	int st;

	memset(c, 0, sizeof *c);
	c->vp[0] = 2.0f / R.w;
	c->vp[1] = -2.0f / R.h;
	c->vp[2] = 0.5f;			/* Direct3D 7 samples pixels at their corners */
	c->vp[3] = 0.5f;
	r11_stage_consts(0, c->st0, c->st0b);
	r11_stage_consts(1, c->st1, c->st1b);
	c->st0b[3] = c->st1b[3] = 0;
	for (st = 0; st < 2; st++) {
		struct r11_tex *t;
		if (st == 1 && (R.tss[0][D3DTSS_COLOROP] == D3DTOP_DISABLE || R.tss[1][D3DTSS_COLOROP] == D3DTOP_DISABLE)) break;
		if (R.tex[st] && (t = r11_texture(R.tex[st]))) {
			srv[st] = t->srv;
			smp[st] = r11_sampler(st);
			(st ? c->st1b : c->st0b)[2] = 1;
			if (t->ckey) {
				static int told;
				if (R.rs[D3DRENDERSTATE_COLORKEYENABLE]) (st ? c->st1b : c->st0b)[3] = 1;
				else if (told++ < 3) say("d3d11: a colour-keyed texture %p drawn with the colour key off", (void *)R.tex[st]);
			}
		}
	}
	c->tfactor[0] = ((R.rs[D3DRENDERSTATE_TEXTUREFACTOR] >> 16) & 255) / 255.0f;
	c->tfactor[1] = ((R.rs[D3DRENDERSTATE_TEXTUREFACTOR] >> 8) & 255) / 255.0f;
	c->tfactor[2] = (R.rs[D3DRENDERSTATE_TEXTUREFACTOR] & 255) / 255.0f;
	c->tfactor[3] = (R.rs[D3DRENDERSTATE_TEXTUREFACTOR] >> 24) / 255.0f;
	c->fog[0] = ((fc >> 16) & 255) / 255.0f;
	c->fog[1] = ((fc >> 8) & 255) / 255.0f;
	c->fog[2] = (fc & 255) / 255.0f;
	c->fog[3] = R.rs[D3DRENDERSTATE_FOGENABLE] ? 1.0f : 0.0f;
	c->misc[0] = R.rs[D3DRENDERSTATE_ALPHATESTENABLE] != 0;
	c->misc[1] = R.rs[D3DRENDERSTATE_ALPHAFUNC];
	c->misc[2] = R.rs[D3DRENDERSTATE_ALPHAREF] & 255;
	c->misc[3] = R.rs[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT;
	c->misc2[0] = R.rs[D3DRENDERSTATE_SPECULARENABLE] != 0;
	c->misc2[1] = g_mlr_drawing;	/* MLR's: a vertex at rhw 1 is on its near plane (1 m), not the HUD */
	{	/* [d3d11] layer_bias: MLR's blended, not depth-writing layers (the ground's, Grassland's lighter
		 * grey-blue one) pulled towards the camera by this share of their distance - drawn LESSEQUAL over
		 * our ground, which lies at the same distance give or take its rounding, most of them failed */
		float b = g_mlr_drawing && R.mlr_replace == 1 && !R.rs[D3DRENDERSTATE_ZWRITEENABLE] && R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] ? R.layer_bias : 0.0f;
		memcpy(&c->misc2[2], &b, 4);
	}
	{	/* soft particles: the fade in metres, negative for an additive draw (0: not one) */
		float sf = R.snow ? (R.rs[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_ONE ? -R.soft : R.soft) : 0.0f;
		memcpy(&c->misc2[3], &sf, 4);
		if (R.snow) { c->we[0] = R.w_fx; c->we[1] = R.w_fy; c->we[2] = (float)R.soft_dbg; }
	}
	if (R.wnow) {
		struct r11_tex *wt = r11_texture(R.tex[0]);
		DWORD fc2 = R.rs[D3DRENDERSTATE_FOGCOLOR];
		c->wa[0] = R.w_up[0]; c->wa[1] = R.w_up[1]; c->wa[2] = R.w_up[2]; c->wa[3] = 1;
		c->wb[0] = R.w_sun[0]; c->wb[1] = R.w_sun[1]; c->wb[2] = R.w_sun[2]; c->wb[3] = 1.5f;
		c->wc[0] = R.w_col[0]; c->wc[1] = R.w_col[1]; c->wc[2] = R.w_col[2]; c->wc[3] = 3.0f;
		c->wd[0] = ((fc2 >> 16) & 255) / 255.0f; c->wd[1] = ((fc2 >> 8) & 255) / 255.0f; c->wd[2] = (fc2 & 255) / 255.0f; c->wd[3] = 0.6f;
		c->we[0] = R.w_fx; c->we[1] = R.w_fy;
		c->we[2] = wt && wt->w ? 1.0f / wt->w : 1.0f / 64; c->we[3] = wt && wt->h ? 1.0f / wt->h : 1.0f / 64;
		c->wx[0] = R.w_x[0]; c->wx[1] = R.w_x[1]; c->wx[2] = R.w_x[2];
		c->wz[0] = R.w_z[0]; c->wz[1] = R.w_z[1]; c->wz[2] = R.w_z[2];
		c->wf[0] = (float)R.rw; c->wf[1] = (float)R.rh; c->wf[2] = R.w_copied ? 1.0f : 0.0f;
		c->wr[3] = 0;
		if (R.wr_srv) {			/* the ripples: the camera's place in the world, the frame now */
			const float *cv = r11_view();
			if (cv) {
				double t = (GetTickCount() % 3600000) / 1000.0;
				c->wx[3] = cv[3]; c->wz[3] = cv[11];
				c->wr[0] = R.wr_tile; c->wr[1] = (float)R.wr_frames;
				c->wr[2] = (float)(fmod(t / R.wr_period, 1.0) * R.wr_frames);
				c->wr[3] = R.wr_strength;
			}
		}
	}
	if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
	memcpy(m.pData, c, sizeof *c);
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cb, 0);

	r11_bind_targets();
	sc.left = R.vp.dwWidth ? R.vp.dwX * R.scale : 0;
	sc.top = R.vp.dwHeight ? R.vp.dwY * R.scale : 0;
	sc.right = R.vp.dwWidth ? (R.vp.dwX + R.vp.dwWidth) * R.scale : R.rw;
	sc.bottom = R.vp.dwHeight ? (R.vp.dwY + R.vp.dwHeight) * R.scale : R.rh;
	ID3D11DeviceContext_RSSetScissorRects(R.ctx, 1, &sc);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, R.ps, NULL, 0);
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 0, 1, &R.cb);
	ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 0, 1, &R.cb);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 2, srv);
	if (smp[0] || smp[1]) {
		if (!smp[0]) smp[0] = smp[1];
		if (!smp[1]) smp[1] = smp[0];
		ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 2, smp);
	}
	ID3D11DeviceContext_OMSetBlendState(R.ctx, r11_blend(), NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, r11_depth(), 0);
	ID3D11DeviceContext_RSSetState(R.ctx, r11_raster());
	R.cur_srv0 = srv[0];
	R.cur_smp0 = smp[0];
	return 1;
}

/* Map, its CPU time counted (R.t_map: a driver out of fresh copies of a discarded buffer waits for the GPU there). */
static HRESULT r11_map(ID3D11Resource *res, UINT sub, D3D11_MAP how, UINT flags, D3D11_MAPPED_SUBRESOURCE *m)
{
	uint32_t t0 = qpc_us();
	HRESULT hr = ID3D11DeviceContext_Map(R.ctx, res, sub, how, flags, m);
	t0 = qpc_us() - t0;
	R.t_map += t0;
	R.t_mapk[res == (ID3D11Resource *)R.mlrd_vb ? 0 : res == (ID3D11Resource *)R.mlr_vb || res == (ID3D11Resource *)R.fmap_vb ? 1 : res == (ID3D11Resource *)R.shc_mb ? 2 : 3] += t0;
	return hr;
}

/* Copy n vertices into the ring; their first index in it, or -1. */
static int r11_put_vertices(const void *v, DWORD n)
{
	D3D11_MAPPED_SUBRESOURCE m;
	UINT bytes = n * 32, stride = 32, off = 0;
	D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
	int first;

	if (bytes > R11_VB_BYTES) return -1;
	if (R.vbpos + bytes > R11_VB_BYTES) { R.vbpos = 0; how = D3D11_MAP_WRITE_DISCARD; if (!R.fresh) R.wrapped = 1; }
	if (FAILED(r11_map((ID3D11Resource *)R.vb, 0, how, 0, &m))) return -1;
	memcpy((char *)m.pData + R.vbpos, v, bytes);
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.vb, 0);
	first = R.vbpos / 32;
	R.vbpos += bytes;
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.vb, &stride, &off);
	return first;
}

static int r11_put_indices(const WORD *ix, DWORD n)
{
	D3D11_MAPPED_SUBRESOURCE m;
	UINT bytes = n * 2;
	D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
	int first;

	bytes = (bytes + 3) & ~3u;
	if (bytes > R11_IB_BYTES) return -1;
	if (R.ibpos + bytes > R11_IB_BYTES) { R.ibpos = 0; how = D3D11_MAP_WRITE_DISCARD; if (!R.fresh) R.wrapped = 1; }
	if (FAILED(r11_map((ID3D11Resource *)R.ib, 0, how, 0, &m))) return -1;
	memcpy((char *)m.pData + R.ibpos, ix, n * 2);
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.ib, 0);
	first = R.ibpos / 2;
	R.ibpos += bytes;
	ID3D11DeviceContext_IASetIndexBuffer(R.ctx, R.ib, DXGI_FORMAT_R16_UINT, 0);
	return first;
}

/* Fans become lists. */
static WORD *r11_fan(const WORD *ix, DWORD n, DWORD *out_n)
{
	static WORD buf[65536 * 3];
	DWORD i, k = 0;
	if (n < 3) { *out_n = 0; return buf; }
	for (i = 1; i + 1 < n && k + 3 <= sizeof buf / sizeof buf[0]; i++) {
		buf[k++] = ix ? ix[0] : 0;
		buf[k++] = ix ? ix[i] : (WORD)i;
		buf[k++] = ix ? ix[i + 1] : (WORD)(i + 1);
	}
	*out_n = k;
	return buf;
}

static void r11_mlr_draw(ID3D11RenderTargetView *bbv, int gbuffer);

/* The main view's MLR clipper: the one whose camera (cameraToWorld's
 * translation at +0x44) is the camera's. Another view's (the MFD's target
 * view) has its own projection and may draw last in a frame - its
 * projection is not the main view's. Found once a frame. */
static const void *r11_main_clipper(void)
{
	static const void *found;
	static DWORD at = (DWORD)-1;
	const float *c;
	int i;
	if (at == R.frame && found) return found;
	at = R.frame;
	found = NULL;
	if (!g_cam_obj || !mlr_readable((const float *)g_cam_obj + 32, 48)) return NULL;
	c = (const float *)g_cam_obj + 32;	/* the camera's place: the clipper's own differs by a sway at most, not 0.5 m */
	if (g_mlr_clipper && mlr_readable(g_mlr_clipper, 0xB4)) {
		const float *cc = g_mlr_clipper;
		if (fabsf(cc[20] - c[3]) <= 0.5f && fabsf(cc[24] - c[7]) <= 0.5f && fabsf(cc[28] - c[11]) <= 0.5f) return found = g_mlr_clipper;
	}
	for (i = 0; i < g_mlr_nshapes; i++) {
		const float *cc = g_mlr_shapes[i].clipper;
		if (cc && mlr_readable(cc, 0xB4) && fabsf(cc[20] - c[3]) <= 0.5f && fabsf(cc[24] - c[7]) <= 0.5f && fabsf(cc[28] - c[11]) <= 0.5f)
			return found = cc;
	}
	return NULL;
}

/* The view: the camera object's cameraToWorld (rows, the place in the 4th
 * column) - with its X axis turned round. The camera looks along its +Z with
 * +Y up, so its +X is to the LEFT on screen; taken as the right, the whole
 * world was drawn mirrored left to right against the game's own draws (its
 * targeting boxes, muzzle flashes, lights, the ground's layers - seen as
 * things turning the wrong way with the view, 3 December). */
static const float *r11_view(void)
{
	static float v[12];
	const float *c;
	if (!g_cam_obj || !mlr_readable((const float *)g_cam_obj + 32, 48)) return NULL;
	c = (const float *)g_cam_obj + 32;
	memcpy(v, c, sizeof v);
	v[0] = -c[0]; v[4] = -c[4]; v[8] = -c[8];
	return v;
}

/* The game's own fog where the ground is ([d3d11] ground_fog). The game's vertex fog is not a function of
 * distance alone: Hideaway's ground is 56% fogged 30 m off and 40% at 150 m (its orange haze; our olive
 * ground, fogged by the fitted line alone, missed it - 6 December). The game's ground draws that ours
 * replace still come by with their fog: each frame, their vertices (turned back into the world) give the
 * game's fog less the fitted line's, by world x, z, into a grid around the camera (8 m cells, 2 km);
 * holes are filled from coarser levels, less surely the coarser. The next frame our ground and objects
 * add it to the line (r11_mlr_consts, mlr_fog); where there is none, the line alone, as before. */
#define FG_N 256
#define FG_LV 6
#define FG_CELL 8.0f
static float g_fg_s[FG_N * FG_N], g_fg_w[FG_N * FG_N], g_fg_out[FG_N * FG_N];	/* this frame's sums; the grid uploaded */
static float g_fg_x0, g_fg_z0, g_fg_ux0, g_fg_uz0;	/* the corner being gathered for; the uploaded one's */
static int g_fg_n, g_fg_set;
static double g_gd[4];			/* this frame's ground vertex colours: r, g, b sums, count */
static unsigned long g_fg_at;				/* the frame it was uploaded */
static struct { LPDIRECTDRAWSURFACE7 s; unsigned long f; } g_gsurf[512];

static void r11_gsurf_mark(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & 511, k;
	if (!s) return;
	for (k = 0; k < 512; k++, h = (h + 1) & 511)
		if (g_gsurf[h].s == s || !g_gsurf[h].s || R.frame - g_gsurf[h].f > 8) { g_gsurf[h].s = s; g_gsurf[h].f = R.frame; return; }
}

/* MLR's textures the game draws blended (its own draw of them has alpha blending on): Coliseum's light
 * glows (SRCALPHA/ONE), drawn by our pass as opaque squares - black, with the glow over them - under
 * the game's own blended draw (6 December). Ours leaves them to the game. Learnt from the game's draws:
 * at most a frame of them opaque. */
static LPDIRECTDRAWSURFACE7 g_blendtex[1024];
static int g_nblendtex;

static void r11_blendtex_mark(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & 1023, k;
	if (!s) return;
	for (k = 0; k < 1024; k++, h = (h + 1) & 1023) {
		if (g_blendtex[h] == s) return;
		if (!g_blendtex[h]) {
			if (g_nblendtex < 768) {
				g_blendtex[h] = s;
				if (g_nblendtex++ < 40) say("mlr: texture %p is drawn blended by the game: ours leaves it to the game", (void *)s);
			}
			return;
		}
	}
}

static int r11_blendtex_is(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & 1023, k;
	if (!s || !g_nblendtex) return 0;
	for (k = 0; k < 1024; k++, h = (h + 1) & 1023) {
		if (g_blendtex[h] == s) return 1;
		if (!g_blendtex[h]) return 0;
	}
	return 0;
}

static int r11_gsurf_is(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & 511, k;
	if (!s) return 0;
	for (k = 0; k < 512; k++, h = (h + 1) & 511) {
		if (!g_gsurf[h].s) return 0;
		if (g_gsurf[h].s == s && R.frame - g_gsurf[h].f <= 8) return 1;
	}
	return 0;
}


/* floor to an int, inline: MinGW's floorf switches the x87 rounding mode each call - per vertex in r11_th it was 4%
 * of the game thread (9 Dec 2026 profile). Exact for |f| < 2^31 (grid cells of world metres). */
static inline int r11_ifloor(float f)
{
	int i = (int)f;
	return i - (f < (float)i);
}

static void r11_fog_gather(const float *q, DWORD nv)
{
	const float *c, *P;
	float fx, fy, X0 = 0, Y0 = 0, W = (float)R.w, H = (float)R.h;
	DWORD j;
	for (j = 0; j < nv; j++) {		/* the game's colour for its ground (ground_tint): white by day, darker at night */
		DWORD d = ((const DWORD *)q)[j * 8 + 4];
		g_gd[0] += (d >> 16) & 255; g_gd[1] += (d >> 8) & 255; g_gd[2] += d & 255; g_gd[3] += 1;
	}
	if (!R.ground_fog || !g_fg_set || !(R.fog_b < 0) || !(c = r11_view()) || !r11_main_clipper()) return;
	P = (const float *)((const BYTE *)r11_main_clipper() + 0x74);
	if (!(P[0] > 0.1f && P[5] > 0.1f)) return;
	fx = 2 * P[0]; fy = 2 * P[5];
	if (R.vp.dwWidth && R.vp.dwHeight) { X0 = (float)R.vp.dwX; Y0 = (float)R.vp.dwY; W = (float)R.vp.dwWidth; H = (float)R.vp.dwHeight; }
	for (j = 0; j < nv; j++) {
		const float *v = q + j * 8;
		float z, vx, vy, wx, wz, f;
		int ix, iz;
		if (!(v[3] > 1e-5f)) continue;
		z = 1.0f / v[3];
		f = (((const DWORD *)v)[5] >> 24) / 255.0f;
		vx = ((v[0] - X0) / W * 2 - 1) / fx * z;
		vy = (1 - (v[1] - Y0) / H * 2) / fy * z;
		wx = c[0] * vx + c[1] * vy + c[2] * z + c[3];
		wz = c[8] * vx + c[9] * vy + c[10] * z + c[11];
		ix = r11_ifloor((wx - g_fg_x0) / FG_CELL); iz = r11_ifloor((wz - g_fg_z0) / FG_CELL);
		if (ix < 0 || iz < 0 || ix >= FG_N || iz >= FG_N) continue;
		g_fg_s[iz * FG_N + ix] += f - (R.fog_a + R.fog_b * z);
		g_fg_w[iz * FG_N + ix] += 1;
		g_fg_n++;
	}
}

/* A frame's end: this frame's samples, holes filled (push-pull), uploaded; the next frame's grid
 * centred on the camera. (Other displays' frame ends gather nothing: the grid is kept.) */
static void r11_fog_end(void)
{
	static float ls[FG_LV][FG_N * FG_N / 4], lw[FG_LV][FG_N * FG_N / 4], lv[FG_LV][FG_N * FG_N / 4], lc[FG_LV][FG_N * FG_N / 4];
	const float *c;
	int l, x, z, n;
	if (g_gd[3] > 50) {	/* ground_tint: the game's own ground colour, smoothed over a few frames */
		int k;
		for (k = 0; k < 3; k++) R.gtint[k] += (float)(g_gd[k] / g_gd[3] / 255.0 - R.gtint[k]) * (R.gtint_ok ? 0.1f : 1.0f);
		R.gtint_ok = 1;
		R.gtint_at = R.frame;
		memset(g_gd, 0, sizeof g_gd);
	}
	if (g_fg_n > 50 && R.ground_fog) {
		/* level 0 is the grid itself; levels 1.. its halvings (sums) */
		for (l = 1; l < FG_LV; l++) {
			int m = FG_N >> l;
			const float *ss = l == 1 ? g_fg_s : ls[l - 1], *sw = l == 1 ? g_fg_w : lw[l - 1];
			for (z = 0; z < m; z++)
				for (x = 0; x < m; x++) {
					int a = 2 * z * 2 * m + 2 * x, b = a + 2 * m;
					ls[l][z * m + x] = ss[a] + ss[a + 1] + ss[b] + ss[b + 1];
					lw[l][z * m + x] = sw[a] + sw[a + 1] + sw[b] + sw[b + 1];
				}
		}
		/* down again: a cell with samples their mean (sure); one without, its parent's (less sure) */
		n = FG_N >> (FG_LV - 1);
		for (x = 0; x < n * n; x++) {
			lv[FG_LV - 1][x] = lw[FG_LV - 1][x] > 0 ? ls[FG_LV - 1][x] / lw[FG_LV - 1][x] : 0;
			lc[FG_LV - 1][x] = lw[FG_LV - 1][x] > 0 ? 0.33f : 0;
		}
		for (l = FG_LV - 2; l >= 0; l--) {
			int m = FG_N >> l;
			const float *ss = l ? ls[l] : g_fg_s, *sw = l ? lw[l] : g_fg_w;
			for (z = 0; z < m; z++)
				for (x = 0; x < m; x++) {
					int i = z * m + x, p = (z >> 1) * (m >> 1) + (x >> 1);
					float val, conf;
					if (sw[i] > 0) { val = ss[i] / sw[i]; conf = 1; }
					else { val = lv[l + 1][p]; conf = lc[l + 1][p] * 0.8f; }
					if (l) { lv[l][i] = val; lc[l][i] = conf; }
					else g_fg_out[i] = val * conf;
				}
		}
		if (!R.fg_tex) {
			D3D11_TEXTURE2D_DESC td;
			D3D11_SAMPLER_DESC sd;
			memset(&td, 0, sizeof td);
			td.Width = td.Height = FG_N; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_R32_FLOAT;
			td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			memset(&sd, 0, sizeof sd);
			sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;	/* (outside the grid: nothing added) */
			sd.MaxLOD = D3D11_FLOAT32_MAX;
			if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.fg_tex))
			    || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.fg_tex, NULL, &R.fg_srv))
			    || FAILED(ID3D11Device_CreateSamplerState(R.dev, &sd, &R.fg_smp))) {
				say("d3d11: no ground fog grid");
				R.ground_fog = 0;
			}
		}
		if (R.fg_tex && R.fg_srv && R.fg_smp) {
			static DWORD told;
			ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)R.fg_tex, 0, NULL, g_fg_out, FG_N * 4, 0);
			g_fg_ux0 = g_fg_x0; g_fg_uz0 = g_fg_z0; g_fg_at = R.frame;
			if (GetTickCount() - told > 10000) {
				double sa = 0;
				int cells = 0;
				told = GetTickCount();
				for (x = 0; x < FG_N * FG_N; x++) if (g_fg_w[x] > 0) { sa += g_fg_s[x] / g_fg_w[x]; cells++; }
				say("d3d11: ground fog: %d samples in %d cells, the game's fog %+.3f from the line on average; the game's ground colour %.2f %.2f %.2f",
				    g_fg_n, cells, cells ? sa / cells : 0.0, R.gtint[0], R.gtint[1], R.gtint[2]);
			}
		}
	}
	if (g_fg_n || !g_fg_set) {
		memset(g_fg_s, 0, sizeof g_fg_s);
		memset(g_fg_w, 0, sizeof g_fg_w);
		g_fg_n = 0;
		if ((c = r11_view())) {
			g_fg_x0 = floorf(c[3] / FG_CELL) * FG_CELL - FG_N / 2 * FG_CELL;
			g_fg_z0 = floorf(c[11] / FG_CELL) * FG_CELL - FG_N / 2 * FG_CELL;
			g_fg_set = 1;
		}
	}
}

/* For r11_mlr_consts: view -> world x and z, the grid's corner, 1 / its size, on. */
static void r11_fog_consts(float *o)
{
	const float *c = r11_view();
	memset(o, 0, 12 * sizeof *o);
	if (!c || !R.ground_fog || !R.fg_srv || R.frame - g_fg_at > 30) return;
	o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = c[3];
	o[4] = c[8]; o[5] = c[9]; o[6] = c[10]; o[7] = c[11];
	o[8] = g_fg_ux0; o[9] = g_fg_uz0; o[10] = 1.0f / (FG_N * FG_CELL); o[11] = 1;
}

/* Water ([d3d11] water): the game draws its water outside MLR - blended,
 * not writing depth, in single triangles. A blended draw of the game's own
 * whose first triangle lies flat in the world is taken for water and gets
 * ripples (from its texture), the sun's glint and the sky's reflection at a
 * glancing view; smoke and effects face the camera and are left alone. */
static void r11_water_frame(void)
{
	const float *c, *P;
	int j;
	if (R.wframe == R.frame && R.w_ok) return;
	R.w_ok = 0;	/* tried again until it works: early in a frame the main view's clipper may not be known yet
			 * (the last one met may be the target display's) - a failure kept for the frame lost Jungle's water */
	if (!r11_main_clipper() || !(c = r11_view())) return;
	P = (const float *)((const BYTE *)r11_main_clipper() + 0x74);
	if (!(P[0] > 0.1f && P[5] > 0.1f)) return;
	R.wframe = R.frame;
	R.w_fx = 2 * P[0]; R.w_fy = 2 * P[5];
	R.w_x[0] = c[0]; R.w_x[1] = c[1]; R.w_x[2] = c[2];
	R.w_up[0] = c[4]; R.w_up[1] = c[5]; R.w_up[2] = c[6];
	R.w_z[0] = c[8]; R.w_z[1] = c[9]; R.w_z[2] = c[10];
	if (!r11_sun_view(R.w_sun)) { R.w_sun[0] = 0; R.w_sun[1] = 1; R.w_sun[2] = 0; }
	for (j = 0; j < g_mlr_nlight; j++) {		/* the sun's colour (none at night: no glint) */
		const float *L = (const float *)g_mlr_light[j];
		if (mlr_readable(L, 0x18) && *(const DWORD *)L == MW4VT_MidLevelRenderer_MLRInfiniteLight) { R.w_col[0] = L[3] * L[2]; R.w_col[1] = L[4] * L[2]; R.w_col[2] = L[5] * L[2]; break; }
		if (mlr_readable(L, 0x18) && *(const DWORD *)L == MW4VT_MidLevelRenderer_MLRAmbientLight && g_mlr_nlight == 1) R.w_col[0] = R.w_col[1] = R.w_col[2] = 0;
	}
	R.w_ok = 1;
}

/* The frame's water within 120 m, as world triangles: the grass's map marks
 * it, so no blade grows where the water is above the ground. */
#define R11_WTRI 4096
static float g_wtri[R11_WTRI][3][3];
static int g_nwtri;

/* a triangle of it near the camera: its bounding box within 120 m (big ones' corners can be far) */
static int r11_wtri_near(const float (*w)[3], const float *c)
{
	float lx = fminf(w[0][0], fminf(w[1][0], w[2][0])), hx = fmaxf(w[0][0], fmaxf(w[1][0], w[2][0]));
	float lz = fminf(w[0][2], fminf(w[1][2], w[2][2])), hz = fmaxf(w[0][2], fmaxf(w[1][2], w[2][2]));
	return lx < c[3] + 120 && hx > c[3] - 120 && lz < c[11] + 120 && hz > c[11] - 120;
}

static void r11_water_keep(const float *q, DWORD nv, const WORD *ix, DWORD ni, const float *c)
{
	DWORD k, n = ix ? ni : nv;
	for (k = 0; k + 2 < n && g_nwtri < R11_WTRI; k += 3) {
		int e;
		for (e = 0; e < 3; e++) {
			DWORD j = ix ? ix[k + e] : k + e;
			const float *w;
			float z, vx, vy;
			if (j >= nv) break;
			w = q + j * 8;
			if (w[3] <= 1e-6f) break;
			z = 1.0f / w[3];
			vx = ((w[0] + 0.5f) * 2.0f / R.w - 1.0f) / R.w_fx * z;
			vy = (1.0f - (w[1] + 0.5f) * 2.0f / R.h) / R.w_fy * z;
			g_wtri[g_nwtri][e][0] = c[3] + vx * c[0] + vy * c[1] + z * c[2];
			g_wtri[g_nwtri][e][1] = c[7] + vx * c[4] + vy * c[5] + z * c[6];
			g_wtri[g_nwtri][e][2] = c[11] + vx * c[8] + vy * c[9] + z * c[10];
		}
		if (e == 3 && r11_wtri_near(g_wtri[g_nwtri], c)) g_nwtri++;
	}
}

static int r11_is_water(D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	const float *q = v, *c;
	float p[3][3], a[3], b[3], n[3], l;
	int e;
	if (fvf != 0x1C4 || t != D3DPT_TRIANGLELIST || nv < 3 || !R.tex[0]) return 0;
	if (g_mlr_drawing) {		/* the near water is MLR's: a 64x64 animated texture, blended "over" (then a sparkle added: the game's) */
		struct r11_tex *tx = r11_texture(R.tex[0]);
		if (!tx || tx->w != 64 || tx->h != 64 || R.rs[D3DRENDERSTATE_SRCBLEND] != D3DBLEND_SRCALPHA || R.rs[D3DRENDERSTATE_DESTBLEND] != D3DBLEND_INVSRCALPHA) return 0;
	}
	if (!R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] || !R.rs[D3DRENDERSTATE_ZENABLE]) return 0;
	if (R.rs[D3DRENDERSTATE_ZWRITEENABLE]) {	/* the near water writes its depth: its 64x64 texture tells it */
		struct r11_tex *tx = r11_texture(R.tex[0]);
		if (g_mlr_drawing || !tx || tx->w != 64 || tx->h != 64) return 0;
	}
	R.w_stage = 2;
	{	/* not lava: water is not red or orange (Hotplate's lava pools are drawn like water) - the
		 * texture's average colour times the vertices' (an alpha-only texture: the vertices' alone) */
		struct r11_tex *tx = r11_texture(R.tex[0]);
		float col[3] = { 0, 0, 0 };
		DWORD j, m = nv < 3 ? nv : 3;
		for (j = 0; j < m; j++) {
			DWORD d = ((const DWORD *)q)[j * 8 + 4];
			col[0] += ((d >> 16) & 255) / 255.0f / m; col[1] += ((d >> 8) & 255) / 255.0f / m; col[2] += (d & 255) / 255.0f / m;
		}
		if (tx && tx->mean[0] + tx->mean[1] + tx->mean[2] > 0.03f) { col[0] *= tx->mean[0]; col[1] *= tx->mean[1]; col[2] *= tx->mean[2]; }
		R.w_col_last[0] = col[0]; R.w_col_last[1] = col[1]; R.w_col_last[2] = col[2];
		if (col[0] > 0.15f && col[0] > 1.6f * col[2] + 0.04f) {
			static DWORD lt;
			if (GetTickCount() - lt > 20000) { lt = GetTickCount(); say("d3d11: water: not this one - red (%.2f %.2f %.2f): lava", col[0], col[1], col[2]); }
			return 0;
		}
	}
	r11_water_frame();
	if (!R.w_ok) return 0;
	R.w_stage = 3;
	for (e = 0; e < 3; e++) {
		DWORD k = ix ? (ni >= 3 ? ix[e] : 0) : (DWORD)e;
		const float *w = q + (k < nv ? k : 0) * 8;
		float z, nx, ny;
		if (w[3] <= 1e-6f || w[3] >= 0.9f) return 0;	/* the world only, not the HUD */
		z = 1.0f / w[3];
		nx = (w[0] + 0.5f) * 2.0f / R.w - 1.0f;
		ny = 1.0f - (w[1] + 0.5f) * 2.0f / R.h;
		p[e][0] = nx / R.w_fx * z; p[e][1] = ny / R.w_fy * z; p[e][2] = z;
	}
	for (e = 0; e < 3; e++) { a[e] = p[1][e] - p[0][e]; b[e] = p[2][e] - p[0][e]; }
	n[0] = a[1] * b[2] - a[2] * b[1]; n[1] = a[2] * b[0] - a[0] * b[2]; n[2] = a[0] * b[1] - a[1] * b[0];
	l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	R.w_stage = 4;
	if (l < 1e-9f) return 0;
	R.w_lastup = fabsf(n[0] * R.w_up[0] + n[1] * R.w_up[1] + n[2] * R.w_up[2]) / l;
	R.w_stage = 5;
	if (fabsf(n[0] * R.w_up[0] + n[1] * R.w_up[1] + n[2] * R.w_up[2]) / l <= 0.97f) return 0;
	R.w_stage = 6;
	{	/* (logged: the textures taken for water, their colour) */
		static DWORD lt; static int nn;
		struct r11_tex *tx = r11_texture(R.tex[0]);
		if (GetTickCount() - lt > 20000) { lt = GetTickCount(); nn = 0; }
		if (tx && nn++ < 3) say("d3d11: water: texture %p %lux%lu, its colour with the vertices' %.2f %.2f %.2f", (void *)R.tex[0], (unsigned long)tx->w, (unsigned long)tx->h, R.w_col_last[0], R.w_col_last[1], R.w_col_last[2]);
	}
	if (R.wl_want && (c = r11_view())) r11_water_keep(q, nv, ix, ni, c);
	if (R.wl_want && (c = r11_view())) {	/* its level: the lowest big piece (25 m2) within 150 m across */
		float dx = p[0][0] * c[0] + p[0][1] * c[1] + p[0][2] * c[2], dz = p[0][0] * c[8] + p[0][1] * c[9] + p[0][2] * c[10];
		float y = c[7] + p[0][0] * c[4] + p[0][1] * c[5] + p[0][2] * c[6];
		if (!R.wnear_at || y < R.wlow) R.wlow = y;
		if (y < R.wlow + 1.0f && (!R.wnear_at || GetTickCount() - R.wnear_at > 2000 ||
		    dx * dx + dz * dz < (R.wnear[0] - c[3]) * (R.wnear[0] - c[3]) + (R.wnear[2] - c[11]) * (R.wnear[2] - c[11]))) {
			R.wnear[0] = c[3] + dx; R.wnear[1] = y; R.wnear[2] = c[11] + dz;
			R.wnear_at = GetTickCount();
		}
		if (dx * dx + dz * dz < 150.0f * 150.0f) {
			R.wl_n++;
			if (l * 0.5f > R.wl_maxa) R.wl_maxa = l * 0.5f;
			if (l > 50.0f || g_mlr_drawing) {	/* big, or MLR's (64x64: water whatever its size) */
				R.wl_big++;
				if (!R.wl_next_ok || y < R.wl_next) { R.wl_next = y; R.wl_next_ok = 1; }
			}
		}
	}
	return 1;
}

/* The frame dump: does a triangle (game pixels, rhw) cover the point? Its distance there, else 0. */
static float r11_dump_cover(const float *a, const float *b, const float *c, float x, float y)
{
	float d = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]), u, w, z, r;
	if (fabsf(d) < 1e-6f) return 0;
	u = ((b[0] - x) * (c[1] - y) - (c[0] - x) * (b[1] - y)) / d;
	w = ((c[0] - x) * (a[1] - y) - (a[0] - x) * (c[1] - y)) / d;
	z = 1 - u - w;
	if (u < 0 || w < 0 || z < 0) return 0;
	r = u * a[3] + w * b[3] + z * c[3];
	return r > 0 ? 1 / r : 0;
}

static void r11_dump_draw(D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	const float *q = v;
	struct r11_tex *tx = R.tex[0] ? r11_texture(R.tex[0]) : NULL;
	float lx = 1e9f, hx = -1e9f, ly = 1e9f, hy = -1e9f, lr = 1e9f, hr = -1e9f, cov = 0;
	DWORD j, n = ix ? ni : nv;
	if (!R.dump_f || fvf != 0x1C4) return;
	for (j = 0; j < nv; j++) {
		const float *w = q + j * 8;
		if (w[0] < lx) lx = w[0]; if (w[0] > hx) hx = w[0]; if (w[1] < ly) ly = w[1]; if (w[1] > hy) hy = w[1];
		if (w[3] < lr) lr = w[3]; if (w[3] > hr) hr = w[3];
	}
	for (j = 0; t == D3DPT_TRIANGLELIST && j + 2 < n; j += 3) {
		DWORD a = ix ? ix[j] : j, b = ix ? ix[j + 1] : j + 1, c = ix ? ix[j + 2] : j + 2;
		float d;
		if (a >= nv || b >= nv || c >= nv) continue;
		d = r11_dump_cover(q + a * 8, q + b * 8, q + c * 8, (float)R.dump_x, (float)R.dump_y);
		if (d > 0 && (cov == 0 || d < cov)) cov = d;
	}
	fprintf(R.dump_f, "%4d game  mlr %d t %d nv %4lu ni %4lu tex %p %4lux%-4lu blend %lu %lu/%lu zen %lu zw %lu zf %lu atest %lu op %lu/%lu  x %5.0f..%-5.0f y %5.0f..%-5.0f dist %7.1f..%-7.1f%s",
		R.dump_n++, g_mlr_drawing, (int)t, (unsigned long)nv, (unsigned long)(ix ? ni : 0), (void *)R.tex[0],
		tx ? (unsigned long)tx->w : 0, tx ? (unsigned long)tx->h : 0,
		(unsigned long)R.rs[D3DRENDERSTATE_ALPHABLENDENABLE], (unsigned long)R.rs[D3DRENDERSTATE_SRCBLEND], (unsigned long)R.rs[D3DRENDERSTATE_DESTBLEND],
		(unsigned long)R.rs[D3DRENDERSTATE_ZENABLE], (unsigned long)R.rs[D3DRENDERSTATE_ZWRITEENABLE], (unsigned long)R.rs[D3DRENDERSTATE_ZFUNC],
		(unsigned long)R.rs[D3DRENDERSTATE_ALPHATESTENABLE], (unsigned long)R.tss[0][D3DTSS_COLOROP], (unsigned long)R.tss[1][D3DTSS_COLOROP],
		lx, hx, ly, hy, hr > 0 ? 1 / hr : 0, lr > 0 ? 1 / lr : 0, cov > 0 ? "  COVERS" : "");
	if (cov > 0) fprintf(R.dump_f, " at %.1f m", cov);
	if (cov > 0 && tx && tx->name[0]) fprintf(R.dump_f, " [%s]", tx->name);
	{	/* the game's own lighting: its vertices' diffuse colours (mean, min, max of their brightness) */
		unsigned sr = 0, sg = 0, sb = 0, lo = 999, hi = 0;
		for (j = 0; j < nv; j++) {
			DWORD c = ((const DWORD *)q)[j * 8 + 4];
			unsigned r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255, l = (r + g + b) / 3;
			sr += r; sg += g; sb += b; if (l < lo) lo = l; if (l > hi) hi = l;
		}
		if (nv) fprintf(R.dump_f, " diffuse %u %u %u (%u..%u)", sr / nv, sg / nv, sb / nv, lo, hi);
	}
	{
		int wt;
		R.w_stage = 1; R.w_lastup = -1;
		wt = r11_is_water(t, fvf, v, nv, ix, ni);
		fprintf(R.dump_f, "  water test %d, stage %d, up %.3f, w_ok %d", wt, R.w_stage, R.w_lastup, R.w_ok);
	}
	fputc('\n', R.dump_f);
}

/* [d3d11] bigwatch (research): the game's draws that reach past 900 m and cover over a sixth of the
 * screen, told (a few a second at most) - what darkens great parts of the view with far_clip. */
static void r11_bigwatch(D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	static DWORD lastsay, nsaid;
	const float *q = v;
	float lx = 1e9f, hx = -1e9f, ly = 1e9f, hy = -1e9f, lr = 1e9f, hr = -1e9f;
	struct r11_tex *tx;
	DWORD j;
	for (j = 0; j < nv; j++) {
		const float *w = q + j * 8;
		if (w[0] < lx) lx = w[0]; if (w[0] > hx) hx = w[0]; if (w[1] < ly) ly = w[1]; if (w[1] > hy) hy = w[1];
		if (w[3] < lr) lr = w[3]; if (w[3] > hr) hr = w[3];
	}
	if (!(lr > 0 && lr < 1.0f / 900.0f)) return;
	if ((hx - lx) * (hy - ly) < 1920.0f * 1080.0f / 6) return;
	if (GetTickCount() - lastsay < 1000) { if (nsaid >= 4) return; } else { lastsay = GetTickCount(); nsaid = 0; }
	nsaid++;
	tx = R.tex[0] ? r11_texture(R.tex[0]) : NULL;
	say("bigwatch: frame %lu %s draw t %d nv %lu ni %lu, x %.0f..%.0f y %.0f..%.0f, dist %.0f..%.0f m, tex %s %lux%lu, blend %lu %lu/%lu zw %lu zf %lu atest %lu, diffuse %08lX spec %08lX",
	    (unsigned long)R.frame, g_mlr_drawing ? "MLR" : "game", (int)t, (unsigned long)nv, (unsigned long)(ix ? ni : 0),
	    lx, hx, ly, hy, hr > 0 ? 1 / hr : 0, 1 / lr, tx && tx->name[0] ? tx->name : "-", tx ? (unsigned long)tx->w : 0, tx ? (unsigned long)tx->h : 0,
	    (unsigned long)R.rs[D3DRENDERSTATE_ALPHABLENDENABLE], (unsigned long)R.rs[D3DRENDERSTATE_SRCBLEND], (unsigned long)R.rs[D3DRENDERSTATE_DESTBLEND],
	    (unsigned long)R.rs[D3DRENDERSTATE_ZWRITEENABLE], (unsigned long)R.rs[D3DRENDERSTATE_ZFUNC], (unsigned long)R.rs[D3DRENDERSTATE_ALPHATESTENABLE],
	    (unsigned long)((const DWORD *)q)[4], (unsigned long)((const DWORD *)q)[5]);
}

static void r11_draw(void *dev7, D3DPRIMITIVETYPE t, DWORD fvf, const void *v, DWORD nv, const WORD *ix, DWORD ni)
{
	if (g_tv_pass) return;		/* the target view's draws: Direct3D 7's alone (g_tv_pass) */
	D3D11_PRIMITIVE_TOPOLOGY topo;
	int base, first = 0, glow = 0;
	DWORD sh_fan_n = 0;

	if (r11r_is(dev7)) { r11r_draw(t, fvf, v, nv, ix, ni); return; }
	if (fb_draw(dev7, t, fvf, v, nv, ix, ni)) return;	/* (a flipbook frame's) */
	if (!r11_mine(dev7) || !v || !nv) return;
	if (!R.thread) R.thread = GetCurrentThreadId();
	if (fvf != (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1)) {
		static int told;
		if (told++ < 5) say("d3d11: a draw with FVF %04lX - not drawn", (unsigned long)fvf);
		return;
	}
	switch (t) {
	case D3DPT_POINTLIST: topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
	case D3DPT_LINELIST: topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
	case D3DPT_LINESTRIP: topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
	case D3DPT_TRIANGLELIST: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	case D3DPT_TRIANGLESTRIP: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
	case D3DPT_TRIANGLEFAN: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	default: return;
	}
	if (R.dump_now) r11_dump_draw(t, fvf, v, nv, ix, ni);
	if (R.bigwatch) r11_bigwatch(t, fvf, v, nv, ix, ni);
	if (g_mlr_sd[0]) {
		int kind = !g_mlr_drawing ? 3 : !R.rs[D3DRENDERSTATE_ZWRITEENABLE] ? 2 : R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] ? 1 : 0;
		if (kind < 3 && R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] && R.mlr_replace == 1 && R.tex[0] && !r11_gsurf_is(R.tex[0]))
			r11_blendtex_mark(R.tex[0]);	/* (blended, depth written or not - Coliseum's glows write none; not the ground's) */
		R.mlr_n[kind]++;
		R.mlr_t[kind] += (ix ? ni : nv) / 3;
		if (R.mlr_hide && kind < 3) return;
		if (R.mlr_replace == 1 && kind == 0 && fvf == 0x1C4 && g_mlr_pool) {	/* (until MLR's textures are known, the game draws) */
			const float *q = v;
			DWORD j;
			for (j = 0; j < nv && q[j * 8 + 3] < 0.25f; j++) ;	/* rhw: all beyond 4 m (not the cockpit) */
			if (j == nv) {
				for (j = 0; j < nv; j += 2) {		/* the fog: f = a + b * distance, fitted */
					double z = 1.0 / (q[j * 8 + 3] > 1e-6f ? q[j * 8 + 3] : 1e-6f), f = (((const DWORD *)q)[j * 8 + 5] >> 24) / 255.0;
					if (f <= 0.02 || f >= 0.98) continue;
					R.fs[0] += 1; R.fs[1] += z; R.fs[2] += f; R.fs[3] += z * z; R.fs[4] += z * f;
				}
				if (g_mlr_nshapes > R.mlr_upto) { uint32_t t0 = qpc_us(); r11_mlr_draw(NULL, 2); R.t_us[0] += qpc_us() - t0; }
				if (r11_surf_was_drawn(R.tex[0])) {
					if ((R.ground_fog || R.ground_tint) && r11_gsurf_is(R.tex[0])) r11_fog_gather(q, nv);
					if (R.dump_now && R.dump_f) {
						DWORD jj;
						fprintf(R.dump_f, "       -> left out: ours drawn instead\n");
						for (jj = 0; jj < nv && jj < 64; jj++)	/* research: the game's own ground, where and how textured */
							fprintf(R.dump_f, "UVG %.1f %.1f %.5f %.5f %.5f fog %lu\n", q[jj * 8], q[jj * 8 + 1], q[jj * 8 + 3], q[jj * 8 + 6], q[jj * 8 + 7],
								(unsigned long)(((const DWORD *)q)[jj * 8 + 5] >> 24));
					}
					return;
				}
				R.mlr_kept++;			/* its texture is not one we drew with: the game's draw stays */
			}
		}
	}
	/* water: shaded as such with [d3d11] water; its level kept for grass either way (r11_is_water) */
	R.wnow = (R.water_on || R.wl_want) && g_mlr_sd[0] && r11_is_water(t, fvf, v, nv, ix, ni) && R.water_on;
	if (R.wnow) R.w_n++;
	/* soft particles ([d3d11] soft_particles): the game's blended, not depth-writing draws in 3D - smoke,
	 * explosions, flashes, beams - fade where they meet the scene, from the scene's distance copied once a frame */
	R.snow = 0;
	if (R.soft > 0 && !R.wnow && g_mlr_sd[0] && R.mlr_replace && R.rs[D3DRENDERSTATE_ALPHABLENDENABLE] && !R.rs[D3DRENDERSTATE_ZWRITEENABLE]
	    && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && nv && ((const float *)v)[3] < 0.25f && (!g_mlr_drawing || !ix) && R.dres_rtv && R.ps_wdist && R.ds_srv) {
		r11_water_frame();
		if (R.w_ok) {
			if (!R.w_copied && !R.sp_copied) {
				ID3D11ShaderResourceView *none[2] = { NULL, NULL };
				D3D11_VIEWPORT sv = { 0, 0, (float)R.rw, (float)R.rh, 0, 1 };
				ID3D11DeviceContext_PSSetShaderResources(R.ctx, 10, 2, none);
				ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.dres_rtv, NULL);
				ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &sv);
				ID3D11DeviceContext_RSSetState(R.ctx, NULL);
				ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
				ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
				ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_wdist, NULL, 0);
				ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, &R.ds_srv);
				ID3D11DeviceContext_Draw(R.ctx, 3, 0);
				ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, none);
				R.sp_copied = 1;
				R.sp_n++;
			}
			R.snow = 1;
		}
	}
	if (R.wnow && !R.w_copied && R.dres_rtv && R.resolved_srv && R.ps_wdist && R.ds_srv) {	/* the scene so far, once a frame */
		ID3D11ShaderResourceView *none[2] = { NULL, NULL };
		D3D11_VIEWPORT wv = { 0, 0, (float)R.rw, (float)R.rh, 0, 1 };
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 10, 2, none);
		ID3D11DeviceContext_ResolveSubresource(R.ctx, (ID3D11Resource *)R.resolved, 0, (ID3D11Resource *)R.rt, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
		ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.dres_rtv, NULL);
		ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &wv);
		ID3D11DeviceContext_RSSetState(R.ctx, NULL);
		ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
		ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_wdist, NULL, 0);	/* the depth (the game's ground's where ours took it), not our distance */
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, &R.ds_srv);
		ID3D11DeviceContext_Draw(R.ctx, 3, 0);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, none);
		R.w_copied = 1;
	}
	if (R.wnow) {			/* the water's own mix: "over" */
		DWORD sb = R.rs[D3DRENDERSTATE_SRCBLEND], db = R.rs[D3DRENDERSTATE_DESTBLEND];
		int ok;
		R.rs[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_SRCALPHA; R.rs[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_INVSRCALPHA;
		ok = r11_prepare();
		R.rs[D3DRENDERSTATE_SRCBLEND] = sb; R.rs[D3DRENDERSTATE_DESTBLEND] = db;
		if (!ok) { R.wnow = 0; return; }
		if (R.w_copied) {
			ID3D11ShaderResourceView *ws[2] = { R.resolved_srv, R.dres_srv };
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 10, 2, ws);
		}
		if (R.wr_srv) {
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 14, 1, &R.wr_srv);
			ID3D11DeviceContext_PSSetSamplers(R.ctx, 2, 1, &R.smp_wrap);
		}
	} else if (!r11_prepare()) { R.wnow = 0; R.snow = 0; return; }
	else if (R.snow) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 11, 1, &R.dres_srv);
	glow = R.snow && R.glow > 0 && R.rs[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_ONE && R.ngl < (int)(sizeof R.gl / sizeof R.gl[0]);
	R.wnow = 0;
	R.snow = 0;
	if ((base = r11_put_vertices(v, nv)) < 0) return;
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, topo);
	if (t == D3DPT_TRIANGLEFAN) {
		DWORD k;
		WORD *f = r11_fan(ix, ix ? ni : nv, &k);
		if (!k || (first = r11_put_indices(f, k)) < 0) return;
		sh_fan_n = k;
		ID3D11DeviceContext_DrawIndexed(R.ctx, k, first, base);
		R.tris += k / 3;
	} else if (ix) {
		if ((first = r11_put_indices(ix, ni)) < 0) return;
		ID3D11DeviceContext_DrawIndexed(R.ctx, ni, first, base);
		R.tris += ni / 3;
	} else {
		ID3D11DeviceContext_Draw(R.ctx, nv, base);
		R.tris += nv / 3;
	}
	R.draws++;
	R.scene_drawn = 1;
	R.fresh = 0;
	if (glow) {				/* weapon glow: the draw kept for the bloom */
		R.gl[R.ngl].topo = topo; R.gl[R.ngl].base = base;
		R.gl[R.ngl].indexed = t == D3DPT_TRIANGLEFAN || ix;
		R.gl[R.ngl].first = R.gl[R.ngl].indexed ? first : 0;
		R.gl[R.ngl].count = t == D3DPT_TRIANGLEFAN ? sh_fan_n : ix ? ni : nv;
		R.gl[R.ngl].srv = R.cur_srv0; R.gl[R.ngl].smp = R.cur_smp0;
		R.ngl++;
	}
	if (R.sun_map && R.nsh < (int)(sizeof R.sh / sizeof R.sh[0]) && R.rs[D3DRENDERSTATE_ZENABLE] &&
	    R.rs[D3DRENDERSTATE_ZWRITEENABLE] && t >= D3DPT_TRIANGLELIST) {
		R.sh[R.nsh].topo = topo;
		R.sh[R.nsh].base = base;
		R.sh[R.nsh].indexed = t == D3DPT_TRIANGLEFAN || ix;
		R.sh[R.nsh].first = R.sh[R.nsh].indexed ? first : 0;
		R.sh[R.nsh].count = t == D3DPT_TRIANGLEFAN ? sh_fan_n : ix ? ni : nv;
		R.sh[R.nsh].srv = R.cur_srv0;
		R.sh[R.nsh].smp = R.cur_smp0;
		R.sh[R.nsh].atest = R.rs[D3DRENDERSTATE_ALPHATESTENABLE] && R.cur_srv0 ? 1.0f : 0.0f;
		R.sh[R.nsh].aref = (R.rs[D3DRENDERSTATE_ALPHAREF] & 255) / 255.0f;
		R.nsh++;
	}
}

/* MLR's sun: the MLRInfiniteLight (vtable 0x6F853C in this MW4.exe), found by
 * scanning the game's memory a slice a frame; its lightToWorld is at +0x18 (after the vtable, a word, the intensity and the colour)
 * (a column-major LinearMatrix4D), the light shining along its Z axis. */
#define SUN_VTABLE MW4VT_MidLevelRenderer_MLRInfiniteLight
#define LOOKUP_SUN_VTABLE MW4VT_MidLevelRenderer_MLRLookUpLight	/* the sun on maps lit through a map-wide lookup (BigCity, Cantina, Factory...):
					 * without it their buildings had the ambient alone - dark (6 December) */
#define SHADOW_LIGHT_VTABLE MW4VT_MidLevelRenderer_MLRShadowLight	/* MLRShadowLight: a mech's shadow, from the same sun (maps without an infinite light) */

static int r11_readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mi;
	if (!p || VirtualQuery(p, &mi, sizeof mi) != sizeof mi || mi.State != MEM_COMMIT) return 0;
	if (!(mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_READ)) || (mi.Protect & PAGE_GUARD)) return 0;
	return (const char *)p + n <= (const char *)mi.BaseAddress + mi.RegionSize;
}

static int r11_sun_ok(const DWORD *o)
{
	const float *m = (const float *)o + 6;
	if (!r11_readable(o, 72)) return 0;
	float zx = m[2], zy = m[6], zz = m[10], l = zx * zx + zy * zy + zz * zz;
	return (o[0] == SUN_VTABLE || o[0] == SHADOW_LIGHT_VTABLE) && l > 0.98f && l < 1.02f;
}

static void r11_sun_scan(void)
{
	MEMORY_BASIC_INFORMATION mi;
	size_t done = 0;

	if ((!R.sun_on && !R.mlr_replace) || (R.sun_obj && r11_sun_ok(R.sun_obj))) return;	/* (our lighting wants it too) */
	if (R.sun_obj) { R.sun_obj = NULL; R.sun_scanning = 0; }	/* gone (a mech's shadow light, the mech dead): look again */
	if (!R.sun_scanning) { R.sun_scanning = 1; R.sun_scan = (char *)0x10000; R.sun_obj = NULL; }
	if (!R.sun_scan) return;
	while (done < (24u << 20) && (ULONG_PTR)R.sun_scan < mem_top() && VirtualQuery(R.sun_scan, &mi, sizeof mi) == sizeof mi) {
		if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD)) {
			static DWORD buf[16384];		/* read by copies: a region may go while we look */
			char *p = mi.BaseAddress, *end = p + mi.RegionSize;
			while (p < end) {
				size_t n = (size_t)(end - p) < sizeof buf ? (size_t)(end - p) : sizeof buf, k;
				if (mlr_copy(buf, p, n))
					for (k = 0; k + 18 <= n / 4; k++)
						if (buf[k] == SUN_VTABLE || buf[k] == SHADOW_LIGHT_VTABLE) {
							const float *m = (const float *)(buf + k) + 6;
							float l = m[2] * m[2] + m[6] * m[6] + m[10] * m[10];
							if (l <= 0.98f || l >= 1.02f) continue;
							R.sun_obj = (DWORD *)(p + k * 4);
							R.sun_scan = NULL;
							say("d3d11: the sun (%s) at %p, shining along %.3f %.3f %.3f",
							    buf[k] == SUN_VTABLE ? "MLR's infinite light" : "a shadow light", (void *)R.sun_obj, m[2], m[6], m[10]);
							return;
						}
				p += n == sizeof buf && p + n < end ? n - 72 : n;	/* overlapping: an object across two copies */
			}
			done += mi.RegionSize;
		}
		R.sun_scan = (char *)mi.BaseAddress + mi.RegionSize;
	}
	if ((ULONG_PTR)R.sun_scan >= mem_top() || done == 0) {
		say("d3d11: no sun found - no sun shadows this mission");
		R.sun_scan = NULL;
	}
}

/* Towards the sun in the camera's space (x right, y up, z ahead); 0 if unknown.
 * The camera's cameraToWorld is at +0x80 in its object (the same layout). */
static int r11_sun_view(float *out)
{
	const float *c, *l;
	float tx, ty, tz;
	if (!R.sun_obj || !r11_sun_ok(R.sun_obj) || !(c = r11_view())) return 0;
	l = (const float *)R.sun_obj + 6;
	tx = l[2]; ty = -l[6]; tz = l[10];
	if (*(const DWORD *)R.sun_obj == SHADOW_LIGHT_VTABLE && R.shadowlight_turn) { tx = -tx; tz = -tz; }	/* a shadow light's bearing runs the other way (ICity: the game's sunlit faces were our shaded ones, 6 December) */	/* its height from the light's z axis, its bearing the other way round: the sky's
						 * glow, the lit fronts and the shaded slopes of the game's own picture agree
						 * (3 December, with the world no longer mirrored) */
	out[0] = (tx * c[0] + ty * c[4] + tz * c[8]) * R.sun_flip;
	out[1] = tx * c[1] + ty * c[5] + tz * c[9];
	out[2] = (tx * c[2] + ty * c[6] + tz * c[10]) * R.sun_flipz;
	if (R.frame % 600 == 1) say("d3d11: towards the sun in view space %.2f %.2f %.2f (camera ahead %.2f %.2f %.2f)",
				    out[0], out[1], out[2], c[2], c[6], c[10]);
	return 1;
}

static unsigned long r11_frames(void) { return R.frame; }	/* (for ddraw.c's view distance) */

#define MLR_WATER_VT MW4VT_MidLevelRenderer_MLR_I_TMesh		/* the class of MLR's flat meshes: water (Jungle's pond, the lakes) */

/* The control port's "r11 NAME VALUE" (research, same-moment comparisons): sun 0/1 (sun shadows),
 * strength F (how dark), ssao 0/1, debug N (ssao_debug's views), shadows 0/1 (MLR's casters). */
static int g_r11_dbg = -1, g_r11_allviews, g_r11_watercasts, g_r11_splfake, g_r11_spldump;
static void r11_ctl(const char *s)
{
	char name[32];
	float v;
	if (sscanf(s, "%31s %f", name, &v) != 2) return;
	if (!strcmp(name, "sun")) R.sun_on = v != 0;
	else if (!strcmp(name, "strength")) R.sun_strength = v;
	else if (!strcmp(name, "ssao")) R.ssao = v != 0;
	else if (!strcmp(name, "taps") && v >= 4 && v <= 12) R.ao_taps = (int)v;	/* ssao_taps */
	else if (!strcmp(name, "debug")) g_r11_dbg = (int)v;
	else if (!strcmp(name, "fogscale") && v >= 0.25f && v <= 10.0f) R.fog_scale = v;
	else if (!strcmp(name, "groundsharpen")) R.det_sharpen = v / 100.0f;
	else if (!strcmp(name, "unlit")) R.mlr_unlit = v != 0;
	else if (!strcmp(name, "lookupsun")) R.lookup_sun = v;
	else if (!strcmp(name, "relight")) R.shadow_relight = v != 0;
	else if (!strcmp(name, "sunturn")) R.shadowlight_turn = v != 0;	/* the game's unlit primitives drawn white (0: lit, as before) */	/* ground_sharpen, percent (< 0: the right half only) */
	else if (!strcmp(name, "shadows")) R.mlr_shadows = v != 0;
	else if (!strcmp(name, "terrainfine")) R.terrain_fine = v != 0;
	else if (!strcmp(name, "groundfog")) R.ground_fog = v != 0;
	else if (!strcmp(name, "detail") && v >= 0) R.det_strength = v / 100.0f;	/* ground_detail, percent */
	else if (!strcmp(name, "groundlight")) R.ground_light = v != 0;
	else if (!strcmp(name, "layerbias") && v >= 0) R.layer_bias = v / 1000.0f;
	else if (!strcmp(name, "soft") && v >= 0) R.soft = v;
	else if (!strcmp(name, "softdbg")) R.soft_dbg = (int)v;
	else if (!strcmp(name, "glow") && v >= 0) R.glow = v;
	else if (!strcmp(name, "litwindows") && v >= 0) R.lit_win = (int)v;	/* lit windows: strength (%), 0 off (masks made at upload: set it before a map loads) */
	else if (!strcmp(name, "lodboost")) R.lod_boost = v;	/* levels of detail: metres further out, 0 the game's own */	/* weapon glow: its brightness in the bloom, 0 off */	/* soft particles: the fade (m), 0 off */
	else if (!strcmp(name, "groundtint")) R.ground_tint = v != 0;
	else if (!strcmp(name, "groundlights")) R.ground_pl = v != 0;
	else if (!strcmp(name, "lookupshadows")) R.lookup_shadows = (int)v;
	else if (!strcmp(name, "splshadows")) R.spl_on = (int)v;
	else if (!strcmp(name, "pntshadows")) R.pnt_on = (int)v;
	else if (!strcmp(name, "pntallfaces")) R.pnt_allfaces = (int)v;
	else if (!strcmp(name, "drawfast")) g_r11_drawfast = v != 0;	/* research: the scene pass's normals the old way (0) */
	else if (!strcmp(name, "gbuffer") && R.gb_rtv) R.mlr_gbuffer = v != 0;	/* research: the G-buffer off (0: normals from the distances) */
	else if (!strcmp(name, "detailaniso")) { int k = v <= 0 ? 0 : v <= 2 ? 1 : v <= 4 ? 2 : 3; if (R.smp_det[k]) R.det_smp = k; }	/* detail_aniso: 0, 2, 4, 8 */
	else if (!strcmp(name, "vmcache")) {	/* research: the memory checks' regions kept across frames (1) or not (0) */
		g_vm_hooked = v != 0 && g_vm_installed;
		g_vm_seen = g_vm_gen; g_vm_r = g_vm_w; g_mlr_nok = g_mlr_last = g_mlr_next = 0;
		say("d3d11: memory checks' regions kept across frames: %s", g_vm_hooked ? "yes" : "no");
	}	/* research: every shape into all six faces (the face test off) */
	else if (!strcmp(name, "lamps")) g_lamps_on = v != 0;	/* street lamps (r11lamps.c) */
	else if (!strcmp(name, "lampsdraw")) g_lamps_inject = v != 0;
	else if (!strcmp(name, "splfake")) g_r11_splfake = (int)v;
	else if (!strcmp(name, "skyambient")) R.sky_amb = (int)v;
	else if (!strcmp(name, "beams")) R.beams = (int)v;
	else if (!strcmp(name, "blobs")) R.blobs = v != 0;
	else if (!strcmp(name, "sunfar") && R.fmap_srv) R.fmap_range = v >= R.smap_range * 1.2f ? v : 0;	/* the far sun map's reach (m), 0 off */
	else if (!strcmp(name, "spldump")) g_r11_spldump = 1;	/* research: the searchlight's next shadow map to d3d11-spl.pgm */	/* research: a searchlight beside the camera (r11_mlr_lights) */
	else if (!strcmp(name, "twoside")) R.twoside = v != 0;
	else if (!strcmp(name, "cutshadows")) R.cut_shadows = v != 0;
	else if (!strcmp(name, "lightmaps")) g_lightmaps_on = v != 0;	/* research: MLR's light maps (glows, searchlight cones, blob shadows) drawn by the game, or not */
	else if (!strcmp(name, "scenelights")) g_scene_lights_on = v != 0;	/* every light of the scene (0: only those on shapes drawn, as before) */
	else if (!strcmp(name, "allviews")) g_r11_allviews = v != 0;
	else if (!strcmp(name, "watercasts")) g_r11_watercasts = v != 0;	/* MLR's flat water meshes cast, as before */
	else if (!strcmp(name, "shcache")) g_r11_shc = (int)v;
	else if (!strcmp(name, "fxaa")) R.fxaa = v != 0;	/* FXAA in the composite */
	else if (!strcmp(name, "bloom") && v >= 0 && v <= 1) R.bloom = v;	/* bloom's strength, 0 off */
	else if (!strcmp(name, "gbfirst")) g_r11_gbfirst = v != 0;	/* research: the normal from the distances always (0), as before */	/* (2: each checked against the CPU's way, research) */	/* the shadow casters kept on the card (1) or turned by the CPU each frame (0) */
	else if (!strcmp(name, "replace") && R.mlr_replace && v >= 1 && v <= 4) R.mlr_replace = (int)v;	/* 2: ours left, the game's right; 3: the game's; 4: the game's, ours not drawn at all */	/* every view's shapes cast, as before 5 December */
	else { say("r11: no setting %s", name); return; }
	say("r11: %s = %g", name, v);
}

/* The shadow map from MLR's meshes: every triangle of every shape drawn this
 * frame, shape -> world -> camera (view) -> the map, on the CPU; drawn
 * depth-only. The shadow pass's state is set. 1 if drawn. */
struct r11_sout { const float *rows, *wrow; float *out; UINT n, max; };

/* A shape's bounding sphere in the world (centre w, radius; 0 if unreadable): its vertices' box in the shape's own
 * space, cached by shape (and its primitive count, against a freed and reused one), through its matrix M. A shape's
 * origin is no guide to where it lies - a city block's or a building's is far from its mesh, so culling by origins
 * left them out of every light's reach. */
#define R11_BS 4096
static struct { void *shape; int np; float c[3], r; } g_r11_bs[R11_BS];
static float r11_shape_sphere(void *shape, const float *M, float *w)
{
	void **prims;
	int np = mlr_shape_prims(shape, &prims), k, e, h;
	unsigned i = (unsigned)(((uintptr_t)shape >> 4) * 2654435761u) >> 20;
	float sc, *c, r = -1;
	if (np <= 0) return 0;
	for (h = 0; h < 16; h++, i = (i + 1) & (R11_BS - 1)) {
		if (g_r11_bs[i].shape == shape && g_r11_bs[i].np == np) { c = g_r11_bs[i].c; r = g_r11_bs[i].r; break; }
		if (!g_r11_bs[i].shape || g_r11_bs[i].shape == shape) {	/* new (or reused): its box */
			float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
			for (k = 0; k < np; k++) {
				const float *pv;
				const BYTE *ix;
				int nv, ni;
				if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni)) continue;
				for (e = 0; e < nv * 3; e++) {
					if (pv[e] < mn[e % 3]) mn[e % 3] = pv[e];
					if (pv[e] > mx[e % 3]) mx[e % 3] = pv[e];
				}
			}
			if (mn[0] > mx[0]) return 0;
			c = g_r11_bs[i].c;
			for (e = 0; e < 3; e++) c[e] = (mn[e] + mx[e]) * 0.5f;
			r = 0.5f * sqrtf((mx[0] - mn[0]) * (mx[0] - mn[0]) + (mx[1] - mn[1]) * (mx[1] - mn[1]) + (mx[2] - mn[2]) * (mx[2] - mn[2]));
			g_r11_bs[i].shape = shape; g_r11_bs[i].np = np; g_r11_bs[i].r = r;
			break;
		}
	}
	if (r < 0) return 0;	/* (the table full here: no cull) */
	for (e = 0; e < 3; e++) w[e] = M[e * 4] * c[0] + M[e * 4 + 1] * c[1] + M[e * 4 + 2] * c[2] + M[e * 4 + 3];
	sc = fmaxf(fmaxf(M[0] * M[0] + M[4] * M[4] + M[8] * M[8], M[1] * M[1] + M[5] * M[5] + M[9] * M[9]), M[2] * M[2] + M[6] * M[6] + M[10] * M[10]);
	return r * sqrtf(sc);
}

/* How far shape (sphere w, radius r) lies from world point P: 0 if P is inside it; with r 0 (unknown), 0. */
static float r11_sphere_gap(const float *w, float r, const float *P)
{
	float dx = w[0] - P[0], dy = w[1] - P[1], dz = w[2] - P[2];
	if (r <= 0) return 0;
	return fmaxf(sqrtf(dx * dx + dy * dy + dz * dz) - r, 0);
}

/* A shape's triangles into shadow maps' vertex buffers: for each output, view space -> its map (rows; wrow
 * its w row for a perspective map, NULL for 1), written at out from n, up to max vertices. The shape is
 * read and turned into view space once whatever the outputs (the sun's two maps, the searchlights'). */
static void r11_shape_outs(void *shape, const float *M, const float *c, struct r11_sout *o, int no)
{
	void **prims;
	int np = mlr_shape_prims(shape, &prims), k, t, e, h;
	for (k = 0; k < np; k++) {
		const float *pv;
		const BYTE *ix;
		int nv, ni, room = 0;
		for (h = 0; h < no; h++) if (o[h].n + 3 <= o[h].max) room = 1;
		if (!room) break;
		if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni) || ni < 3) continue;
		if (!R.cut_shadows) {	/* a cut-out (leaves): the map has no alpha test - a whole card would shadow
					 * its own fronds and those behind (Jungle's palms near black under the sun) */
			LPDIRECTDRAWSURFACE7 ps = mlr_prim_surface(prims[k]);
			struct r11_tex *tx = ps ? r11_texture(ps) : NULL;
			if (tx && tx->cut) continue;
		}
		if (!g_r11_watercasts && *(const DWORD *)prims[k] == MLR_WATER_VT) {	/* water (flat) casts no shadow: */
			float y0 = 0, y1 = 0;				/* a pond's sheet lay as a great dark square */
			for (e = 0; e < nv; e++) {
				const float *P = pv + e * 3;
				float y = M[4] * P[0] + M[5] * P[1] + M[6] * P[2];
				if (!e || y < y0) y0 = y;
				if (!e || y > y1) y1 = y;
			}
			if (y1 - y0 < 0.3f) { R.sh_water++; continue; }
		}
		for (t = 0; t + 2 < ni; t += 3) {
			float v[3][3];
			for (e = 0; e < 3; e++) {
				const float *P;
				float d[3];
				if (ix[t + e] >= nv) break;
				P = pv + ix[t + e] * 3;
				d[0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3] - c[3];
				d[1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7] - c[7];
				d[2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11] - c[11];
				v[e][0] = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
				v[e][1] = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
				v[e][2] = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
				if (v[e][2] < 3.0f && v[e][2] > -3.0f && v[e][0] * v[e][0] + v[e][1] * v[e][1] < 25.0f) break;	/* the cockpit */
			}
			if (e < 3) continue;
			for (h = 0; h < no; h++) {
				const float *r = o[h].rows, *w = o[h].wrow;
				float *q;
				if (o[h].n + 3 > o[h].max) continue;
				q = o[h].out + o[h].n * 4;
				for (e = 0; e < 3; e++, q += 4) {
					q[0] = r[0] * v[e][0] + r[1] * v[e][1] + r[2] * v[e][2] + r[3];
					q[1] = r[4] * v[e][0] + r[5] * v[e][1] + r[6] * v[e][2] + r[7];
					q[2] = r[8] * v[e][0] + r[9] * v[e][1] + r[10] * v[e][2] + r[11];
					q[3] = w ? w[0] * v[e][0] + w[1] * v[e][1] + w[2] * v[e][2] + w[3] : 1.0f;	/* (a searchlight's: perspective) */
				}
				o[h].n += 3;
			}
		}
	}
}

/* rows2, out2, n2: the far sun map's too, from the same vertices (NULL: none); rows NULL: only those */
static UINT r11_mlr_shadow_shape2(void *shape, const float *M, const float *c, const float *rows, const float *wrow, float *out, UINT n, UINT max,
				  const float *rows2, float *out2, UINT *n2)
{
	struct r11_sout o[2];
	int no = 0;
	if (rows) { o[no].rows = rows; o[no].wrow = wrow; o[no].out = out; o[no].n = n; o[no].max = max; no++; }
	if (rows2) { o[no].rows = rows2; o[no].wrow = NULL; o[no].out = out2; o[no].n = *n2; o[no].max = max; no++; }
	if (!no) return n;
	r11_shape_outs(shape, M, c, o, no);
	if (rows) n = o[0].n;
	if (rows2) *n2 = o[no - 1].n;
	return n;
}

/* A shape of the main view's own, not at the camera: what the scene is drawn from, and casts its
 * shadows. Another view's - the target display's 'Mech - has its own camera (its clipper's at
 * +0x44). One at the camera is the sky box (1 km across, 500 m up) or the pilot's cockpit shell:
 * until 5 December their shapes cast (only vertices within 3 m of the eye were left out), and the
 * sky box's walls darkened great squares of the ground, coming and going as the 'Mech turned. */
static int r11_main_view_shape(const float *M, const float *cc, const float *c)
{
	float dx = M[3] - c[3], dy = M[7] - c[7], dz = M[11] - c[11];
	if (g_r11_allviews) return 1;
	if (dx * dx + dy * dy + dz * dz < 4.0f) return 0;
	return cc && mlr_readable(cc, 0x74) && fabsf(cc[20] - c[3]) <= 0.5f && fabsf(cc[24] - c[7]) <= 0.5f && fabsf(cc[28] - c[11]) <= 0.5f;
}

/* MLR's shadow casters kept on the card ([d3d11] shadow_cache, on unless 0; r11 shcache 0/1 live). A shape's
 * triangles go once, in its own space, into a pool of vertices (each with its slot); each frame only its matrix
 * into the map - the near map's and the far map's rows times the view times its shapeToWorld - is written, and
 * the GPU turns them. A shape is known again by its primitives (their vertex and index arrays, counts, a few
 * vertices, cut-outs): anything else is a new one. A shape within a few metres of the eye (the cockpit, the
 * pod's own 'Mech, whose parts near the eye are left out by vertex) goes the old way, on the CPU, as does any
 * that will not fit; the pool and table start again when full. On the pods' i5-4590 the walk turning every
 * triangle each frame was 0.5 ms, 1.3 with the far map (BigCity, 24 December 2026). */
#define SHC_SLOTS 8192
#define SHC_VERTS (1u << 21)
static struct shc_ent { void *shape; DWORD key; UINT first, count; DWORD frame; BYTE nearm, farm; } g_shc[SHC_SLOTS];
static struct { int i; UINT first; } g_shc_ord[SHC_SLOTS];	/* the entries in the pool's order (an entry made again: its old place left) */
static int g_shc_nord, g_shc_used;
static UINT g_shc_top;					/* the pool's first free vertex */
static unsigned g_shc_built, g_shc_tris[2], g_shc_cpu;	/* (for the log: shapes put in, triangles drawn near / far from it, shapes the CPU's) */

static int r11_shc_make(void)
{
	D3D11_BUFFER_DESC bd;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	D3D11_SUBRESOURCE_DATA sd;
	ID3DBlob *b;
	static int failed;
	UINT k[2][4] = { { 0, 0, 0, 0 }, { 3, 0, 0, 0 } };
	int i;
	if (R.vs_shc) return 1;
	if (failed || !R.il_dbg) return 0;
	failed = 1;
	memset(&bd, 0, sizeof bd);
	bd.ByteWidth = SHC_VERTS * 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.shc_vb))) return 0;
	bd.ByteWidth = SHC_SLOTS * 6 * 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.shc_mb))) return 0;
	memset(&sv, 0, sizeof sv);
	sv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = SHC_SLOTS * 6;
	if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.shc_mb, &sv, &R.shc_srv))) return 0;
	memset(&bd, 0, sizeof bd);
	bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	for (i = 0; i < 2; i++) {
		memset(&sd, 0, sizeof sd);
		sd.pSysMem = k[i];
		if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, &sd, &R.shc_cb[i]))) return 0;
	}
	if (!(b = r11_compile("vs_shc", "vs_5_0"))) return 0;
	if (FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &R.vs_shc))) R.vs_shc = NULL;
	ID3D10Blob_Release(b);
	if (!R.vs_shc) return 0;
	failed = 0;
	say("d3d11: shadow casters kept on the card (%u vertices, %d shapes)", SHC_VERTS, SHC_SLOTS);
	return 1;
}

static void r11_shc_reset(void)
{
	memset(g_shc, 0, sizeof g_shc);
	g_shc_nord = g_shc_used = 0;
	g_shc_top = 0;
}

/* Whether a primitive casts: not a cut-out (leaves: the map has no alpha test, a whole card shadowed its own
 * fronds) unless cut_shadows, not flat water (a pond's sheet lay as a great dark square) unless watercasts. */
static int r11_prim_casts(void *prim, const float *M, const float *pv, int nv)
{
	if (!R.cut_shadows) {
		LPDIRECTDRAWSURFACE7 ps = mlr_prim_surface(prim);
		struct r11_tex *tx = ps ? r11_texture(ps) : NULL;
		if (tx && tx->cut) return 0;
	}
	if (!g_r11_watercasts && *(const DWORD *)prim == MLR_WATER_VT) {
		float y0 = 0, y1 = 0;
		int e;
		for (e = 0; e < nv; e++) {
			const float *P = pv + e * 3;
			float y = M[4] * P[0] + M[5] * P[1] + M[6] * P[2];
			if (!e || y < y0) y0 = y;
			if (!e || y > y1) y1 = y;
		}
		if (y1 - y0 < 0.3f) { R.sh_water++; return 0; }
	}
	return 1;
}

/* A shape as it is now, for knowing it again: its primitives' arrays and counts, three vertices each, which cast. */
static DWORD r11_shc_key(void *shape, const float *M)
{
	void **prims;
	int np = mlr_shape_prims(shape, &prims), k;
	DWORD h = 2166136261u ^ (DWORD)np;
	if (np <= 0) return 0;
	for (k = 0; k < np; k++) {
		const float *pv;
		const BYTE *ix;
		int nv, ni;
		DWORD w[8];
		int j;
		if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni)) { h = (h ^ 0xFFFFu) * 16777619u; continue; }
		w[0] = (DWORD)(uintptr_t)prims[k]; w[1] = (DWORD)(uintptr_t)pv; w[2] = (DWORD)nv; w[3] = (DWORD)(uintptr_t)ix; w[4] = (DWORD)ni;
		w[5] = ((const DWORD *)pv)[0] ^ ((const DWORD *)pv)[(nv / 2) * 3 + 1] ^ ((const DWORD *)pv)[(nv - 1) * 3 + 2];
		w[6] = ni >= 3 ? (DWORD)ix[0] | (DWORD)ix[ni / 2] << 8 | (DWORD)ix[ni - 1] << 16 : 0;
		w[7] = (DWORD)r11_prim_casts(prims[k], M, pv, nv);
		for (j = 0; j < 8; j++) h = (h ^ w[j]) * 16777619u;
	}
	return h ? h : 1;
}

/* The shape's entry, made (its triangles into the pool) if need be: -1 if it cannot be kept. */
static int r11_shc_get(void *shape, const float *M)
{
	unsigned i = (unsigned)(((uintptr_t)shape >> 4) * 2654435761u) >> 19, h;
	DWORD key;
	struct shc_ent *e = NULL;
	void **prims;
	int np, k, t, j;
	UINT n = 0;
	static float buf[65536 * 4];
	for (h = 0; h < 32; h++, i = (i + 1) & (SHC_SLOTS - 1))	/* known: looked at again every 8th frame (its slot's turn), else
								 * taken as it was - the looking was most of the walk's time */
		if (g_shc[i].shape == shape) { if ((R.frame + i) & 7) return (int)i; break; }
	i = (unsigned)(((uintptr_t)shape >> 4) * 2654435761u) >> 19;
	if (!(key = r11_shc_key(shape, M))) return -1;
	for (h = 0; h < 32; h++, i = (i + 1) & (SHC_SLOTS - 1)) {
		if (g_shc[i].shape == shape) { if (g_shc[i].key == key) return (int)i; e = &g_shc[i]; break; }	/* (changed: again, at the pool's end) */
		if (!g_shc[i].shape) { e = &g_shc[i]; break; }
	}
	if (!e || g_shc_used >= SHC_SLOTS * 3 / 4 || g_shc_nord >= SHC_SLOTS) return -1;	/* (full: the CPU's till the pool starts again) */
	np = mlr_shape_prims(shape, &prims);
	for (k = 0; k < np; k++) {			/* its casting triangles, each vertex in the shape's space with the slot */
		const float *pv;
		const BYTE *ix;
		int nv, ni;
		if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni) || ni < 3 || !r11_prim_casts(prims[k], M, pv, nv)) continue;
		for (t = 0; t + 2 < ni; t += 3) {
			if (ix[t] >= nv || ix[t + 1] >= nv || ix[t + 2] >= nv) continue;
			if (n + 3 > 65536) return -1;	/* (too big for one go: the CPU's) */
			for (j = 0; j < 3; j++) {
				const float *P = pv + ix[t + j] * 3;
				float *q = buf + (n + j) * 4;
				q[0] = P[0]; q[1] = P[1]; q[2] = P[2]; q[3] = (float)(e - g_shc);
			}
			n += 3;
		}
	}
	if (g_shc_top + n > SHC_VERTS) return -1;
	if (n) {
		D3D11_BOX box = { g_shc_top * 16, 0, 0, (g_shc_top + n) * 16, 1, 1 };
		ID3D11DeviceContext_UpdateSubresource(R.ctx, (ID3D11Resource *)R.shc_vb, 0, &box, buf, 0, 0);
	}
	if (!e->shape) g_shc_used++;
	e->shape = shape; e->key = key; e->first = g_shc_top; e->count = n; e->frame = 0;
	g_shc_top += n;
	if (g_shc_nord < SHC_SLOTS) { g_shc_ord[g_shc_nord].i = (int)(e - g_shc); g_shc_ord[g_shc_nord++].first = e->first; }
	g_shc_built++;
	return (int)(e - g_shc);
}

/* Its matrix into a map: rows (view space -> the map) times the view (c) times M (shape -> world), 3x4. */
static void r11_shc_mat(const float *M, const float *c, const float *r, float *o)
{
	float RV[3][3], t[3] = { M[3] - c[3], M[7] - c[7], M[11] - c[11] };
	int i, j;
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++) RV[i][j] = r[i * 4] * c[j * 4] + r[i * 4 + 1] * c[j * 4 + 1] + r[i * 4 + 2] * c[j * 4 + 2];
	for (i = 0; i < 3; i++) {
		for (j = 0; j < 3; j++) o[i * 4 + j] = RV[i][0] * M[j] + RV[i][1] * M[4 + j] + RV[i][2] * M[8 + j];
		o[i * 4 + 3] = RV[i][0] * t[0] + RV[i][1] * t[1] + RV[i][2] * t[2] + r[i * 4 + 3];
	}
}

/* A shape drawn from the pool this frame (its matrices written into m, the mapped slots): 0 if it goes the CPU's way. */
static int r11_shc_use(void *shape, const float *M, const float *c, const float *rows, const float *frows, float *m, int keep)
{
	float w[3], r;
	int i;
	struct shc_ent *e;
	if (!m) return 0;
	{	/* near the eye, or no bounds: the CPU's, with its per-vertex test */
		float eye[3] = { c[3], c[7], c[11] };
		r = r11_shape_sphere(shape, M, w);
		if (r <= 0 || r11_sphere_gap(w, r, eye) <= 8.0f) return 0;
	}
	if (keep && g_r11_shc == 3) return 0;		/* (research: the kept ones the CPU's) */
	if (keep) {					/* kept (out of view lately): as it was last seen */
		unsigned h, j = (unsigned)(((uintptr_t)shape >> 4) * 2654435761u) >> 19;
		for (h = 0, i = -1; h < 32; h++, j = (j + 1) & (SHC_SLOTS - 1)) if (g_shc[j].shape == shape) { i = (int)j; break; }
		if (i < 0) return 0;
	} else if ((i = r11_shc_get(shape, M)) < 0) return 0;
	e = &g_shc[i];
	if (e->frame == R.frame + 1) return 0;		/* drawn again this frame (one shape, many places: BigCity's street lamps,
							 * r11lamps.c): a slot has one matrix - the others the CPU's */
	e->frame = R.frame + 1;
	e->nearm = rows != NULL; e->farm = frows != NULL;
	if (rows) r11_shc_mat(M, c, rows, m + i * 24);
	if (frows) r11_shc_mat(M, c, frows, m + i * 24 + 12);
	return 1;
}

/* Research (r11 shcache 2): a shape from the pool against what the CPU's way makes of it now - its triangles
 * counted both ways, a difference logged (40 at most). */
static void r11_shc_check(void *shape, const float *M, const float *c, int keep)
{
	static float scratch[65536 * 4];
	static int told;
	struct r11_sout o;
	unsigned h, j = (unsigned)(((uintptr_t)shape >> 4) * 2654435761u) >> 19;
	int i = -1;
	float w[3], r, eye[3] = { c[3], c[7], c[11] };
	void **pp;
	int np = mlr_shape_prims(shape, &pp);
	if (told >= 40) return;
	for (h = 0; h < 32; h++, j = (j + 1) & (SHC_SLOTS - 1)) if (g_shc[j].shape == shape) { i = (int)j; break; }
	if (i < 0) return;
	o.rows = c; o.wrow = NULL; o.out = scratch; o.n = 0; o.max = 65536;	/* (any rows: only the count) */
	{ float id[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; o.rows = id; r11_shape_outs(shape, M, c, &o, 1); }
	if (o.n == g_shc[i].count) return;
	r = r11_shape_sphere(shape, M, w);
	told++;
	say("mlr: shadow cache check: shape %p (vt %08lX)%s: the pool %u vertices, the CPU's %u; %d primitives; %.1f m from the eye (radius %.1f), key %08lX now %08lX",
	    shape, (unsigned long)*(const DWORD *)shape, keep ? " kept" : "", g_shc[i].count, o.n, np, r11_sphere_gap(w, r, eye), r,
	    (unsigned long)g_shc[i].key, (unsigned long)r11_shc_key(shape, M));
}

/* The pool's shapes drawn this frame into the map bound (to_far: the far map's matrices): runs of the pool's order. */
static unsigned r11_shc_draw(int to_far)
{
	UINT stride = 16, off = 0, first = 0, count = 0;
	unsigned tris = 0;
	int k;
	if (!R.vs_shc || !g_shc_nord) return 0;
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.shc_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_shc, NULL, 0);
	ID3D11DeviceContext_VSSetShaderResources(R.ctx, 11, 1, &R.shc_srv);
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 7, 1, &R.shc_cb[to_far ? 1 : 0]);
	ID3D11DeviceContext_PSSetShader(R.ctx, NULL, NULL, 0);
	for (k = 0; k <= g_shc_nord; k++) {
		const struct shc_ent *e = k < g_shc_nord ? &g_shc[g_shc_ord[k].i] : NULL;
		int on = e && e->shape && e->count && e->first == g_shc_ord[k].first && e->frame == R.frame + 1 && (to_far ? e->farm : e->nearm);
		if (on && count && e->first == first + count) { count += e->count; continue; }	/* (the run goes on) */
		if (count) { ID3D11DeviceContext_Draw(R.ctx, count, first); tris += count / 3; count = 0; }
		if (on) { first = e->first; count = e->count; }
	}
	{ ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_VSSetShaderResources(R.ctx, 11, 1, &nul); }
	g_shc_tris[to_far ? 1 : 0] += tris;
	return tris;
}

/* The frame's MLR meshes from the sun into the shadow map (drawn here), and with frows into the far
 * map's buffer too (R.fmap_n vertices; r11_far_draw): one walk of the shapes for both - a second walk
 * cost 1-4 ms. The far map leaves out what lies within half the near map's reach (it casts there). */
static int r11_mlr_shadow(const float *rows, const float *frows)
{
	const float *c;
	D3D11_MAPPED_SUBRESOURCE m, m2;
	float *out, *out2 = NULL;
	float reach = R.smap_range + 200.0f, freach = R.fmap_range + 200.0f, skip = R.smap_range * 0.5f;
	UINT n = 0, n2 = 0, max = 600000, stride = 16, off = 0, base, base2;
	int i, kept = 0, skipped = 0, cached = 0;
	static void *set[4096];
	float *sm = NULL;			/* the pool's matrices, mapped (shadow_cache) */
	D3D11_MAPPED_SUBRESOURCE m3;
	unsigned ctris = 0;
	static DWORD told;

	R.fmap_ready = 0;
	if (!(c = r11_view())) return 0;
	/* The two vertex buffers as rings: written after the last frames' (NO_OVERWRITE), thrown away (DISCARD) only past
	 * half - each frame a DISCARD of the 9.6 MB buffers had the driver wait for a fresh copy: 16 ms a frame in a
	 * paced 10-minute match on the pods' R5 430 (24 December 2026) */
	if (g_mlrvb_pos > 300000) g_mlrvb_pos = 0;
	if (g_fmapvb_pos > 300000) g_fmapvb_pos = 0;
	base = g_mlrvb_pos; base2 = g_fmapvb_pos;
	if (FAILED(r11_map((ID3D11Resource *)R.mlr_vb, 0, base ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
	out = (float *)m.pData + (size_t)base * 4;
	max = 600000 - (base > base2 ? base : base2);
	if (R.shc_on && g_r11_shc && r11_shc_make()) {
		if (g_shc_used >= SHC_SLOTS * 3 / 4 || g_shc_top > SHC_VERTS - 65536 || g_shc_nord >= SHC_SLOTS - 64) r11_shc_reset();	/* (full: start again) */
		if (SUCCEEDED(r11_map((ID3D11Resource *)R.shc_mb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m3))) sm = m3.pData;
	}
	if (frows && SUCCEEDED(r11_map((ID3D11Resource *)R.fmap_vb, 0, base2 ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m2))) out2 = (float *)m2.pData + (size_t)base2 * 4;
	mlr_regions_forget();				/* (the frame's shapes, read again at its end: some may be gone) */
	R.sh_water = 0;
	if (R.frame >= 1800 && R.frame < 1803 && cfg_int("d3d11", "shape_survey", 0)) {	/* research (9 Dec 2026): shapes whose primitive lists hold
		 * entries that are not readable (colours, 0xFF00BB00): which classes, how many */
		int i, k, told = 0, bad = 0;
		for (i = 0; i < g_mlr_nshapes && told < 16; i++) {
			void **prims;
			int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims), nbad = 0;
			for (k = 0; k < np; k++) if (!mlr_readable(prims[k], 4)) nbad++;
			if (!nbad) continue;
			bad++;
			if (told++ < 16) {
				const DWORD *sh = g_mlr_shapes[i].shape;
				say("d3d11: shape survey: shape %p vtable %08lX, %d primitives, %d unreadable: %08lX %08lX %08lX %08lX; +0x10 %08lX +0x1C %08lX",
				    (void *)sh, (unsigned long)sh[0], np, nbad, (unsigned long)(np > 0 ? (DWORD)prims[0] : 0), (unsigned long)(np > 1 ? (DWORD)prims[1] : 0),
				    (unsigned long)(np > 2 ? (DWORD)prims[2] : 0), (unsigned long)(np > 3 ? (DWORD)prims[3] : 0), (unsigned long)sh[4], (unsigned long)sh[7]);
			}
		}
		say("d3d11: shape survey: %d of %d shapes this frame have unreadable primitives", bad, g_mlr_nshapes);
	}
	for (i = 0; i < g_mlr_nshapes && n + 3 <= max; i++) {
		const float *M = g_mlr_shapes[i].m;
		float dd = (M[3] - c[3]) * (M[3] - c[3]) + (M[7] - c[7]) * (M[7] - c[7]) + (M[11] - c[11]) * (M[11] - c[11]);
		int to_far = out2 && dd >= skip * skip;
		if (out2 && !to_far) skipped++;
		if (!r11_main_view_shape(M, g_mlr_shapes[i].clipper, c)) continue;
		if (r11_shc_use(g_mlr_shapes[i].shape, M, c, rows, to_far ? frows : NULL, sm, 0)) { cached++; if (g_r11_shc == 2) r11_shc_check(g_mlr_shapes[i].shape, M, c, 0); continue; }
		g_shc_cpu++;
		n = r11_mlr_shadow_shape2(g_mlr_shapes[i].shape, M, c, rows, NULL, out, n, max, to_far ? frows : NULL, out2, to_far ? &n2 : NULL);
	}
	if (g_mlr_keep_on && g_mlr_nkeep) {		/* (the frame's shapes in a set: a kept one looked for among them was
						 * a walk of all of them for each - ~400 x 400 a frame) */
		memset(set, 0, sizeof set);
		for (i = 0; i < g_mlr_nshapes; i++) {
			unsigned h = (unsigned)(((uintptr_t)g_mlr_shapes[i].shape >> 4) * 2654435761u) >> 20;
			while (set[h]) h = (h + 1) & 4095;
			set[h] = g_mlr_shapes[i].shape;
		}
	}
	for (i = 0; g_mlr_keep_on && i < g_mlr_nkeep && n + 3 <= max; i++) {	/* out of view lately: casters still */
		const float *M = g_mlr_keep[i].m;
		float dx = M[3] - c[3], dy = M[7] - c[7], dz = M[11] - c[11], dd = dx * dx + dy * dy + dz * dz;
		int nearm = dd <= reach * reach, to_far = out2 && dd >= skip * skip && dd <= freach * freach;
		if (!nearm && !to_far) continue;
		if (!r11_main_view_shape(M, g_mlr_keep[i].clipper, c)) continue;
		{
			unsigned h = (unsigned)(((uintptr_t)g_mlr_keep[i].shape >> 4) * 2654435761u) >> 20;
			while (set[h] && set[h] != g_mlr_keep[i].shape) h = (h + 1) & 4095;
			if (set[h]) continue;		/* (drawn this frame) */
		}
		mlr_fresh_begin();
		if (mlr_keep_ok(g_mlr_keep[i].shape)) {
			if (r11_shc_use(g_mlr_keep[i].shape, M, c, nearm ? rows : NULL, to_far ? frows : NULL, sm, 1)) {
				kept++; cached++;
				if (g_r11_shc == 2) r11_shc_check(g_mlr_keep[i].shape, M, c, 1);
				g_mlr_fresh = 0;
				continue;
			}
			n = r11_mlr_shadow_shape2(g_mlr_keep[i].shape, M, c, nearm ? rows : NULL, NULL, out, n, max, to_far ? frows : NULL, out2, to_far ? &n2 : NULL);
			kept++;
		}
		g_mlr_fresh = 0;
	}
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.mlr_vb, 0);
	if (sm) ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.shc_mb, 0);
	if (out2) { ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.fmap_vb, 0); R.fmap_n = n2; R.fmap_base = base2; R.fmap_ready = 1; g_fmapvb_pos = base2 + n2; }
	g_mlrvb_pos = base + n;
	R.fmap_shc = sm && cached;		/* (the far map draws the pool's too: r11_far_draw) */
	if (sm && cached) ctris = r11_shc_draw(0);
	R.mlr_tris = n / 3 + ctris;
	if (GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: the shadow map from %d shapes and %d kept ones (of %d), %u triangles; %d water pieces left out; the far map %u triangles (%d shapes near left out)",
		    g_mlr_nshapes, kept, g_mlr_nkeep, n / 3 + ctris, R.sh_water, n2 / 3, skipped);
		if (R.shc_on) {
			say("mlr: shadow casters on the card: %d shapes, %u vertices kept; %u put in, %u drawn by the CPU in the last 10 s; this frame %d of them, %u triangles near",
			    g_shc_used, g_shc_top, g_shc_built, g_shc_cpu, cached, ctris);
			g_shc_built = g_shc_cpu = 0;
		}
	}
	if (!n) return ctris > 0;
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.mlr_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_dbg, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, NULL, NULL, 0);
	ID3D11DeviceContext_Draw(R.ctx, n, base);
	return 1;
}

/* A searchlight's shadows ([d3d11] searchlight_shadows): the projected light nearest the camera (r11_mlr_lights
 * picks it and its view -> map rows: a perspective view from it along its axis, its cone and range) casts
 * from the frame's MLR meshes into a depth map of its own, drawn before the scene; mlr_pl looks its light up
 * there. Its owner's parts (shapes within 10 m of it) are left out: the light is inside its 'Mech. The
 * pod's own 'Mech is not drawn, so its light would cast from the eye; a night bot match showed one light,
 * another 'Mech's (30-500 m away, 50 degrees down). 1 if drawn (the caller binds its targets again). */
static int r11_spl_make(void)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_DEPTH_STENCIL_VIEW_DESC dv;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	static int failed;
	int i;
	if (R.spl_srv) return 1;
	if (failed || !R.rs_shadow || !R.ds_shadow || !R.smp_cmp || !R.vs_dbg || !R.il_dbg || !R.mlr_vb) return 0;
	memset(&td, 0, sizeof td);
	td.Width = td.Height = R.spl_size; td.MipLevels = 1; td.ArraySize = R.spl_max;
	td.Format = DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count = 1;
	td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	memset(&dv, 0, sizeof dv);
	dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY; dv.Texture2DArray.ArraySize = 1;
	memset(&sv, 0, sizeof sv);
	sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	sv.Texture2DArray.MipLevels = 1; sv.Texture2DArray.ArraySize = R.spl_max;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.spl_tex))
	    || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.spl_tex, &sv, &R.spl_srv))) {
		say("d3d11: no searchlight shadow maps");
		failed = 1;
		return 0;
	}
	for (i = 0; i < R.spl_max; i++) {
		dv.Texture2DArray.FirstArraySlice = i;
		if (FAILED(ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.spl_tex, &dv, &R.spl_dsv[i]))) {
			say("d3d11: no searchlight shadow map %d", i);
			ID3D11ShaderResourceView_Release(R.spl_srv); R.spl_srv = NULL;
			failed = 1;
			return 0;
		}
	}
	say("d3d11: searchlight shadows from %d maps of %dx%d", R.spl_max, R.spl_size, R.spl_size);
	return 1;
}

static int r11_spl_pass(void)
{
	const float *c;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT v;
	ID3D11ShaderResourceView *nul = NULL;
	struct r11_sout o[4], use[4];
	UINT seg, stride = 16, off = 0, n = 0;
	int i, j, k, idx[4], skipped = 0, culled = 0;
	static DWORD told;
	if (!R.spl_on || R.spl_n <= 0 || !R.spl_srv || !g_mlr_nshapes || !(c = r11_view())) return 0;
	if (FAILED(r11_map((ID3D11Resource *)R.mlr_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
	seg = 600000 / R.spl_n / 3 * 3;			/* the buffer shared out among the maps */
	g_mlrvb_pos = 600000;				/* (all of it in use: the sun's ring starts again, DISCARD) */
	for (j = 0; j < R.spl_n; j++) {
		o[j].rows = R.spl_rows[j]; o[j].wrow = R.spl_rows[j] + 12;
		o[j].out = (float *)m.pData + (size_t)j * seg * 4; o[j].n = 0; o[j].max = seg;
	}
	for (i = 0; i < g_mlr_nshapes; i++) {
		const float *M = g_mlr_shapes[i].m;
		int nu = 0;
		if (!r11_main_view_shape(M, g_mlr_shapes[i].clipper, c)) continue;
		float bw[3], br = 0;
		int bs = 0;
		for (j = 0; j < R.spl_n; j++) {
			float dx = M[3] - R.spl_w[j][0], dy = M[7] - R.spl_w[j][1], dz = M[11] - R.spl_w[j][2], dd = dx * dx + dy * dy + dz * dz;
			if (dd < 100.0f) { skipped++; continue; }	/* its own 'Mech */
			if (!bs) { br = r11_shape_sphere(g_mlr_shapes[i].shape, M, bw); bs = 1; }
			if (r11_sphere_gap(bw, br, R.spl_w[j]) > R.spl_range[j]) { culled++; continue; }	/* beyond its reach */
			if (g_r11_splfake == 1 && !j && (M[3] - c[3]) * (M[3] - c[3]) + (M[7] - c[7]) * (M[7] - c[7]) + (M[11] - c[11]) * (M[11] - c[11]) < 100.0f) { skipped++; continue; }	/* (r11 splfake: the pod's) */
			idx[nu] = j; use[nu++] = o[j];
		}
		if (!nu) continue;
		r11_shape_outs(g_mlr_shapes[i].shape, M, c, use, nu);
		for (k = 0; k < nu; k++) o[idx[k]].n = use[k].n;
	}
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.mlr_vb, 0);
	for (j = 0; j < R.spl_n; j++) n += o[j].n;
	if (GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: searchlight shadows: %d maps, %u triangles (%u %u %u %u), %d of their own shapes left out, %d beyond reach",
		    R.spl_n, n / 3, o[0].n / 3, R.spl_n > 1 ? o[1].n / 3 : 0, R.spl_n > 2 ? o[2].n / 3 : 0, R.spl_n > 3 ? o[3].n / 3 : 0, skipped, culled);
	}
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 12, 1, &nul);
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = v.Height = (float)R.spl_size; v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, R.rs_shadow);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_shadow, 0);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.mlr_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_dbg, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, NULL, NULL, 0);
	for (j = 0; j < R.spl_n; j++) {
		ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, R.spl_dsv[j]);
		ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.spl_dsv[j], D3D11_CLEAR_DEPTH, 1.0f, 0);
		if (o[j].n) ID3D11DeviceContext_Draw(R.ctx, o[j].n, (UINT)j * seg);
	}
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	if (g_r11_spldump) {	/* research (r11 spldump): the map as a picture, near dark, far light, nothing white */
		D3D11_TEXTURE2D_DESC td;
		ID3D11Texture2D *st = NULL;
		D3D11_MAPPED_SUBRESOURCE sm;
		g_r11_spldump = 0;
		ID3D11Texture2D_GetDesc(R.spl_tex, &td);
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (SUCCEEDED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &st))) {
			ID3D11DeviceContext_CopyResource(R.ctx, (ID3D11Resource *)st, (ID3D11Resource *)R.spl_tex);
			if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &sm))) {
				char path[MAX_PATH];
				FILE *f;
				float zmin = 1;
				UINT x, y;
				for (y = 0; y < td.Height; y++) for (x = 0; x < td.Width; x++) { float z = ((const float *)((const BYTE *)sm.pData + y * sm.RowPitch))[x]; if (z < zmin) zmin = z; }
				snprintf(path, sizeof path, "%sd3d11-spl.pgm", g_dir);
				if ((f = fopen(path, "wb"))) {
					fprintf(f, "P5 %u %u 255\n", td.Width, td.Height);
					for (y = 0; y < td.Height; y++) for (x = 0; x < td.Width; x++) {
						float z = ((const float *)((const BYTE *)sm.pData + y * sm.RowPitch))[x];
						fputc(z >= 1 ? 255 : (int)(230 * fminf(fmaxf((z - zmin) / fmaxf(1 - zmin, 1e-6f), 0), 1)), f);
					}
					fclose(f);
					say("d3d11: the searchlight's shadow map to %s (depth from %.5f), %u triangles", path, zmin, n / 3);
				}
				ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)st, 0);
			}
			ID3D11Texture2D_Release(st);
		}
	}
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 12, 1, &R.spl_srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 1, 1, &R.smp_cmp);
	return 1;
}

/* The sun's orthographic view (view space -> map: x, y in -1..1, z in 0..1) covering the view frustum
 * from z0 to z1 metres, with casters up to 150 m on the sun's side. */
static void r11_sun_rows(const float *cp, float z0, float z1, float *rows)
{
	float L[3] = { cp[16], cp[17], cp[18] }, d[3], up[3] = { 0, 1, 0 }, ax[3], ay[3];
	float tx = 1.0f / cp[0], ty = 1.0f / cp[1], mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
	float hx, hy, cx, cy, zr, zmin;
	int i, k;

	d[0] = -L[0]; d[1] = -L[1]; d[2] = -L[2];
	if (fabsf(d[1]) > 0.99f) { up[0] = 1; up[1] = 0; }
	ax[0] = up[1] * d[2] - up[2] * d[1]; ax[1] = up[2] * d[0] - up[0] * d[2]; ax[2] = up[0] * d[1] - up[1] * d[0];
	hx = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
	for (k = 0; k < 3; k++) ax[k] /= hx;
	ay[0] = d[1] * ax[2] - d[2] * ax[1]; ay[1] = d[2] * ax[0] - d[0] * ax[2]; ay[2] = d[0] * ax[1] - d[1] * ax[0];
	for (i = 0; i < 8; i++) {			/* the frustum's corners, z0 to z1 */
		float z = (i & 4) ? z1 : z0, P[3], q[3];
		P[0] = ((i & 1) ? tx : -tx) * z; P[1] = ((i & 2) ? ty : -ty) * z; P[2] = z;
		q[0] = P[0] * ax[0] + P[1] * ax[1] + P[2] * ax[2];
		q[1] = P[0] * ay[0] + P[1] * ay[1] + P[2] * ay[2];
		q[2] = P[0] * d[0] + P[1] * d[1] + P[2] * d[2];
		for (k = 0; k < 3; k++) { if (q[k] < mn[k]) mn[k] = q[k]; if (q[k] > mx[k]) mx[k] = q[k]; }
	}
	hx = (mx[0] - mn[0]) * 0.5f; cx = (mx[0] + mn[0]) * 0.5f;
	hy = (mx[1] - mn[1]) * 0.5f; cy = (mx[1] + mn[1]) * 0.5f;
	zmin = mn[2] - 150.0f;				/* casters on the sun's side of the frustum */
	zr = mx[2] - zmin;
	for (k = 0; k < 3; k++) { rows[k] = ax[k] / hx; rows[4 + k] = ay[k] / hy; rows[8 + k] = d[k] / zr; }
	rows[3] = -cx / hx; rows[7] = -cy / hy; rows[11] = -zmin / zr;
}

/* The far map ([d3d11] sun_far_range): the sun's view of the frustum from 85% of the near map's reach
 * to sun_far_range, from MLR's meshes (r11_mlr_shadow wrote them, rows from r11_sun_rows). Its texels
 * are coarser (2048 over ~3 km: 1.5 m); out there they are a few pixels. Sets cp[64..79]. */
static void r11_far_draw(float *cp, const float *rows)
{
	D3D11_VIEWPORT v;
	ID3D11ShaderResourceView *nul = NULL;
	UINT stride = 16, off = 0;
	uint32_t t0 = qpc_us();
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 16, 1, &nul);
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, R.fmap_dsv);
	ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.fmap_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	if (R.fmap_n || R.fmap_shc) {
		v.TopLeftX = 0; v.TopLeftY = 0; v.Width = v.Height = (float)R.fmap_size; v.MinDepth = 0; v.MaxDepth = 1;
		ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
		ID3D11DeviceContext_RSSetState(R.ctx, R.rs_shadow);
		ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_shadow, 0);
		ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
		ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
		ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.fmap_vb, &stride, &off);
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_dbg, NULL, 0);
		ID3D11DeviceContext_PSSetShader(R.ctx, NULL, NULL, 0);
		if (R.fmap_n) ID3D11DeviceContext_Draw(R.ctx, R.fmap_n, R.fmap_base);
		if (R.fmap_shc) r11_shc_draw(1);
	}
	R.t_far_us += qpc_us() - t0;
	memcpy(cp + 64, rows, 12 * sizeof *rows);
	cp[76] = 1.0f; cp[77] = R.smap_range; cp[78] = R.fmap_range; cp[79] = 1.0f / R.fmap_size;
}

/* The frame's opaque triangles drawn again, from the sun, into the shadow
 * map: an orthographic view along the sun's light covering the view frustum
 * out to sun_map_range. Sets cp[22..35] (map on, texel, the view-to-map rows). */
static void r11_shadow_pass(float *cp)
{
	float rows[12], frows[12], sc[20];
	int to_far = R.fmap_range > 0 && R.fmap_srv && R.fmap_vb;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT v;
	UINT stride = 32, off = 0;
	ID3D11ShaderResourceView *lastsrv = (ID3D11ShaderResourceView *)1;
	float lastat = -1;
	int i, ok = 0;

	r11_sun_rows(cp, 1.0f, R.smap_range, rows);
	if (to_far) r11_sun_rows(cp, R.smap_range * 0.85f, R.fmap_range, frows);
	R.fmap_ready = 0;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, R.smap_dsv);
	ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.smap_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = v.Height = (float)R.smap_size; v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, R.rs_shadow);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_shadow, 0);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.vb, &stride, &off);
	ID3D11DeviceContext_IASetIndexBuffer(R.ctx, R.ib, DXGI_FORMAT_R16_UINT, 0);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_shadow, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_shadow, NULL, 0);
	ID3D11DeviceContext_VSSetConstantBuffers(R.ctx, 2, 1, &R.cbs);
	ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 2, 1, &R.cbs);
	sc[0] = 2.0f / R.w; sc[1] = -2.0f / R.h; sc[2] = cp[0]; sc[3] = cp[1];
	memcpy(sc + 4, rows, sizeof rows);
	{ uint32_t t0 = qpc_us(); ok = R.mlr_shadows && g_mlr_nshapes && r11_mlr_shadow(rows, to_far ? frows : NULL); R.t_us[1] += qpc_us() - t0; R.t_sh[to_far] += qpc_us() - t0; R.t_shn[to_far]++; i = ok ? R.nsh : 0; }	/* drawn from MLR's meshes */
	for (; i < R.nsh; i++) {
		float at = R.sh[i].atest;
		if (at != lastat) {
			sc[16] = at; sc[17] = R.sh[i].aref; sc[18] = sc[19] = 0;
			if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cbs, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
			memcpy(m.pData, sc, sizeof sc);
			ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cbs, 0);
			lastat = at;
		}
		if (at > 0.5f && R.sh[i].srv != lastsrv) {
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &R.sh[i].srv);
			if (R.sh[i].smp) ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.sh[i].smp);
			lastsrv = R.sh[i].srv;
		}
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, R.sh[i].topo);
		if (R.sh[i].indexed) ID3D11DeviceContext_DrawIndexed(R.ctx, R.sh[i].count, R.sh[i].first, R.sh[i].base);
		else ID3D11DeviceContext_Draw(R.ctx, R.sh[i].count, R.sh[i].base);
	}
	if (to_far && R.fmap_ready) r11_far_draw(cp, frows);	/* (MLR's meshes only) */
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cp[22] = 1.0f;
	cp[23] = 1.0f / R.smap_size;
	memcpy(cp + 24, rows, sizeof rows);
}

/* Research: MLR's meshes drawn by us, textured and lit by the sun, with our
 * own depth, over the picture - where they match the game's, the chain from
 * a primitive to its texture is right. */
/* MLR's drawing constants (b3): the fog, and the colours of MLR's ambient
 * light (vtable 0x6F8584) and sun (0x6F853C), from the last shape's lights. */
#define POINT_LIGHT_VTABLE MW4VT_MidLevelRenderer_MLRPointLight	/* MLRPointLight: +0x80 inner radius, +0x84 outer */
#define PROJECT_LIGHT_VTABLE MW4VT_MidLevelRenderer_MLRProjectLight	/* a projected light (a searchlight): +0x84 range, +0xAC its cone's angle */
#define SPOT_LIGHT_VTABLE MW4VT_MidLevelRenderer_MLRSpotLight	/* MLRSpotLight: a point light (+0x80, +0x84) lit only within its spread of its z axis -
					 * +0x90 the spread (half the cone, 45 degrees by default), +0x94 its tangent, +0x98 its cosine
					 * (LightVertex 0x4C6EA0: lit where the direction's dot with the axis is above it) */

/* Point lights' shadows ([d3d11] point_shadows): the point (and spot) lights nearest the camera - weapon flashes,
 * explosions, lamps, 3-80 m reach - each cast from the frame's MLR meshes into a cube of six perspective maps
 * (point_shadow_size, 512) in a texture array (t17), drawn just before our scene; mlr_pl looks each one's light
 * up there (mlr_cubevis). The faces are the view space's axes (PFX/PFY/PFZ in the shaders), a little wider than
 * 90 degrees (PNT_T) so their filtering meets; near 1 m, far the light's reach. Shapes within 6 m of the light
 * are left out (a muzzle flash is inside its 'Mech), and those beyond its reach + 30 m. */
#define PNT_T 0.95f
static const float PNT_X[6][3] = { { 0, 0, -1 }, { 0, 0, 1 }, { 1, 0, 0 }, { 1, 0, 0 }, { 1, 0, 0 }, { -1, 0, 0 } };
static const float PNT_Y[6][3] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };
static const float PNT_Z[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

/* Whether a sphere (its centre d from the light, in view space; radius r) reaches into face f's frustum: inside
 * all four side planes (|T x| <= z, |T y| <= z), a plane's normal (z -+ T x) / sqrt(1 + T^2). Most shapes fall in
 * one or two of a light's six faces; writing each into all six cost ~2.8 ms a frame with lights about. */
static int r11_pnt_face_hit(const float *d, float r, int f)
{
	const float *X = PNT_X[f], *Y = PNT_Y[f], *Z = PNT_Z[f];
	float z = Z[0] * d[0] + Z[1] * d[1] + Z[2] * d[2];
	float x = PNT_T * (X[0] * d[0] + X[1] * d[1] + X[2] * d[2]);
	float y = PNT_T * (Y[0] * d[0] + Y[1] * d[1] + Y[2] * d[2]);
	float m = -r * 1.3793f;		/* sqrt(1 + 0.95^2) */
	return z - x >= m && z + x >= m && z - y >= m && z + y >= m;
}

static void r11_pnt_face(const float *P, float out, int f, float *S)
{
	const float (*X)[3] = PNT_X, (*Y)[3] = PNT_Y, (*Z)[3] = PNT_Z;
	float nr = 1.0f, fa = out / (out - nr), fb = -nr * out / (out - nr);
	int k;
	for (k = 0; k < 3; k++) {
		S[k] = X[f][k] * PNT_T; S[4 + k] = Y[f][k] * PNT_T;
		S[8 + k] = Z[f][k] * fa; S[12 + k] = Z[f][k];
	}
	S[3] = -(X[f][0] * P[0] + X[f][1] * P[1] + X[f][2] * P[2]) * PNT_T;
	S[7] = -(Y[f][0] * P[0] + Y[f][1] * P[1] + Y[f][2] * P[2]) * PNT_T;
	S[15] = -(Z[f][0] * P[0] + Z[f][1] * P[1] + Z[f][2] * P[2]);
	S[11] = S[15] * fa + fb;
}

static int r11_pnt_make(void)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_DEPTH_STENCIL_VIEW_DESC dv;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv;
	D3D11_BUFFER_DESC bd;
	static int failed;
	int i;
	if (R.pnt_srv) return 1;
	if (failed || !R.rs_shadow || !R.ds_shadow || !R.smp_cmp || !R.vs_dbg || !R.il_dbg) return 0;
	memset(&td, 0, sizeof td);
	td.Width = td.Height = R.pnt_size; td.MipLevels = 1; td.ArraySize = 6 * R.pnt_max;
	td.Format = DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count = 1;
	td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	memset(&dv, 0, sizeof dv);
	dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY; dv.Texture2DArray.ArraySize = 1;
	memset(&sv, 0, sizeof sv);
	sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	sv.Texture2DArray.MipLevels = 1; sv.Texture2DArray.ArraySize = 6 * R.pnt_max;
	memset(&bd, 0, sizeof bd);
	bd.ByteWidth = 300000 * 16; bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.pnt_tex))
	    || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.pnt_tex, &sv, &R.pnt_srv))
	    || FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.pnt_vb))) {
		say("d3d11: no point light shadow maps");
		if (R.pnt_srv) { ID3D11ShaderResourceView_Release(R.pnt_srv); R.pnt_srv = NULL; }
		failed = 1;
		return 0;
	}
	for (i = 0; i < 6 * R.pnt_max; i++) {
		dv.Texture2DArray.FirstArraySlice = i;
		if (FAILED(ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource *)R.pnt_tex, &dv, &R.pnt_dsv[i]))) {
			say("d3d11: no point light shadow map %d", i);
			ID3D11ShaderResourceView_Release(R.pnt_srv); R.pnt_srv = NULL;
			failed = 1;
			return 0;
		}
	}
	say("d3d11: point light shadows from %d cubes of 6 x %dx%d", R.pnt_max, R.pnt_size, R.pnt_size);
	return 1;
}

static int r11_pnt_pass(void)
{
	const float *c;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT v;
	ID3D11ShaderResourceView *nul = NULL;
	struct r11_sout o[24], use[24];
	UINT seg, stride = 16, off = 0, n = 0;
	int i, j, h, k, idx[24], nf, skipped = 0, drawn = 0, facesk = 0;
	static DWORD told;
	if (!R.pnt_on || R.pnt_n <= 0 || !R.pnt_srv || !R.pnt_vb || !g_mlr_nshapes || !(c = r11_view())) return 0;
	if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.pnt_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
	nf = R.pnt_n * 6;
	seg = 300000 / nf / 3 * 3;
	for (j = 0; j < nf; j++) {
		o[j].rows = R.pnt_rows[j / 6][j % 6]; o[j].wrow = R.pnt_rows[j / 6][j % 6] + 12;
		o[j].out = (float *)m.pData + (size_t)j * seg * 4; o[j].n = 0; o[j].max = seg;
	}
	for (i = 0; i < g_mlr_nshapes; i++) {
		const float *M = g_mlr_shapes[i].m;
		int nu = 0;
		float bw[3], br = 0;
		int bs = 0;
		for (j = 0; j < R.pnt_n; j++) {
			float dx = M[3] - R.pnt_w[j][0], dy = M[7] - R.pnt_w[j][1], dz = M[11] - R.pnt_w[j][2], dd = dx * dx + dy * dy + dz * dz;
			if (dd < 36.0f) { skipped++; continue; }	/* its own 'Mech (a muzzle flash), its lamp */
			if (!bs) { br = r11_shape_sphere(g_mlr_shapes[i].shape, M, bw); bs = 1; }
			if (br <= 0 || r11_sphere_gap(bw, br, R.pnt_w[j]) > R.pnt_reach[j] - 30.0f) continue;	/* beyond its reach (unknown size: left out) */
			{	/* the faces it reaches into (r11_pnt_face_hit): its centre's offset from the light, in view space */
				float w0 = bw[0] - R.pnt_w[j][0], w1 = bw[1] - R.pnt_w[j][1], w2 = bw[2] - R.pnt_w[j][2], d[3];
				d[0] = w0 * c[0] + w1 * c[4] + w2 * c[8];
				d[1] = w0 * c[1] + w1 * c[5] + w2 * c[9];
				d[2] = w0 * c[2] + w1 * c[6] + w2 * c[10];
				for (h = 0; h < 6; h++)
					if (!R.pnt_allfaces && !r11_pnt_face_hit(d, br, h)) facesk++;
					else { idx[nu] = j * 6 + h; use[nu++] = o[j * 6 + h]; }
			}
		}
		if (!nu || !r11_main_view_shape(M, g_mlr_shapes[i].clipper, c)) continue;
		drawn++;
		r11_shape_outs(g_mlr_shapes[i].shape, M, c, use, nu);
		for (k = 0; k < nu; k++) o[idx[k]].n = use[k].n;
	}
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.pnt_vb, 0);
	for (j = 0; j < nf; j++) n += o[j].n;
	if (GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: point light shadows: %d cubes, %u triangles from %d shapes, %d of their own left out, %d shape-faces culled", R.pnt_n, n / 3, drawn, skipped, facesk);
		for (j = 0; j < R.pnt_n; j++) {
			float dx = R.pnt_w[j][0] - c[3], dy = R.pnt_w[j][1] - c[7], dz = R.pnt_w[j][2] - c[11];
			say("mlr:   cube %d: light %d, %.1f m from the camera, reach %.0f m", j, R.pnt_slot[j], sqrtf(dx * dx + dy * dy + dz * dz), R.pnt_reach[j] - 30.0f);
		}
	}
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 17, 1, &nul);
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = v.Height = (float)R.pnt_size; v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, R.rs_shadow);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_shadow, 0);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.pnt_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_dbg, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, NULL, NULL, 0);
	for (j = 0; j < nf; j++) {
		ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, R.pnt_dsv[j]);
		ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.pnt_dsv[j], D3D11_CLEAR_DEPTH, 1.0f, 0);
		if (o[j].n) ID3D11DeviceContext_Draw(R.ctx, o[j].n, (UINT)j * seg);
	}
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 17, 1, &R.pnt_srv);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 1, 1, &R.smp_cmp);
	return 1;
}

/* The frame's point and projected lights, in view space: position, inner
 * radius; colour, 1 / (outer - inner); for a cone its axis and cosine.
 * Candidates: the lights of the shapes drawn this frame, and (scene_lights)
 * every light of the scene (mlr.c's Adept lights); when there are more than
 * max, those whose reach comes nearest the camera. MLR's falloff (0x48B9F0) is
 * linear, 1 inside the inner radius, 0 past the outer. */
static int r11_mlr_lights(float *lp, float *lc, float *ld, int max)
{
	enum { NC = 160 };
	static const float *cand[NC];
	static float score[NC];
	const float *c;
	int j, k, nc = 0, n = 0, nscene = 0;
	static DWORD told;
	R.spl_n = R.pnt_n = 0;
	if (!(c = r11_view())) return 0;
	if (g_r11_splfake) {	/* research (r11 splfake 1): a searchlight 6 m right of the camera and 10 m up, aimed ahead and down (the pod's own 'Mech left out of its casters, as an owner's) - shadows to look at */
		/* 4: three at once - 2's; 25 m left, 12 up, 30 ahead, aimed right and down; 40 ahead, 30 up, aimed down and back (several searchlights' shadows) */
		static const float place[4][6] = {
			{ 6, 10, 0, -0.45f, -0.55f, 0.7f }, { 30, 15, 40, -0.85f, -0.35f, -0.1f },
			{ -25, 12, 30, 0.7f, -0.5f, 0.2f }, { 0, 30, 40, 0.1f, -0.9f, -0.35f } };
		static float F[3][0xB0 / 4];
		float a[3], l;
		int e, h, first = g_r11_splfake == 2 ? 1 : g_r11_splfake == 4 ? 1 : 0, last = g_r11_splfake == 4 ? 3 : first;
		if (g_r11_splfake == 5) {	/* 5: a point light 8 m right of the camera, 8 m down, 15 m ahead, 80 m reach - down in the street, lighting the buildings about */
			static float Q[0xB0 / 4];
			*(DWORD *)Q = POINT_LIGHT_VTABLE;
			Q[2] = 2.0f; Q[3] = Q[4] = Q[5] = 1.0f; Q[32] = 2; Q[33] = 80;
			for (e = 0; e < 3; e++) Q[9 + e * 4] = c[e * 4 + 3] + 8 * c[e * 4] - 8 * c[e * 4 + 1] + 15 * c[e * 4 + 2];
			cand[nc] = Q; score[nc++] = -1000;
			last = first - 1;	/* (no searchlight) */
		}
		for (h = first; h <= last; h++) {
			float *G = F[h - first];
			*(DWORD *)G = PROJECT_LIGHT_VTABLE;
			G[3] = G[4] = G[5] = 1.0f; G[33] = 200; G[43] = 1.0472f;
			for (e = 0; e < 3; e++) {
				G[9 + e * 4] = c[e * 4 + 3] + place[h][0] * c[e * 4] + place[h][1] * c[e * 4 + 1] + place[h][2] * c[e * 4 + 2];
				a[e] = place[h][3] * c[e * 4] + place[h][4] * c[e * 4 + 1] + place[h][5] * c[e * 4 + 2];
			}
			l = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
			for (e = 0; e < 3; e++) G[8 + e * 4] = a[e] / l;
			cand[nc] = G; score[nc++] = -1000 + h;
		}
	}
	for (j = 0; j < g_mlr_nflight + (g_scene_lights_on ? g_scene_nlight : 0) && nc < NC; j++) {
		const float *L;
		float d[3], dd, out;
		DWORD vt;
		if (j < g_mlr_nflight) L = (const float *)g_mlr_flight[j];
		else {
			const DWORD *A = g_scene_light[j - g_mlr_nflight];
			if (!mlr_readable(A, 0x18)) continue;
			L = (const float *)A[4];	/* Adept::FiniteLight +0x10: its MLR light */
		}
		if (!mlr_readable(L, 0x9C)) continue;	/* (a spot light's size; the others are larger) */
		vt = *(const DWORD *)L;
		if (vt == POINT_LIGHT_VTABLE || vt == SPOT_LIGHT_VTABLE) {
			out = L[33];
			if (!(out > L[32] && L[32] >= 0 && out < 10000) || !(L[2] > 1e-4f)) continue;	/* (a flash fading out: intensity 0) */
			if (vt == SPOT_LIGHT_VTABLE && !(L[38] > -0.99f && L[38] < 0.9999f)) continue;
		} else if (vt == PROJECT_LIGHT_VTABLE && mlr_readable(L, 0xB0)) {
			out = L[33];
			if (!(out > 1 && out < 10000) || !(L[43] > 0.01f && L[43] < 3.1f)) continue;
		} else continue;
		for (k = 0; k < nc && cand[k] != L; k++) ;
		if (k < nc) continue;		/* (on a shape's list and in the scene's) */
		d[0] = L[9] - c[3]; d[1] = L[13] - c[7]; d[2] = L[17] - c[11];
		dd = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (dd > out + 1000.0f) continue;
		cand[nc] = L;
		score[nc++] = dd - out;		/* how far from the camera its light ends: < 0, the camera is in it */
		if (j >= g_mlr_nflight && nscene++ < 4 && GetTickCount() - told > 10000)
			say("mlr: scene light not on a drawn shape: %s, reach %.0f-%.0f m, colour %.2f %.2f %.2f x %.2f, %.0f m away",
				vt == POINT_LIGHT_VTABLE ? "point" : vt == SPOT_LIGHT_VTABLE ? "spot" : "projected", L[32], out, L[3], L[4], L[5], L[2], dd);
	}
	while (n < max && nc > 0) {
		const float *L;
		float d[3], ax[3], in, out, cone = -2;
		DWORD vt;
		int b = 0;
		for (k = 1; k < nc; k++) if (score[k] < score[b]) b = k;
		L = cand[b];
		cand[b] = cand[--nc]; score[b] = score[nc];
		vt = *(const DWORD *)L;
		if (vt == POINT_LIGHT_VTABLE) { in = L[32]; out = L[33]; }
		else if (vt == SPOT_LIGHT_VTABLE) { in = L[32]; out = L[33]; cone = L[38]; }
		else { in = 0; out = L[33]; cone = cosf(L[43] * 0.5f); }
		d[0] = L[9] - c[3]; d[1] = L[13] - c[7]; d[2] = L[17] - c[11];
		lp[n * 4] = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
		lp[n * 4 + 1] = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
		lp[n * 4 + 2] = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
		lp[n * 4 + 3] = in;
		lc[n * 4] = L[3] * (vt == PROJECT_LIGHT_VTABLE ? 1.0f : L[2]);
		lc[n * 4 + 1] = L[4] * (vt == PROJECT_LIGHT_VTABLE ? 1.0f : L[2]);
		lc[n * 4 + 2] = L[5] * (vt == PROJECT_LIGHT_VTABLE ? 1.0f : L[2]);
		lc[n * 4 + 3] = 1.0f / (out - in);
		ax[0] = L[8]; ax[1] = L[12]; ax[2] = L[16];	/* the light's z axis in the world */
		ld[n * 4] = ax[0] * c[0] + ax[1] * c[4] + ax[2] * c[8];
		ld[n * 4 + 1] = ax[0] * c[1] + ax[1] * c[5] + ax[2] * c[9];
		ld[n * 4 + 2] = ax[0] * c[2] + ax[1] * c[6] + ax[2] * c[10];
		ld[n * 4 + 3] = cone;
		if ((vt == POINT_LIGHT_VTABLE || vt == SPOT_LIGHT_VTABLE) && R.pnt_on && R.pnt_n < R.pnt_max && out >= 3 && out <= 80) {	/* the nearest point lights cast (r11_pnt_pass) */
			int h;
			for (h = 0; h < 6; h++) r11_pnt_face(lp + n * 4, out, h, R.pnt_rows[R.pnt_n][h]);
			R.pnt_w[R.pnt_n][0] = L[9]; R.pnt_w[R.pnt_n][1] = L[13]; R.pnt_w[R.pnt_n][2] = L[17];
			R.pnt_reach[R.pnt_n] = out + 30.0f;
			R.pnt_slot[R.pnt_n++] = n;
		}
		if (vt == PROJECT_LIGHT_VTABLE && R.spl_n < R.spl_max && R.spl_on) {	/* the nearest searchlights cast (r11_spl_pass) */
			const float *P = lp + n * 4;
			float z[3] = { ld[n * 4], ld[n * 4 + 1], ld[n * 4 + 2] }, x[3], y[3], l, t, fa, fb, nr = 1.5f;
			l = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
			if (l > 1e-4f && out > nr * 2) {
				float *S = R.spl_rows[R.spl_n];
				for (k = 0; k < 3; k++) z[k] /= l;
				if (fabsf(z[1]) < 0.99f) { x[0] = z[2]; x[1] = 0; x[2] = -z[0]; }	/* up x z */
				else { x[0] = 0; x[1] = -z[2]; x[2] = z[1]; }
				l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
				for (k = 0; k < 3; k++) x[k] /= l;
				y[0] = z[1] * x[2] - z[2] * x[1]; y[1] = z[2] * x[0] - z[0] * x[2]; y[2] = z[0] * x[1] - z[1] * x[0];
				t = 1.0f / tanf(fminf(L[43] * 0.5f + 0.05f, 1.4f));	/* its cone, a little more */
				fa = out / (out - nr); fb = -nr * out / (out - nr);
				for (k = 0; k < 3; k++) {
					S[k] = x[k] * t; S[4 + k] = y[k] * t;
					S[8 + k] = z[k] * fa; S[12 + k] = z[k];
				}
				S[3] = -(x[0] * P[0] + x[1] * P[1] + x[2] * P[2]) * t;
				S[7] = -(y[0] * P[0] + y[1] * P[1] + y[2] * P[2]) * t;
				S[15] = -(z[0] * P[0] + z[1] * P[1] + z[2] * P[2]);
				S[11] = S[15] * fa + fb;
				R.spl_w[R.spl_n][0] = L[9]; R.spl_w[R.spl_n][1] = L[13]; R.spl_w[R.spl_n][2] = L[17];
				R.spl_range[R.spl_n] = out;
				R.spl_slot[R.spl_n++] = n;
			}
		}
		if (vt == PROJECT_LIGHT_VTABLE && GetTickCount() - told > 10000)
			say("mlr: projected light %p at %.2f %.2f %.2f in view, axis %.2f %.2f %.2f, range %.0f m (+0x80 %.2f, +0x88 %.4f), cone %.0f deg",
			    (const void *)L, lp[n * 4], lp[n * 4 + 1], lp[n * 4 + 2], ld[n * 4], ld[n * 4 + 1], ld[n * 4 + 2], out, L[32], L[34], L[43] * 57.29578f);
		n++;
	}
	if ((n || g_scene_nlight) && GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: %d point/projected lights lit by us (+%d unused); shapes' lights %d, scene's %d live (%d new to us this frame, %d lost)",
			n, nc, g_mlr_nflight, g_scene_nlight, nscene, g_scene_lost);
		say("mlr: light maps: %u calls, %u primitives in the last 10 s%s", g_lm_calls, g_lm_prims, g_lightmaps_on ? "" : " (not drawn)");
		g_lm_calls = g_lm_prims = 0;
		{	/* the kinds of light about, the shapes' and the scene's */
			int kp = 0, ks = 0, kj = 0, ko = 0;
			for (j = 0; j < g_mlr_nflight + g_scene_nlight; j++) {
				const DWORD *A = j < g_mlr_nflight ? g_mlr_flight[j]
					: mlr_readable(g_scene_light[j - g_mlr_nflight], 0x18) ? (const DWORD *)((const DWORD *)g_scene_light[j - g_mlr_nflight])[4] : NULL;
				if (!mlr_readable(A, 4)) continue;
				if (*A == POINT_LIGHT_VTABLE) kp++; else if (*A == SPOT_LIGHT_VTABLE) ks++; else if (*A == PROJECT_LIGHT_VTABLE) kj++; else ko++;
			}
			say("mlr: lights by kind: point %d, spot %d, projected %d, other %d", kp, ks, kj, ko);
		}
	}
	return n;
}

/* MLRLookUpLight (MLRLight::Make's type 5, vtable 0x6F6F28): the sun of BigCity, Cantina, Factory... times a
 * map of baked shadows. MapOrigin +0x80 (x, y, z), ZoneSize +0x8C (x, z, m), MapSize +0x9C (zones in x, z),
 * ShadowIntensity +0xA8 (its intensity in shadow, 0.5 by default; +8 in the sun), the zones +0xAC (pointers,
 * z-major; each 256 x 256 bits, 32 bytes a row, a row a step in z; bit 0x80 >> (u & 7) of byte u >> 3; set: in
 * the sun). The game looks a vertex up (0x492A80) at its world (zones x * zone x - origin x - x, the same in z):
 * counted from the map's far corner. Our copy of the map, as a texture, for the shaders (mlr_baked). 1 if made. */
static int r11_lookup_grid(const BYTE *L)
{
	int nx, nz, w, h, x, z, r, b, lit = 0;
	const BYTE *const *zones;
	float zx, zz, in, si;
	BYTE *px;
	D3D11_TEXTURE2D_DESC td;
	D3D11_SUBRESOURCE_DATA sd;
	if (L == R.lk_obj && mlr_readable(L, 0xB0) && *(const void *const *)(L + 0xAC) == R.lk_zones) return R.lk_ok;	/* (a new map's light can land where the last one was) */
	R.lk_obj = L; R.lk_zones = mlr_readable(L, 0xB0) ? *(const void *const *)(L + 0xAC) : NULL; R.lk_ok = 0;
	if (R.lk_srv) { ID3D11ShaderResourceView_Release(R.lk_srv); R.lk_srv = NULL; }
	if (R.lk_tex) { ID3D11Texture2D_Release(R.lk_tex); R.lk_tex = NULL; }
	if (!mlr_readable(L, 0xB0)) return 0;
	nx = *(const int *)(L + 0x9C); nz = *(const int *)(L + 0xA0);
	zx = *(const float *)(L + 0x8C); zz = *(const float *)(L + 0x90);
	in = *(const float *)(L + 8); si = *(const float *)(L + 0xA8);
	zones = *(const BYTE *const *const *)(L + 0xAC);
	if (nx < 1 || nz < 1 || nx > 32 || nz > 32 || !(zx > 0.1f && zx < 1e5f) || !(zz > 0.1f && zz < 1e5f) || !mlr_readable(zones, (size_t)nx * nz * 4)) {
		say("d3d11: the look-up sun's baked shadows unreadable (%d x %d zones of %.1f x %.1f m)", nx, nz, zx, zz);
		return 0;
	}
	w = nx * 256; h = nz * 256;
	if (!(px = malloc((size_t)w * h))) return 0;
	for (z = 0; z < nz; z++) for (x = 0; x < nx; x++) {
		const BYTE *Z = zones[z * nx + x];
		if (!mlr_readable(Z, 0x2000)) { free(px); say("d3d11: the look-up sun's baked shadows: zone %d, %d unreadable", x, z); return 0; }
		for (r = 0; r < 256; r++) for (b = 0; b < 256; b++) {
			BYTE on = (Z[r * 32 + (b >> 3)] & (0x80 >> (b & 7))) ? 255 : 0;
			px[(size_t)(z * 256 + r) * w + x * 256 + b] = on; lit += on != 0;
		}
	}
	memset(&td, 0, sizeof td);
	td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8_UNORM; td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	sd.pSysMem = px; sd.SysMemPitch = w; sd.SysMemSlicePitch = 0;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, &sd, &R.lk_tex))
	    || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource *)R.lk_tex, NULL, &R.lk_srv))) {
		free(px);
		say("d3d11: no texture for the look-up sun's baked shadows");
		return 0;
	}
	free(px);
	R.lk_c[0] = nx * zx - *(const float *)(L + 0x80); R.lk_c[1] = nz * zz - *(const float *)(L + 0x88);
	R.lk_c[2] = 1.0f / (nx * zx); R.lk_c[3] = 1.0f / (nz * zz);
	R.lk_c[4] = in > 1e-4f ? fminf(fmaxf(si / in, 0.0f), 1.0f) : 1.0f;
	say("d3d11: the look-up sun's baked shadows: %d x %d zones of %.1f x %.1f m (%.2f m a cell), origin %.1f %.1f, %.0f%% in shadow, there %.2f of the sun",
	    nx, nz, zx, zz, zx / 256, *(const float *)(L + 0x80), *(const float *)(L + 0x88), 100.0 - 100.0 * lit / ((double)w * h), R.lk_c[4]);
	return R.lk_ok = 1;
}

/* The 'Mechs' blob shadows ([d3d11] blob_shadows): each 'Mech carries an MLRShadowLight (vtable 0x6F6CE4) at
 * its feet - +0x80 inner radius (5-6 m), +0x84 outer (8-9 m), +0x88 1 / (outer - inner), +8 its darkness
 * (0.4), its z axis the sun's - that the game draws as a light map on its ground. Those are not drawn in
 * replace mode, and the sun's shadow map has the 'Mechs' real shadows only within its reach: so the blobs on
 * our ground (ps_mlr_ground) beyond it (fading in from 3/4 of it) - and everywhere without it (night). */
static void r11_blobs(float *o)
{
	const float *c = r11_view();
	int j, n = 0;
	float reach = R.sun_mapped ? (R.fmap_on ? R.fmap_range : R.smap_range) : 0;
	memset(o, 0, (4 + 64) * sizeof *o);
	if (!R.blobs || !c) return;
	for (j = 0; j < g_mlr_nflight + g_scene_nlight && n < 8; j++) {
		const float *S;
		float d[3], dd, fade;
		int k;
		if (j < g_mlr_nflight) S = (const float *)g_mlr_flight[j];
		else {
			const DWORD *A = g_scene_light[j - g_mlr_nflight];
			if (!mlr_readable(A, 0x18)) continue;
			S = (const float *)A[4];
		}
		if (!mlr_readable(S, 0xA4) || *(const DWORD *)S != SHADOW_LIGHT_VTABLE) continue;
		if (!(S[32] > 0.5f && S[33] > S[32] && S[33] < 50 && S[2] > 0.01f && S[2] <= 1)) continue;
		d[0] = S[9] - c[3]; d[1] = S[13] - c[7]; d[2] = S[17] - c[11];
		dd = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (g_r11_splfake == 3 && dd < 15) {	/* research (r11 splfake 3): the pod's own blob, 60 m ahead on the level, drawn whatever the reach */
			float fx = c[2], fz = c[10], fl = sqrtf(fx * fx + fz * fz);
			if (fl > 1e-3f) { d[0] += 60 * fx / fl; d[2] += 60 * fz / fl; }
			dd = 1e9f;
		}
		fade = dd > 1e8f ? 1 : reach > 0 ? fminf(fmaxf((dd - reach * 0.75f) / (reach * 0.25f), 0), 1) : 1;
		if (fade <= 0 || (dd > 2500 && dd < 1e8f)) continue;
		for (k = 0; k < n; k++) {	/* (on a shape's list and in the scene's) */
			const float *q = o + 4 + k * 4;
			float v0 = d[0] * c[0] + d[1] * c[4] + d[2] * c[8], v2 = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
			if (fabsf(q[0] - v0) < 0.01f && fabsf(q[2] - v2) < 0.01f) break;
		}
		if (k < n) continue;
		o[4 + n * 4] = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
		o[4 + n * 4 + 1] = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
		o[4 + n * 4 + 2] = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
		o[4 + n * 4 + 3] = S[32];
		o[36 + n * 4] = 1.0f / (S[33] - S[32]);
		o[36 + n * 4 + 1] = S[2] * fade;
		n++;
	}
	o[0] = (float)n;
	{
		static DWORD told;
		if (GetTickCount() - told > 10000) { told = GetTickCount(); say("mlr: blob shadows: %d drawn (beyond %.0f m)", n, reach * 0.75f); }
	}
}

static void r11_mlr_consts(void)
{
	D3D11_MAPPED_SUBRESOURCE fm;
	DWORD fc = R.rs[D3DRENDERSTATE_FOGCOLOR];
	D3D11_VIEWPORT vp;
	UINT nvp = 1;
	float fx = 1, fy = 1;
	float f[24 + 16 * 12 + 12 + 20 + 72 + 12 + 4 + 64 + 8 + 4] = { ((fc >> 16) & 255) / 255.0f, ((fc >> 8) & 255) / 255.0f, (fc & 255) / 255.0f, 1,
			R.fog_a, R.fog_b / (1.0f + (R.fog_scale - 1.0f) * far_share()), R.fog_b < 0 ? 1.0f : 0.0f, 0,	/* (fog_scale: its distances stretched) */
			0.6f, 0.6f, 0.6f, 0, 0.5f, 0.5f, 0.5f, 0 };
	int j, sun = 0, amb = 0;
	const BYTE *lk = NULL;
	for (j = 0; j < g_mlr_nlight; j++) {
		const float *L = (const float *)g_mlr_light[j];
		DWORD vt;
		if (!mlr_readable(L, 0x18)) continue;
		vt = *(const DWORD *)L;
		if (vt == MW4VT_MidLevelRenderer_MLRAmbientLight || vt == SUN_VTABLE || vt == LOOKUP_SUN_VTABLE) {
			int is_sun = vt != MW4VT_MidLevelRenderer_MLRAmbientLight;
			float *o = f + (is_sun ? 12 : 8);
			if (is_sun) { if (sun) continue; sun = 1; } else amb = 1;
			o[0] = L[3] * L[2]; o[1] = L[4] * L[2]; o[2] = L[5] * L[2];
			if (vt == LOOKUP_SUN_VTABLE) lk = (const BYTE *)L;
			if (vt == LOOKUP_SUN_VTABLE) { o[0] *= R.lookup_sun; o[1] *= R.lookup_sun; o[2] *= R.lookup_sun; }	/* (the game multiplies it by a map of baked shadows; ours come from the shadow map: 1) */
		}
	}
	if (amb && !sun) f[12] = f[13] = f[14] = 0;	/* no sun (a night map): the ambient only */
	memcpy(R.lt, f + 8, 3 * sizeof(float)); memcpy(R.lt + 4, f + 12, 3 * sizeof(float)); R.lt_ok = amb || sun;
	{
		static DWORD told;
		static int nsun, nnone;
		if (sun) nsun++; else nnone++;
		if (GetTickCount() - told > 10000) {
			told = GetTickCount();
			say("mlr: lights: ambient %.3f %.3f %.3f, sun %.3f %.3f %.3f (sun in %d of %d)", f[8], f[9], f[10], f[12], f[13], f[14], nsun, nsun + nnone);
			nsun = nnone = 0;
		}
	}
	/* pixel -> view: x = (2 px / w - 1) / fx * z, y = (1 - 2 py / h) / fy * z (MLR's projection) */
	if (r11_main_clipper()) {
		const float *P = (const float *)((const BYTE *)r11_main_clipper() + 0x74);
		if (P[0] > 0.1f && P[5] > 0.1f) { fx = 2 * P[0]; fy = 2 * P[5]; }
	}
	ID3D11DeviceContext_RSGetViewports(R.ctx, &nvp, &vp);
	if (!nvp || vp.Width < 1) { vp.Width = (float)R.w; vp.Height = (float)R.h; vp.TopLeftX = vp.TopLeftY = 0; }
	f[16] = 2.0f / (vp.Width * fx); f[17] = (-1.0f - 2.0f * vp.TopLeftX / vp.Width) / fx;
	f[18] = -2.0f / (vp.Height * fy); f[19] = (1.0f + 2.0f * vp.TopLeftY / vp.Height) / fy;
	if (R.mlr_lights) f[20] = (float)r11_mlr_lights(f + 24, f + 24 + 64, f + 24 + 128, 16);
	r11_fog_consts(f + 24 + 16 * 12);
	if (R.spl_n > 0 && r11_spl_make()) {	/* the searchlights' shadows (mlr_splvis; their maps drawn after these, r11_spl_pass) */
		float *o = f + 24 + 16 * 12 + 12 + 20;
		int j;
		memcpy(o, R.spl_rows, sizeof R.spl_rows);
		for (j = 0; j < 4; j++) o[64 + j] = j < R.spl_n ? (float)R.spl_slot[j] : -1.0f;
		o[68] = (float)R.spl_n; o[69] = 1.0f / R.spl_size; o[70] = R.spl_on == 2 ? 1.0f : 0.0f;
	} else R.spl_n = 0;
	if (R.pnt_n > 0 && r11_pnt_make()) {	/* the point lights' shadows (mlr_cubevis; their cubes drawn after these, r11_pnt_pass) */
		float *o = f + 24 + 16 * 12 + 12 + 20 + 72 + 12 + 4 + 64;
		int j;
		for (j = 0; j < 4; j++) o[j] = j < R.pnt_n ? (float)R.pnt_slot[j] : -1.0f;
		o[4] = (float)R.pnt_n; o[5] = 1.0f / R.pnt_size; o[6] = R.pnt_on == 2 ? 1.0f : 0.0f; o[7] = PNT_T;
	} else R.pnt_n = 0;
	if (R.lit_win) {	/* lit windows: warm, as strong as the night is dark (the sun's colour: 0.95-1 by day, 0.3-0.45 at night - the moon) */
		float *o = f + 24 + 16 * 12 + 12 + 20 + 72 + 12 + 4 + 64 + 8, sl = (f[12] + f[13] + f[14]) / 3;
		float night = fminf(fmaxf((0.75f - sl) / 0.25f, 0), 1) * R.lit_win / 100.0f;
		o[0] = 1.0f * night; o[1] = 0.78f * night; o[2] = 0.45f * night; o[3] = night > 0 ? 1.0f : 0.0f;
	}
	r11_blobs(f + 24 + 16 * 12 + 12 + 20 + 72 + 12);
	if (R.sky_amb > 0) {	/* sky_ambient: the ambient's colour facing up - the fog's (the sky's) hue, half white, brighter by the share -
				 * and facing down - a warm bounce from the ground, darker by it; on the level, as before */
		const float *c = r11_view();
		float *o = f + 24 + 16 * 12 + 12 + 20 + 72, k = fminf(R.sky_amb, 90) / 100.0f, y = 0.3f * f[0] + 0.59f * f[1] + 0.11f * f[2], g[3] = { 1.06f, 0.98f, 0.9f };
		int e;
		if (c) {
			o[0] = c[4]; o[1] = c[5]; o[2] = c[6]; o[3] = 1;
			for (e = 0; e < 3; e++) {
				o[4 + e] = (y > 0.03f ? 0.5f + 0.5f * fminf(fmaxf(f[e] / y, 0.5f), 1.6f) : 1.0f) * (1 + k);
				o[8 + e] = g[e] * (1 - k);
			}
		}
	}
	R.lk_cur = lk && R.lookup_shadows && r11_lookup_grid(lk);
	if (R.lk_cur) {	/* the look-up sun's baked shadows (mlr_baked) */
		const float *c = r11_view();
		float *o = f + 24 + 16 * 12 + 12;
		if (c) {
			o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = c[3];
			o[4] = c[8]; o[5] = c[9]; o[6] = c[10]; o[7] = c[11];
			memcpy(o + 8, R.lk_c, 4 * sizeof(float));
			o[12] = R.lk_c[4]; o[13] = 1; o[14] = R.lookup_shadows >= 2 ? 1.0f : 0.0f; o[15] = R.lookup_shadows == 3 ? 1.0f : 0.0f;
			o[17] = R.lk_post ? 1.0f : 0.0f; o[18] = R.sun_strength;
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 13, 1, &R.lk_srv);
			ID3D11DeviceContext_PSSetSamplers(R.ctx, 4, 1, &R.smp_clamp);
		}
	}
	if (!R.mlr_lights) { f[8] = f[9] = f[10] = 0.6f; f[12] = f[13] = f[14] = 0.5f; }
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cbf, 0, D3D11_MAP_WRITE_DISCARD, 0, &fm))) {
		memcpy(fm.pData, f, sizeof f);
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cbf, 0);
	}
}

#include "r11grass.c"

/* The textures our drawing of MLR's world used this frame: in replace mode
 * a draw of the game's is left out only if its texture is one of them - what
 * we could not draw (a primitive whose texture is not in MLR's pool) stays
 * the game's. */
#define R11_SURFS 1024
#define R11_SURF_GENS 4
static LPDIRECTDRAWSURFACE7 g_drawn_surf[R11_SURFS], g_drawn_old[R11_SURF_GENS][R11_SURFS];	/* this frame's; the last few's */
static int g_drawn_gen;
static int g_ndrawn_surf;

static void r11_surf_drawn(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & (R11_SURFS - 1), k;
	for (k = 0; k < R11_SURFS; k++, h = (h + 1) & (R11_SURFS - 1)) {
		if (g_drawn_surf[h] == s) return;
		if (!g_drawn_surf[h]) { if (g_ndrawn_surf < R11_SURFS / 2) { g_drawn_surf[h] = s; g_ndrawn_surf++; } return; }
	}
}

static int r11_surf_was_drawn(LPDIRECTDRAWSURFACE7 s)
{
	unsigned h = ((unsigned)(ULONG_PTR)s >> 4) & (R11_SURFS - 1), k;
	if (!s) return 0;
	for (k = 0; k < R11_SURFS; k++, h = (h + 1) & (R11_SURFS - 1)) {
		if (g_drawn_surf[h] == s) return 1;
		if (!g_drawn_surf[h]) break;
	}
	/* or drawn with in the last few frames: the game draws some of the ground's textures early in a frame,
	 * before the shapes that carry them are known to us (Firestorm's default map: the patch under the
	 * camera, some far ones); and a frame's end comes for the other displays too (their sets are empty) */
	{
		int g;
		for (g = 0; g < R11_SURF_GENS; g++) {
			h = ((unsigned)(ULONG_PTR)s >> 4) & (R11_SURFS - 1);
			for (k = 0; k < R11_SURFS; k++, h = (h + 1) & (R11_SURFS - 1)) {
				if (g_drawn_old[g][h] == s) return 1;
				if (!g_drawn_old[g][h]) break;
			}
		}
	}
	return 0;
}

/* The ground's normals across its patches: by world x, z (to 0.25 m), the
 * sum of the upward normals of the triangles there - a vertex on a patch's
 * edge gets the same normal from both sides. */
#define R11_TH 8192
static struct { int x, z, used; float n[3]; } g_th[R11_TH];

static float *r11_th(float wx, float wz, int add)
{
	int x = r11_ifloor(wx * 4.0f + 0.5f), z = r11_ifloor(wz * 4.0f + 0.5f), k;
	unsigned h = ((unsigned)x * 73856093u ^ (unsigned)z * 19349663u) & (R11_TH - 1);
	for (k = 0; k < 32; k++, h = (h + 1) & (R11_TH - 1)) {
		if (g_th[h].used && g_th[h].x == x && g_th[h].z == z) return g_th[h].n;
		if (!g_th[h].used) {
			if (!add) return NULL;
			g_th[h].used = 1; g_th[h].x = x; g_th[h].z = z;
			g_th[h].n[0] = g_th[h].n[1] = g_th[h].n[2] = 0;
			return g_th[h].n;
		}
	}
	return NULL;
}

#define R11_MLR_VERTS 8192
static float g_vvc[R11_MLR_VERTS][3], g_vnc[R11_MLR_VERTS][3];	/* a primitive's vertices in view space, their normals */
static float g_vnu[R11_MLR_VERTS][3];		/* ... their normals' unit lengths (0 0 0: none) - drawfast */
static float g_thw[R11_MLR_VERTS][3], g_ths[R11_MLR_VERTS][3];	/* a ground patch's vertices in the world, their triangles' normals summed */
static char g_thu[R11_MLR_VERTS];		/* ... a triangle uses it */
static int g_r11_drawfast = 1;			/* the scene pass's normals the quicker way (r11 drawfast 0: as before, research) */

static void r11_mlr_draw(ID3D11RenderTargetView *bbv, int gbuffer)
{
	int smooth;
	float nlen = 1.0f;		/* 4: the game draws this primitive unlit */
	struct r11_run run[4096], *runs = run;
	ID3D11Buffer *vb = R.mlrd_vb;
	const float *c;
	float fov = g_cam_fov > 0.1f && g_cam_fov < 3.0f ? g_cam_fov : 1.3f, fx = 1.0f / tanf(fov * 0.5f), fy = fx * R.w / R.h;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT v;
	float *out;
	UINT n = 0, max = 300000, stride = 36, off = 0, base = 0;
	int i, k, t, nrun = 0, notex = 0;
	static DWORD told;

	int from = gbuffer == 2 ? R.mlr_upto : 0;
	float zm = 5000.0f / 4999.5f, za = -0.5f * 5000.0f / 4999.5f;

	uint32_t tq0 = qpc_us(), tq1;
	mlr_tex_scan();
	tq1 = qpc_us(); R.tw[0] += tq1 - tq0; if (gbuffer == 2) R.t_calls++;
	if (gbuffer == 1 && R.mlr_replace == 1 && R.mlrf_vb && R.frun_ok && R.mlrf_n) {
		/* the G-buffer from the scene's own vertices, copied as they were drawn: no work again */
		float zero[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.mlr_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
		ID3D11DeviceContext_ClearRenderTargetView(R.ctx, R.gb_rtv, zero);
		bbv = R.gb_rtv;
		vb = R.mlrf_vb;
		runs = R.frun;
		nrun = R.nfrun;
		n = R.mlrf_n;
		goto draw;
	}
	if (!(c = r11_view())) return;
	if (gbuffer == 2) R.mlr_upto = g_mlr_nshapes;
	if (r11_main_clipper()) {	/* MLR's own projection (0..1 clip space): the main view's */
		const float *P = (const float *)((const BYTE *)r11_main_clipper() + 0x74);
		if (P[14] == 1.0f && P[1] == 0.0f && P[0] > 0.1f && P[5] > 0.1f) { fx = 2 * P[0]; fy = 2 * P[5]; zm = P[10]; za = P[11]; }
	}
	/* the ground's normals, all its patches first */
	memset(g_th, 0, sizeof g_th);
	for (i = from; i < g_mlr_nshapes; i++) {
		const float *M = g_mlr_shapes[i].m;
		void **prims;
		int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims);
		for (k = 0; k < np; k++) {
			const float *pv;
			const BYTE *ix;
			int nv, ni;
			if (!mlr_readable(prims[k], 4) || *(const DWORD *)prims[k] != MLR_TERRAIN2_VT) continue;
			if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni)) continue;
			if (g_r11_drawfast && nv <= R11_MLR_VERTS) {	/* each vertex's triangles summed here, then one r11_th a vertex:
				 * a call a triangle's corner was ~6 a vertex, r11_th 6% of the game thread (11 Dec 2026) */
				int j;
				for (j = 0; j < nv; j++) {
					const float *P = pv + j * 3;
					g_thw[j][0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
					g_thw[j][1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
					g_thw[j][2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
					g_ths[j][0] = g_ths[j][1] = g_ths[j][2] = 0;
					g_thu[j] = 0;
				}
				for (t = 0; t + 2 < ni; t += 3) {
					const float *a, *b, *cc;
					float e1[3], e2[3], nn[3];
					int e;
					if (ix[t] >= nv || ix[t + 1] >= nv || ix[t + 2] >= nv) continue;
					a = g_thw[ix[t]]; b = g_thw[ix[t + 1]]; cc = g_thw[ix[t + 2]];
					for (e = 0; e < 3; e++) { e1[e] = b[e] - a[e]; e2[e] = cc[e] - a[e]; }
					nn[0] = e1[1] * e2[2] - e1[2] * e2[1]; nn[1] = e1[2] * e2[0] - e1[0] * e2[2]; nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
					if (nn[1] < 0) { nn[0] = -nn[0]; nn[1] = -nn[1]; nn[2] = -nn[2]; }	/* up */
					for (e = 0; e < 3; e++) { float *o = g_ths[ix[t + e]]; o[0] += nn[0]; o[1] += nn[1]; o[2] += nn[2]; g_thu[ix[t + e]] = 1; }
				}
				for (j = 0; j < nv; j++) {
					float *o;
					if (!g_thu[j] || !(o = r11_th(g_thw[j][0], g_thw[j][2], 1))) continue;
					o[0] += g_ths[j][0]; o[1] += g_ths[j][1]; o[2] += g_ths[j][2];
				}
				continue;
			}
			for (t = 0; t + 2 < ni; t += 3) {
				float w[3][3], e1[3], e2[3], nn[3];
				int e;
				for (e = 0; e < 3; e++) {
					const float *P;
					if (ix[t + e] >= nv) break;
					P = pv + ix[t + e] * 3;
					w[e][0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
					w[e][1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
					w[e][2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
				}
				if (e < 3) continue;
				for (e = 0; e < 3; e++) { e1[e] = w[1][e] - w[0][e]; e2[e] = w[2][e] - w[0][e]; }
				nn[0] = e1[1] * e2[2] - e1[2] * e2[1]; nn[1] = e1[2] * e2[0] - e1[0] * e2[2]; nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
				if (nn[1] < 0) { nn[0] = -nn[0]; nn[1] = -nn[1]; nn[2] = -nn[2]; }	/* up */
				for (e = 0; e < 3; e++) {
					float *o = r11_th(w[e][0], w[e][2], 1);
					if (o) { o[0] += nn[0]; o[1] += nn[1]; o[2] += nn[2]; }
				}
			}
		}
	}
	{ uint32_t tq2 = qpc_us(); R.tw[1] += tq2 - tq1; tq1 = tq2; }
	/* a ring too (as the sun casters'): a DISCARD of these 10.8 MB at each of a frame's batches had the driver wait
	 * ~12 ms a frame for fresh copies (night Cantina, the pods' Full). The batch is bound at its offset (off). */
	if (g_mlrdvb_pos > 150000) g_mlrdvb_pos = 0;
	base = g_mlrdvb_pos;
	if (FAILED(r11_map((ID3D11Resource *)R.mlrd_vb, 0, base ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
	out = (float *)m.pData + (size_t)base * 9;
	max = 300000 - base;
	off = base * 36;
	for (i = from; i < g_mlr_nshapes && n + 3 <= max && nrun < 4096; i++) {
		const float *M = g_mlr_shapes[i].m, *cc = g_mlr_shapes[i].clipper;
		void **prims;
		int np;
		float dx = M[3] - c[3], dy = M[7] - c[7], dz = M[11] - c[11];
		if (dx * dx + dy * dy + dz * dz < 4.0f) continue;	/* at the camera: the sky dome, the cockpit */
		if (!cc || !mlr_readable(cc, 0x74) || fabsf(cc[20] - c[3]) > 0.5f || fabsf(cc[24] - c[7]) > 0.5f || fabsf(cc[28] - c[11]) > 0.5f)
			continue;					/* another view's (its camera at clipper +0x44) */
		np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims);
		for (k = 0; k < np && n + 3 <= max && nrun < 4096; k++) {
			const float *pv, *uv;
			const BYTE *ix;
			int nv, ni, nuv, first = n;
			LPDIRECTDRAWSURFACE7 surf;
			struct r11_tex *tex;
			const float *tf = NULL;		/* a terrain patch's frame: min x, min z; its uv factors */
			LPDIRECTDRAWSURFACE7 fine = NULL;	/* its finer depth's texture, drawn instead */
			int isw;			/* water drawn as a mesh */
			float tu = 0, tv = 0;
			if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni) || ni < 3) continue;
			uv = *(const float **)((const BYTE *)prims[k] + 0x1C);
			nuv = *(const int *)((const BYTE *)prims[k] + 0x20);
			if (*(const DWORD *)prims[k] == MLR_TERRAIN2_VT && mlr_readable(prims[k], 0x188)) {
				/* MLR_Terrain2 makes its uv from x and z: per depth a texture (+0xA8),
				 * a frame (+0xC8: min x, min z, max x, max z) and factors (+0x148, +0x168);
				 * the depth drawn is the one whose texture is in its state. */
				const BYTE *tp = prims[k];
				DWORD h = *(const DWORD *)(tp + 0x24) & 0xFFFF;
				int d;
				for (d = 0; d < 8 && (*(const DWORD *)(tp + 0xA8 + 4 * d) & 0xFFFF) != h; d++) ;
				if (d == 8) {
					static DWORD said;
					if (GetTickCount() - said > 5000) {
						const DWORD *tx = (const DWORD *)(tp + 0xA8);
						said = GetTickCount();
						say("mlr: a terrain patch drawn with %04lX, not one of its textures %lX %lX %lX %lX %lX %lX %lX %lX (state %08lX, 2nd %08lX)", (unsigned long)h,
						    (unsigned long)tx[0], (unsigned long)tx[1], (unsigned long)tx[2], (unsigned long)tx[3], (unsigned long)tx[4],
						    (unsigned long)tx[5], (unsigned long)tx[6], (unsigned long)tx[7], (unsigned long)*(const DWORD *)(tp + 0x24), (unsigned long)*(const DWORD *)(tp + 0x58));
					}
					continue;
				}
				tf = (const float *)(tp + 0xC8 + 16 * d);
				tu = *(const float *)(tp + 0x148 + 4 * d);
				tv = *(const float *)(tp + 0x168 + 4 * d);
				/* A finer depth, when the patch has one and lies inside it: Firestorm's maps
				 * have two (5 and 2.5 m a texel) and the game, whose terrain manager needs
				 * compositing data they lack, never leaves the coarser. */
				if (R.terrain_fine) {
					int dd;
					for (dd = 7; dd > d; dd--) {
						DWORD h2 = *(const DWORD *)(tp + 0xA8 + 4 * dd) & 0xFFFF;
						const float *f2 = (const float *)(tp + 0xC8 + 16 * dd);
						LPDIRECTDRAWSURFACE7 s2;
						int j;
						if (!h2 || !(f2[2] > f2[0]) || !(f2[3] > f2[1])) continue;
						for (j = 0; j < nv; j++) {
							const float *P = pv + j * 3;
							if (P[0] < f2[0] - 0.5f || P[0] > f2[2] + 0.5f || P[2] < f2[1] - 0.5f || P[2] > f2[3] + 0.5f) break;
						}
						if (j < nv || !(s2 = mlr_handle_surface(h2)) || !r11_texture(s2)) continue;
						fine = s2;
						tf = f2;
						tu = *(const float *)(tp + 0x148 + 4 * dd);
						tv = *(const float *)(tp + 0x168 + 4 * dd);
						break;
					}
				}
			} else if (nuv < nv || !mlr_readable(uv, (size_t)nv * 8)) continue;
			/* not ours to draw solid: a primitive that writes no depth (its render state's 0x00080000 clear) -
			 * Coliseum's light glows (state 0CE4xxxx; the game draws them SRCALPHA/ONE, ours had drawn them
			 * as black squares under them); the flat water is the exception (its own shader) - nor one whose
			 * texture the game was seen drawing blended */
			if (!tf && mlr_readable((const BYTE *)prims[k] + 0x24, 4) && !(*(const DWORD *)((const BYTE *)prims[k] + 0x24) & 0x00080000) &&
			    *(const DWORD *)prims[k] != MLR_WATER_VT) continue;
			if (!tf && r11_blendtex_is(mlr_prim_surface(prims[k]))) continue;
			if (!(surf = fine ? fine : mlr_prim_surface(prims[k])) || !(tex = r11_texture(surf))) {
				notex++;
				continue;
			}
			isw = 0;
			if (R.water_on && R.ps_mlr_water && !tf && tex->w == 64 && tex->h == 64) {	/* water drawn as a mesh: all one height */
				int j; float lo = 1e9f, hi = -1e9f;
				for (j = 0; j < nv; j++) {
					const float *P = pv + j * 3;
					float wy = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
					if (wy < lo) lo = wy; if (wy > hi) hi = wy;
				}
				isw = hi - lo < 0.3f;
				for (t = 0; isw && gbuffer == 2 && t + 2 < ni && g_nwtri < R11_WTRI; t += 3) {	/* for the grass: no blades in it */
					int e;
					for (e = 0; e < 3 && ix[t + e] < nv; e++) {
						const float *P = pv + ix[t + e] * 3;
						g_wtri[g_nwtri][e][0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
						g_wtri[g_nwtri][e][1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
						g_wtri[g_nwtri][e][2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
					}
					if (e == 3) {			/* the nearest water seen, for the control port's "where" */
						const float *g = g_wtri[g_nwtri][0];
						float dx = g[0] - c[3], dz = g[2] - c[11];
						if (!R.wnear_at || g[1] < R.wlow) R.wlow = g[1];
						if (g[1] < R.wlow + 1.0f && (!R.wnear_at || GetTickCount() - R.wnear_at > 2000 ||
						    dx * dx + dz * dz < (R.wnear[0] - c[3]) * (R.wnear[0] - c[3]) + (R.wnear[2] - c[11]) * (R.wnear[2] - c[11]))) {
							R.wnear[0] = g[0]; R.wnear[1] = g[1]; R.wnear[2] = g[2]; R.wnear_at = GetTickCount();
						}
					}
					if (e == 3 && r11_wtri_near(g_wtri[g_nwtri], c)) g_nwtri++;
				}
			}
			if (gbuffer == 2) {
				LPDIRECTDRAWSURFACE7 drawn = fine ? mlr_prim_surface(prims[k]) : NULL;
				r11_surf_drawn(surf);
				if (drawn) r11_surf_drawn(drawn);
				if (tf) { r11_gsurf_mark(surf); r11_gsurf_mark(mlr_prim_surface(prims[k])); }	/* the ground's: its fog (r11_fog_gather) */	/* the game's own draw of the patch is by its coarser depth's texture: */
			}						/* left out as ours (else it lay over ours: low-res patches over the fine) */
			if (gbuffer == 2 && R.dump_now && R.dump_f) {	/* the frame dump: our primitive, and whether it covers the point */
				float cov = 0, wy0 = M[4] * pv[1 * 0] + M[5] * pv[1] + M[6] * pv[2] + M[7];
				int tt;
				for (tt = 0; tt + 2 < ni; tt += 3) {
					float sp[3][4];
					int ee;
					for (ee = 0; ee < 3; ee++) {
						const float *P = pv + ix[tt + ee] * 3;
						float d0, d1, d2, vx, vy, vz;
						if (ix[tt + ee] >= nv) break;
						d0 = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3] - c[3];
						d1 = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7] - c[7];
						d2 = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11] - c[11];
						vx = d0 * c[0] + d1 * c[4] + d2 * c[8]; vy = d0 * c[1] + d1 * c[5] + d2 * c[9]; vz = d0 * c[2] + d1 * c[6] + d2 * c[10];
						if (vz <= 0.5f) break;
						sp[ee][0] = (vx * fx / vz + 1) * R.w * 0.5f - 0.5f; sp[ee][1] = (1 - vy * fy / vz) * R.h * 0.5f - 0.5f; sp[ee][3] = 1 / vz;
					}
					if (ee == 3) { float d = r11_dump_cover(sp[0], sp[1], sp[2], (float)R.dump_x, (float)R.dump_y); if (d > 0 && (cov == 0 || d < cov)) cov = d; }
				}
				fprintf(R.dump_f, "%4d ours  shape %d prim vt %08lX nv %d ni %d tex %p %lux%lu terrain %d y0 %.1f%s", R.dump_n++, i,
					*(const unsigned long *)prims[k], nv, ni, (void *)surf, (unsigned long)tex->w, (unsigned long)tex->h, tf != NULL, wy0, cov > 0 ? "  COVERS" : "");
				if (cov > 0) fprintf(R.dump_f, " at %.1f m", cov);
				{	/* the primitive's state words (research: which says "unlit") */
					const DWORD *st = (const DWORD *)((const BYTE *)prims[k] + 0x24);
					if (mlr_readable(st, 16)) fprintf(R.dump_f, "  state %08lX %08lX %08lX %08lX", (unsigned long)st[0], (unsigned long)st[1], (unsigned long)st[2], (unsigned long)st[3]);
					if (tex->name[0]) fprintf(R.dump_f, " [%s]", tex->name);
				}
				if (tf) {	/* the patch's texture: the ground it covers, and how much per texel */
					const BYTE *tp = prims[k];
					int dd;
					fprintf(R.dump_f, "  surf %p (the game's %p) %s %s", (void *)surf, (void *)mlr_prim_surface(prims[k]), tex->name[0] ? tex->name : "-", tex->hd ? "HD" : "orig");
					fprintf(R.dump_f, "  frame %.0f..%.0f x %.0f..%.0f uv/m %.5f %.5f -> %.2f m/texel; depths", tf[0], tf[2], tf[1], tf[3], tu, tv,
						tu > 0 ? 1.0f / (tu * (float)tex->w) : 0.0f);
					for (dd = 0; dd < 8 && (*(const DWORD *)(tp + 0xA8 + 4 * dd) & 0xFFFF); dd++) {
						const float *f2 = (const float *)(tp + 0xC8 + 16 * dd);
						float u2 = *(const float *)(tp + 0x148 + 4 * dd);
						fprintf(R.dump_f, " [%d%s %04lX %.0f..%.0f x %.0f..%.0f %.2f m/tx]", dd, dd == (int)((tf - (const float *)(tp + 0xC8)) / 4) ? "*" : "",
							(unsigned long)(*(const DWORD *)(tp + 0xA8 + 4 * dd) & 0xFFFF), f2[0], f2[2], f2[1], f2[3], u2 > 0 ? 1.0f / (u2 * 256.0f) : 0.0f);
					}
				}
				fputc('\n', R.dump_f);
			}
			/* The vertices in view space once, and smooth normals: each vertex
			 * the sum of its triangles' (area-weighted) normals. */
			smooth = nv <= R11_MLR_VERTS;
			if (smooth) {
				int j;
				for (j = 0; j < nv; j++) {
					const float *P = pv + j * 3;
					float d[3];
					d[0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3] - c[3];
					d[1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7] - c[7];
					d[2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11] - c[11];
					g_vvc[j][0] = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
					g_vvc[j][1] = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
					g_vvc[j][2] = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
					g_vnc[j][0] = g_vnc[j][1] = g_vnc[j][2] = 0;
				}
				for (t = 0; t + 2 < ni; t += 3) {
					const float *a = g_vvc[ix[t]], *b, *cc;
					float e1[3], e2[3], nn[3];
					int e;
					if (ix[t] >= nv || ix[t + 1] >= nv || ix[t + 2] >= nv) continue;
					b = g_vvc[ix[t + 1]]; cc = g_vvc[ix[t + 2]];
					for (e = 0; e < 3; e++) { e1[e] = b[e] - a[e]; e2[e] = cc[e] - a[e]; }
					nn[0] = e1[1] * e2[2] - e1[2] * e2[1]; nn[1] = e1[2] * e2[0] - e1[0] * e2[2]; nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
					for (e = 0; e < 3; e++) { float *o = g_vnc[ix[t + e]]; o[0] += nn[0]; o[1] += nn[1]; o[2] += nn[2]; }
				}
				if (tf) {				/* the ground: its normals across patches, into view space */
					int j;
					for (j = 0; j < nv; j++) {
						const float *P = pv + j * 3, *g;
						float wx = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
						float wz = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
						if (!(g = r11_th(wx, wz, 0))) continue;
						g_vnc[j][0] = g[0] * c[0] + g[1] * c[4] + g[2] * c[8];
						g_vnc[j][1] = g[0] * c[1] + g[1] * c[5] + g[2] * c[9];
						g_vnc[j][2] = g[0] * c[2] + g[1] * c[6] + g[2] * c[10];
					}
				}
			}
			/* the game's lighting off for this primitive (its render state's bit 0x00200000: most buildings,
			 * lit in their textures): drawn white as the game draws it - its normal stored 4 times long, which
			 * mlr_lit takes for "unlit" (6 December; before, all were lit and such buildings came out near black) */
			if (smooth && g_r11_drawfast) {	/* each vertex's smooth normal made unit once (a square root and three
							 * divisions at every triangle's corner had been, ~6 a vertex) */
				int j;
				for (j = 0; j < nv; j++) {
					const float *sn = g_vnc[j];
					float sl = sqrtf(sn[0] * sn[0] + sn[1] * sn[1] + sn[2] * sn[2]);
					if (sl > 1e-12f) { g_vnu[j][0] = sn[0] / sl; g_vnu[j][1] = sn[1] / sl; g_vnu[j][2] = sn[2] / sl; }
					else g_vnu[j][0] = g_vnu[j][1] = g_vnu[j][2] = 0;
				}
			}
			nlen = tf ? 2.0f : (R.mlr_unlit && mlr_readable((const BYTE *)prims[k] + 0x24, 4)
				&& (*(const DWORD *)((const BYTE *)prims[k] + 0x24) & 0x00200000)) ? 4.0f : tex->cut && R.twoside ? 1.2f : 1.0f;	/* (the ground: 2; cut-out: 1.2) */
			for (t = 0; t + 2 < ni && n + 3 <= max; t += 3) {
				float q[3][9], vv[3][3], e1[3], e2[3], nn[3], l;
				int e;
				for (e = 0; e < 3; e++) {
					const float *P;
					float d[3];
					if (ix[t + e] >= nv) break;
					P = pv + ix[t + e] * 3;
					if (smooth) memcpy(vv[e], g_vvc[ix[t + e]], 12);
					else {
						d[0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3] - c[3];
						d[1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7] - c[7];
						d[2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11] - c[11];
						vv[e][0] = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
						vv[e][1] = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
						vv[e][2] = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
					}
					/* behind the camera too: the GPU clips the triangle (a big ground one must not go) */
					q[e][0] = vv[e][0] * fx; q[e][1] = vv[e][1] * fy;
					q[e][2] = zm * vv[e][2] + za; q[e][3] = vv[e][2];
					if (tf) { q[e][4] = 1.0f - (P[0] - tf[0]) * tu; q[e][5] = 1.0f - (P[2] - tf[1]) * tv;	/* both run the other way: matched to the game's own ground draws vertex by vertex (u was not: the map mirrored in each frame) */ }
					else { q[e][4] = uv[ix[t + e] * 2]; q[e][5] = uv[ix[t + e] * 2 + 1]; }
				}
				if (e < 3) continue;
				if (tf && gbuffer == 2 && R.dump_now && R.dump_f)	/* research: ours, where and how textured */
					for (e = 0; e < 3; e++) {
						const float *P = pv + ix[t + e] * 3;
						fprintf(R.dump_f, "UVO %.1f %.1f %.5f %.3f %.3f %.5f %.5f %.1f %.1f %.6f %.6f\n",
							(q[e][0] / q[e][3] + 1) * R.w * 0.5f - 0.5f, (1 - q[e][1] / q[e][3]) * R.h * 0.5f - 0.5f, 1 / q[e][3],
							P[0], P[2], q[e][4], q[e][5], tf[0], tf[1], tu, tv);
					}
				for (e = 0; e < 3; e++) { e1[e] = vv[1][e] - vv[0][e]; e2[e] = vv[2][e] - vv[0][e]; }
				nn[0] = e1[1] * e2[2] - e1[2] * e2[1]; nn[1] = e1[2] * e2[0] - e1[0] * e2[2]; nn[2] = e1[0] * e2[1] - e1[1] * e2[0];
				l = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
				if (l < 1e-12f) continue;
				/* towards the camera: against the way from it to the triangle (the normal's z
				 * alone is no guide when the camera looks along the surface - the ground ahead) */
				if (nn[0] * (vv[0][0] + vv[1][0] + vv[2][0]) + nn[1] * (vv[0][1] + vv[1][1] + vv[2][1]) + nn[2] * (vv[0][2] + vv[1][2] + vv[2][2]) > 0) l = -l;
				if (smooth && g_r11_drawfast) {
					float il = 1.0f / l;
					for (e = 0; e < 3; e++) {
						const float *u = g_vnu[ix[t + e]];
						float f[3] = { nn[0] * il, nn[1] * il, nn[2] * il }, dp = u[0] * f[0] + u[1] * f[1] + u[2] * f[2];
						if (u[0] != 0 || u[1] != 0 || u[2] != 0) {
							float sg = dp < 0 ? -1.0f : 1.0f;	/* the face's side (the triangles' winding may differ) */
							if (dp * sg > 0.5f) { f[0] = u[0] * sg; f[1] = u[1] * sg; f[2] = u[2] * sg; }	/* else a crease: the face's own */
						}
						q[e][6] = f[0] * nlen; q[e][7] = f[1] * nlen; q[e][8] = f[2] * nlen;
					}
					memcpy(out + n * 9, q, sizeof q);
					n += 3;
					continue;
				}
				for (e = 0; e < 3; e++) {
					float f[3] = { nn[0] / l, nn[1] / l, nn[2] / l }, *sn = smooth ? g_vnc[ix[t + e]] : NULL, sl, dp;
					if (sn && (sl = sqrtf(sn[0] * sn[0] + sn[1] * sn[1] + sn[2] * sn[2])) > 1e-12f) {
						dp = (sn[0] * f[0] + sn[1] * f[1] + sn[2] * f[2]) / sl;
						if (dp < 0) { sl = -sl; dp = -dp; }	/* the face's side (the triangles' winding may differ) */
						if (dp > 0.5f) { f[0] = sn[0] / sl; f[1] = sn[1] / sl; f[2] = sn[2] / sl; }	/* else a crease: the face's own */
					}
					q[e][6] = f[0] * nlen; q[e][7] = f[1] * nlen; q[e][8] = f[2] * nlen;
				}
				memcpy(out + n * 9, q, sizeof q);
				n += 3;
			}
			if ((int)n > first) { run[nrun].first = first; run[nrun].n = n - first; run[nrun].srv = tex->srv; run[nrun].wsrv = tex->wsrv; run[nrun].ground = tf != NULL; run[nrun].water = isw;
				run[nrun].mu = tf && tu > 0 ? 1.0f / tu : 0; run[nrun].mv = tf && tv > 0 ? 1.0f / tv : 0; nrun++; }
		}
	}
	{ uint32_t tq2 = qpc_us(); R.tw[2] += tq2 - tq1; tq1 = tq2; }
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.mlrd_vb, 0);
	g_mlrdvb_pos = base + n;
	if (gbuffer == 2) { R.mlr_in_runs += nrun; R.mlr_in_tris += n / 3; R.mlr_in_notex += notex; }
	else if (GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: %s: %d runs, %u triangles; %d primitives without a texture; %d MLR textures, %d GameOS ones",
		    gbuffer == 2 ? "in the scene" : gbuffer ? "the G-buffer" : "drawn by us", nrun, n / 3, notex, g_nmlr_tex, g_ngos_tex);
	}
	if (gbuffer == 2) {				/* into the scene's targets, with the game's depth */
		ID3D11Buffer *cbs[2] = { R.cbp, R.cbf };
		ID3D11PixelShader *prev_ps = NULL;
		float dc_mu = -1, dc_mv = -1;
		if (!n) return;
		r11_bind_targets();
		r11_mlr_consts();
		{ uint32_t t0 = qpc_us(); int ns = R.spl_on ? R.spl_n : 0; if (r11_spl_pass()) r11_bind_targets();	/* the searchlights' shadows (counted with the shadow map's) */
		  t0 = qpc_us() - t0; R.t_us[1] += t0; if (ns > 0 && ns <= 4) { R.t_spl[ns] += t0; R.t_spln[ns]++; } }
		{ uint32_t t1 = qpc_us(); int np = R.pnt_on ? R.pnt_n : 0; if (r11_pnt_pass()) r11_bind_targets();	/* the point lights' shadows */
		  t1 = qpc_us() - t1; R.t_us[1] += t1; if (np > 0) { R.t_pnt += t1; R.t_pntn++; } }
		ID3D11DeviceContext_RSSetState(R.ctx, R.rs_mlr);	/* (NULL, culling, lost the ground after the mirror fix) */
		ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
		ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_less, 0);
		ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_mlr);
		ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.mlrd_vb, &stride, &off);
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_mlr, NULL, 0);
		ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_mlr_in, NULL, 0);
		ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 1, 1, &cbs[0]);
		ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 3, 1, &cbs[1]);
		ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.smp_wrap);
		ID3D11DeviceContext_PSSetSamplers(R.ctx, 4, 1, &R.smp_clamp);
		if (R.fg_srv) {
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 15, 1, &R.fg_srv);
			ID3D11DeviceContext_PSSetSamplers(R.ctx, 3, 1, &R.fg_smp);
		}
		if (R.ps_mlr_ground) {
			ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 5, 1, &R.cbd);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 9, 1, &R.det_srv);
			ID3D11DeviceContext_PSSetSamplers(R.ctx, 5, 1, &R.smp_det[R.det_smp]);
		}
		for (i = 0; i < nrun; i++) {
			ID3D11PixelShader *ps = run[i].water && R.ps_mlr_water ? R.ps_mlr_water : run[i].ground && R.ps_mlr_ground ? R.ps_mlr_ground : R.ps_mlr_in;
			if (!i || ps != prev_ps) ID3D11DeviceContext_PSSetShader(R.ctx, ps, NULL, 0);
			prev_ps = ps;
			if (ps == R.ps_mlr_ground && (run[i].mu != dc_mu || run[i].mv != dc_mv)) {	/* the ground's constants: its texture's metres per uv */
				D3D11_MAPPED_SUBRESOURCE dm;
				float d[80];
				int e;
				dc_mu = run[i].mu; dc_mv = run[i].mv;
				memset(d, 0, sizeof d);
				d[0] = R.det_n ? R.det_strength : 0; d[1] = R.det_fade; d[2] = (float)R.det_n; d[3] = R.ground_light ? 1.0f : 0.0f;
				d[4] = c[4]; d[5] = c[5]; d[6] = c[6];		/* the world's up, in view space */
				d[7] = R.det_n ? R.det_sharpen : 0;
				d[8] = dc_mu; d[9] = dc_mv; d[10] = R.det_size; d[11] = R.det_size * 2.5f;	/* (sizes that 640 m divides: no seam where frames meet) */
				for (e = 0; e < R.det_n; e++) {
					const float *dr = R.det_ref[e];
					float sum = dr[0] + dr[1] + dr[2] + 0.05f;
					memcpy(d + 12 + 4 * e, dr, 16);
					d[48 + 4 * e] = dr[0] / sum * 6; d[49 + 4 * e] = dr[1] / sum * 6;	/* its dc_feat, as the shader made it */
					d[50 + 4 * e] = (0.3f * dr[0] + 0.59f * dr[1] + 0.11f * dr[2]) * 1.5f;
				}
				d[44] = d[45] = d[46] = 1;
				d[47] = R.ground_pl ? 1.0f : 0.0f;	/* the point and projected lights on the ground (ground_lights) */
				if (R.ground_tint && R.gtint_ok && R.frame - R.gtint_at < 30) { d[44] = R.gtint[0]; d[45] = R.gtint[1]; d[46] = R.gtint[2]; }
				if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cbd, 0, D3D11_MAP_WRITE_DISCARD, 0, &dm))) {
					memcpy(dm.pData, d, sizeof d);
					ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cbd, 0);
				}
			}
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &run[i].srv);
			if (R.lit_win) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 18, 1, &run[i].wsrv);
			if (!i) r11_gt_world(0);
			ID3D11DeviceContext_Draw(R.ctx, run[i].n, run[i].first);
		}
		r11_gt_world(1);
		if (R.mlrf_vb && R.frun_ok) {			/* kept for the G-buffer */
			if (R.mlrf_n + (int)n <= 300000 && R.nfrun + nrun <= 8192) {
				D3D11_BOX box = { base * 36, 0, 0, (base + n) * 36, 1, 1 };
				ID3D11DeviceContext_CopySubresourceRegion(R.ctx, (ID3D11Resource *)R.mlrf_vb, 0, R.mlrf_n * 36, 0, 0,
									  (ID3D11Resource *)R.mlrd_vb, 0, &box);
				for (i = 0; i < nrun; i++) {
					R.frun[R.nfrun] = run[i];
					R.frun[R.nfrun++].first += R.mlrf_n;
				}
				R.mlrf_n += n;
			} else R.frun_ok = 0;
		}
		{ uint32_t t0 = qpc_us(); r11_grass_draw(); R.t_us[4] += qpc_us() - t0; }
		R.scene_drawn = 1;
		R.fresh = 0;
		return;					/* the game's next draw sets its own state again */
	}
	ID3D11DeviceContext_ClearDepthStencilView(R.ctx, R.mlr_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	if (gbuffer) {
		float zero[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext_ClearRenderTargetView(R.ctx, R.gb_rtv, zero);
		bbv = R.gb_rtv;
	}
	if (!n) return;
draw:
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)R.w; v.Height = (float)R.h; v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &bbv, R.mlr_dsv);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, R.rs_mlr);
	if (R.mlr_replace >= 2 && !gbuffer) {		/* compare: ours on the left half only (3: nowhere - the game's own, whole) */
		static ID3D11RasterizerState *half;
		D3D11_RECT sc = { 0, 0, R.mlr_replace == 3 ? 0 : R.w / 2, R.h };
		if (!half) {
			D3D11_RASTERIZER_DESC rd;
			memset(&rd, 0, sizeof rd);
			rd.FillMode = D3D11_FILL_SOLID;
			rd.CullMode = D3D11_CULL_NONE;
			rd.DepthClipEnable = TRUE;
			rd.ScissorEnable = TRUE;
			ID3D11Device_CreateRasterizerState(R.dev, &rd, &half);
		}
		ID3D11DeviceContext_RSSetState(R.ctx, half);
		ID3D11DeviceContext_RSSetScissorRects(R.ctx, 1, &sc);
	}
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, R.ds_less, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_mlr);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_mlr, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, gbuffer ? R.ps_gbuf : R.ps_mlr, NULL, 0);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.smp_wrap);
	if (!gbuffer) {
		r11_mlr_consts();
		ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 1, 1, &R.cbp);
		ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 3, 1, &R.cbf);
	}
	for (i = 0; i < nrun; i++) {
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &runs[i].srv);
		ID3D11DeviceContext_Draw(R.ctx, runs[i].n, runs[i].first);
	}
	{ ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &nul); }
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 0, NULL, NULL);
	/* back to the post passes' state */
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
}

/* MLR's shapes as lines: shape space, by shapeToWorld into the world, by
 * the camera into view space, projected with the main view's field of view. */
static unsigned g_mlr_front, g_mlr_behind;

static void r11_mlr_debug(ID3D11RenderTargetView *bbv)
{
	const float *c;
	float fov = g_cam_fov > 0.1f && g_cam_fov < 3.0f ? g_cam_fov : 1.3f, fx = 1.0f / tanf(fov * 0.5f), fy = fx * R.w / R.h;
	D3D11_MAPPED_SUBRESOURCE m;
	D3D11_VIEWPORT v;
	float *out;
	UINT n = 0, max = 400000, stride = 16, off = 0;
	int i, k, t;
	static DWORD told;

	if (!(c = r11_view())) return;
	if (FAILED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.dbg_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
	out = m.pData;
	for (i = 0; i < g_mlr_nshapes && n + 6 <= max; i++) {
		const float *M = g_mlr_shapes[i].m;
		void **prims;
		int np = mlr_shape_prims(g_mlr_shapes[i].shape, &prims);
		for (k = 0; k < np && n + 6 <= max; k++) {
			const float *pv;
			const BYTE *ix;
			int nv, ni;
			if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni) || ni < 3) continue;
			for (t = 0; t + 2 < ni && n + 6 <= max; t += 3) {
				float q[3][4];
				int e, bad = 0;
				for (e = 0; e < 3; e++) {
					const float *P;
					float w[3], d[3], vx, vy, vz;
					if (ix[t + e] >= nv) { bad = 1; break; }
					P = pv + ix[t + e] * 3;
					w[0] = M[0] * P[0] + M[1] * P[1] + M[2] * P[2] + M[3];
					w[1] = M[4] * P[0] + M[5] * P[1] + M[6] * P[2] + M[7];
					w[2] = M[8] * P[0] + M[9] * P[1] + M[10] * P[2] + M[11];
					d[0] = w[0] - c[3]; d[1] = w[1] - c[7]; d[2] = w[2] - c[11];
					vx = d[0] * c[0] + d[1] * c[4] + d[2] * c[8];
					vy = d[0] * c[1] + d[1] * c[5] + d[2] * c[9];
					vz = d[0] * c[2] + d[1] * c[6] + d[2] * c[10];
					if (vz > 0.5f) g_mlr_front++; else if (vz < -0.5f) g_mlr_behind++;
					if (vz < 0.5f) { bad = 1; break; }
					q[e][0] = vx * fx; q[e][1] = vy * fy; q[e][2] = 0.5f * vz; q[e][3] = vz;
				}
				if (bad) continue;
				memcpy(out + n * 4, q[0], 16); memcpy(out + n * 4 + 4, q[1], 16);
				memcpy(out + n * 4 + 8, q[1], 16); memcpy(out + n * 4 + 12, q[2], 16);
				memcpy(out + n * 4 + 16, q[2], 16); memcpy(out + n * 4 + 20, q[0], 16);
				n += 6;
			}
		}
	}
	ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.dbg_vb, 0);
	if (GetTickCount() - told > 10000) {
		told = GetTickCount();
		say("mlr: %d shapes this frame, %u line points; vertices in front %u, behind %u", g_mlr_nshapes, n, g_mlr_front, g_mlr_behind);
	}
	g_mlr_front = g_mlr_behind = 0;
	if (!n) return;
	v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)R.w; v.Height = (float)R.h; v.MinDepth = 0; v.MaxDepth = 1;
	ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &bbv, NULL);
	ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
	ID3D11DeviceContext_RSSetState(R.ctx, NULL);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il_dbg);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.dbg_vb, &stride, &off);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_dbg, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_dbg, NULL, 0);
	ID3D11DeviceContext_Draw(R.ctx, n, 0);
}

/* Weapon glow ([d3d11] weapon_glow, default 1.5): the frame's additive effects (lasers, flashes, explosions - the
 * soft particles' draws that add) drawn again into the bloom's bright part, additively, where the scene is not in
 * front of them (its distance, t2), so they glow more than the rest of the picture without washing it out. */
static void r11_glow(ID3D11ShaderResourceView *depth)
{
	UINT stride = 32, off = 0;
	int i;
	if (!R.bs_add) {
		D3D11_BLEND_DESC bd;
		memset(&bd, 0, sizeof bd);
		bd.RenderTarget[0].BlendEnable = TRUE;
		bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
		bd.RenderTarget[0].SrcBlendAlpha = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		if (FAILED(ID3D11Device_CreateBlendState(R.dev, &bd, &R.bs_add))) { R.glow = 0; return; }
	}
	ID3D11DeviceContext_OMSetBlendState(R.ctx, R.bs_add, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_IASetInputLayout(R.ctx, R.il);
	ID3D11DeviceContext_IASetVertexBuffers(R.ctx, 0, 1, &R.vb, &stride, &off);
	ID3D11DeviceContext_IASetIndexBuffer(R.ctx, R.ib, DXGI_FORMAT_R16_UINT, 0);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs, NULL, 0);
	ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_glow, NULL, 0);
	ID3D11DeviceContext_PSSetShaderResources(R.ctx, 2, 1, &depth);
	for (i = 0; i < R.ngl; i++) {
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &R.gl[i].srv);
		if (R.gl[i].smp) ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.gl[i].smp);
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, R.gl[i].topo);
		if (R.gl[i].indexed) ID3D11DeviceContext_DrawIndexed(R.ctx, R.gl[i].count, R.gl[i].first, R.gl[i].base);
		else ID3D11DeviceContext_Draw(R.ctx, R.gl[i].count, R.gl[i].base);
	}
	ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
	ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
	ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
	ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
}

/* The GPU's time for the frame's parts ([d3d11] gpu_timing, on unless 0): timestamp queries, read back a few frames
 * late (never waited for); the log's "GPU per frame" every 10 s with the CPU's. Marks: 0 the frame's first Clear, 1
 * the scene done (the post begins), 2 the sun's shadow map, 3 the G-buffer, 4 the occlusion, 5 the composite and the
 * rest of the post (before Present); 6, 7 about our world's draws in the scene (the frame's first batch). The scene's
 * time includes the GPU waiting for the game's draws: with the CPU in Present (blocked: the GPU behind) it tells
 * which of the two holds the frame back. */
#define R11_GT_N 8
#define R11_GT_RING 4
static struct {
	ID3D11Device *dev;
	ID3D11Query *dis[R11_GT_RING], *ts[R11_GT_RING][R11_GT_N];
	int on, cur, open[R11_GT_RING], started, world;	/* (open: 2, our world's marks made too) */
	double sum[R11_GT_N], world_sum;
	int n, world_n;
} GT;

static void r11_gt_collect(int r)
{
	D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
	UINT64 t[R11_GT_N];
	int k, was = GT.open[r];
	GT.open[r] = 0;
	if (ID3D11DeviceContext_GetData(R.ctx, (ID3D11Asynchronous *)GT.dis[r], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || dj.Disjoint || !dj.Frequency) return;
	for (k = 0; k < (was == 2 ? 8 : 6); k++)
		if (ID3D11DeviceContext_GetData(R.ctx, (ID3D11Asynchronous *)GT.ts[r][k], &t[k], sizeof t[k], D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
	for (k = 1; k < 6; k++) GT.sum[k] += t[k] > t[k - 1] ? (double)(t[k] - t[k - 1]) * 1000.0 / (double)dj.Frequency : 0;
	GT.n++;
	if (was == 2 && t[7] >= t[6]) { GT.world_sum += (double)(t[7] - t[6]) * 1000.0 / (double)dj.Frequency; GT.world_n++; }
}

static void r11_gt_mark(int k)
{
	if (GT.on && GT.open[GT.cur]) ID3D11DeviceContext_End(R.ctx, (ID3D11Asynchronous *)GT.ts[GT.cur][k]);
}

static void r11_gt_begin(void)		/* a frame starts (after Present) */
{
	if (GT.dev != R.dev) {			/* (made for this device) */
		D3D11_QUERY_DESC qd;
		int r, k;
		for (r = 0; r < R11_GT_RING; r++) {
			if (GT.dis[r]) ID3D11Query_Release(GT.dis[r]);
			for (k = 0; k < R11_GT_N; k++) if (GT.ts[r][k]) ID3D11Query_Release(GT.ts[r][k]);
		}
		memset(&GT, 0, sizeof GT);
		GT.dev = R.dev;
		GT.on = R.dev && cfg_int("d3d11", "gpu_timing", 1);
		for (r = 0; GT.on && r < R11_GT_RING; r++) {
			qd.MiscFlags = 0;
			qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
			if (FAILED(ID3D11Device_CreateQuery(R.dev, &qd, &GT.dis[r]))) GT.on = 0;
			qd.Query = D3D11_QUERY_TIMESTAMP;
			for (k = 0; GT.on && k < R11_GT_N; k++) if (FAILED(ID3D11Device_CreateQuery(R.dev, &qd, &GT.ts[r][k]))) GT.on = 0;
		}
	}
	if (!GT.on) return;
	GT.cur = (GT.cur + 1) % R11_GT_RING;
	if (GT.open[GT.cur]) r11_gt_collect(GT.cur);	/* (this slot's frame, four back) */
	ID3D11DeviceContext_Begin(R.ctx, (ID3D11Asynchronous *)GT.dis[GT.cur]);
	GT.open[GT.cur] = 1;
	GT.started = GT.world = 0;
}

static void r11_gt_start(void)		/* the frame's drawing begins (its first Clear) */
{
	if (GT.on && GT.open[GT.cur] && !GT.started) { GT.started = 1; r11_gt_mark(0); }
}

static void r11_gt_world(int end)	/* our world's draws in the scene pass: begin (0), end (1) - the frame's first batch */
{
	if (!GT.on || !GT.open[GT.cur] || GT.open[GT.cur] == 2) return;
	if (!end) { GT.world = 1; r11_gt_mark(6); }
	else if (GT.world) { GT.world = 0; r11_gt_mark(7); GT.open[GT.cur] = 2; }
}

static void r11_gt_end(void)		/* before Present */
{
	if (!GT.on || !GT.open[GT.cur]) return;
	r11_gt_start();				/* (a frame without a Clear: from here) */
	if (GT.world) { GT.world = 0; r11_gt_mark(7); GT.open[GT.cur] = 2; }
	r11_gt_mark(5);
	ID3D11DeviceContext_End(R.ctx, (ID3D11Asynchronous *)GT.dis[GT.cur]);
}

/* The frame is done: our picture into the window. 1 if presented. */
static int r11_present(struct dev *d)
{
	HRESULT hr;
	ID3D11Texture2D *bb = NULL;
	ID3D11RenderTargetView *bbv = NULL;
	D3D11_VIEWPORT v;

	if (!R.active || !R.dev7 || d != R.d || !R.scene_drawn) return 0;
	R.scene_drawn = 0;
	if (R.msaa > 1)
		ID3D11DeviceContext_ResolveSubresource(R.ctx, (ID3D11Resource *)R.resolved, 0, (ID3D11Resource *)R.rt, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	else
		ID3D11DeviceContext_CopyResource(R.ctx, (ID3D11Resource *)R.resolved, (ID3D11Resource *)R.rt);
	r11_gt_mark(1);
	hr = IDXGISwapChain1_GetBuffer(R.sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
	if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource *)bb, NULL, &bbv);
	if (FAILED(hr)) { if (bb) ID3D11Texture2D_Release(bb); r11_fail("the swap chain's buffer", hr); return 0; }
	/* The occlusion and the composite, at the window's size. */
	{
		ID3D11ShaderResourceView *depth = R.msaa > 1 ? R.dres_srv : R.rt2_srv, *nul[8] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
		D3D11_MAPPED_SUBRESOURCE m;
		float fov = g_cam_fov > 0.1f && g_cam_fov < 3.0f ? g_cam_fov : 1.3f, fx = 1.0f / tanf(fov * 0.5f);
		float cp[84];
		int sun = 0;

		ID3D11DeviceContext_RSSetState(R.ctx, NULL);
		ID3D11DeviceContext_OMSetBlendState(R.ctx, NULL, NULL, 0xFFFFFFFF);
		ID3D11DeviceContext_OMSetDepthStencilState(R.ctx, NULL, 0);
		ID3D11DeviceContext_IASetInputLayout(R.ctx, NULL);
		ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11DeviceContext_VSSetShader(R.ctx, R.vs_blit, NULL, 0);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 5, nul);
		memset(cp, 0, sizeof cp);
		cp[0] = fx; cp[1] = fx * R.w / R.h; cp[2] = (float)R.scale; cp[3] = (float)R.scale;
		cp[4] = (float)R.w; cp[5] = (float)R.h; cp[6] = 1.0f / R.w; cp[7] = 1.0f / R.h;
		cp[8] = R.ao_radius; cp[9] = R.ao_strength; cp[10] = R.ssao ? 1.0f : 0.0f; cp[11] = R.sharpen;
		cp[19] = 0;
		cp[12] = (float)(R.frame & 255);
		{	/* ([d3d11] ssao_debug read once a second, not each frame: two reads of shim.ini from disk a call - with the
			 * other per-frame reads they were ~1% of the game thread, 9 Dec 2026 profile) */
			static int ssao_dbg; static unsigned at = ~0u;
			if (R.frame / 60 != at) { at = R.frame / 60; ssao_dbg = cfg_int("d3d11", "ssao_debug", 0); }
			cp[13] = (float)(g_r11_dbg >= 0 ? g_r11_dbg : ssao_dbg);
		}
		memcpy(cp + 40, R.lt, sizeof R.lt);	/* MLR's ambient and sun colours (r11_mlr_consts), for the shadows on lit objects */
		cp[43] = R.lt_ok && R.shadow_relight ? 1.0f : 0.0f;
		cp[47] = R.fxaa ? 1.0f : 0.0f;	/* FXAA in the composite (lt_sun.w) */
		cp[81] = g_r11_gbfirst ? 1.0f : 0.0f;	/* px_p.y: the occlusion's normal from the G-buffer first */
		cp[14] = R.bloom;
		cp[15] = R.bloom_thr;
		r11_sun_scan();
		if (R.sun_on && r11_sun_view(cp + 16)) {
			sun = 1;
			cp[19] = R.sun_strength;
			cp[20] = R.sun_len;
			cp[21] = R.sun_thick;
			if (R.sun_map && ((R.nsh && !R.wrapped) || (R.mlr_shadows && g_mlr_nshapes))) r11_shadow_pass(cp);
		} else if (R.mlr_replace && r11_sun_view(cp + 16))
			cp[19] = 0;	/* no sun shadows, but the sun's direction still lights what we draw: without it the
					 * ground went pinkish (lit by the ambient alone, 5 December) */
		r11_gt_mark(2);
		R.lk_post = 0;
		R.sun_mapped = cp[19] > 0 && cp[22] > 0.5f;
		R.fmap_on = cp[76] > 0.5f;
		if (cp[19] > 0 && R.lk_cur && R.lk_srv && R.lookup_shadows >= 2) {	/* the look-up sun's baked shadows with the sun's (baked_sun); the MLR shaders' left out (the next frame) */
			const float *c = r11_view();
			if (c) {
				memcpy(cp + 48, c, 4 * sizeof(float)); memcpy(cp + 52, c + 8, 4 * sizeof(float));
				memcpy(cp + 56, R.lk_c, 4 * sizeof(float)); cp[60] = 1.0f;
				R.lk_post = 1;
			}
		}
		cp[62] = R.glow;	/* weapon glow (lk_r3.z) */
		cp[63] = (float)R.ao_taps;	/* the occlusion's samples (lk_r3.w) */
		if (R.beams > 0 && R.mlr_replace && R.mlr_lights) cp[61] = R.beams * 0.000005f;	/* beams: per metre (100 = 0.05%: 1% made a 200 m beam a glare) */
		if (R.mlr_gbuffer && R.mlr_replace != 4 && (R.ssao || sun)) {
			{ uint32_t t0 = qpc_us(); r11_mlr_draw(NULL, 1); R.t_us[2] += qpc_us() - t0; }
			ID3D11DeviceContext_IASetPrimitiveTopology(R.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			cp[36] = 1.0f;
		}
		if (R.ao_half) {	/* gb_p.yzw: the occlusion at half size, and that size */
			cp[37] = 1.0f; cp[38] = (float)((R.w + 1) / 2); cp[39] = (float)((R.h + 1) / 2);
		}
		if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)R.cbp, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
			memcpy(m.pData, cp, sizeof cp);
			ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)R.cbp, 0);
		}
		ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 1, 1, &R.cbp);
		ID3D11DeviceContext_PSSetSamplers(R.ctx, 0, 1, &R.blit_sampler);
		if ((R.ssao || sun || R.fxaa) && R.msaa > 1) {	/* sample 0 of each pixel: its distance */
			v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)R.rw; v.Height = (float)R.rh; v.MinDepth = 0; v.MaxDepth = 1;
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.dres_rtv, NULL);
			ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
			ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_dres, NULL, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, &R.rt2_srv);
			ID3D11DeviceContext_Draw(R.ctx, 3, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 4, 1, nul);
		}
		r11_gt_mark(3);
		v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)R.w; v.Height = (float)R.h; v.MinDepth = 0; v.MaxDepth = 1;
		ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
		if (R.ssao || sun) {
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.ao_rtv, NULL);
			ID3D11DeviceContext_PSSetShader(R.ctx, R.ao_half ? R.ps_ao_h : R.ps_ao, NULL, 0);
			if (R.ao_half) {		/* half the size each way (the composite reads it by gb_p.zw) */
				D3D11_VIEWPORT q = v;
				q.Width = (float)((R.w + 1) / 2); q.Height = (float)((R.h + 1) / 2);
				ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &q);
			}
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 2, 1, &depth);
			if (cp[22] > 0.5f) {
				ID3D11DeviceContext_PSSetShaderResources(R.ctx, 6, 1, &R.smap_srv);
				ID3D11DeviceContext_PSSetSamplers(R.ctx, 1, 1, &R.smp_cmp);
			}
			if (cp[76] > 0.5f) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 16, 1, &R.fmap_srv);
			if (cp[36] > 0.5f) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 7, 1, &R.gb_srv);
			if (cp[60] > 0.5f) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 13, 1, &R.lk_srv);
			ID3D11DeviceContext_Draw(R.ctx, 3, 0);
			if (R.ao_half) ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
		}
		r11_gt_mark(4);
		if (R.bloom > 0) {			/* bright part, blurred across, then down */
			D3D11_VIEWPORT q = v;
			q.Width = (float)(R.w / 4); q.Height = (float)(R.h / 4);
			ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &q);
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.bla_rtv, NULL);
			ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_bright, NULL, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &R.resolved_srv);
			ID3D11DeviceContext_Draw(R.ctx, 3, 0);
			if (R.ngl && R.ps_glow && R.glow > 0) r11_glow(depth);
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.blb_rtv, NULL);
			ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_blur_h, NULL, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 5, 1, &R.bla_srv);
			ID3D11DeviceContext_Draw(R.ctx, 3, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 5, 1, nul);
			ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &R.bla_rtv, NULL);
			ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_blur_v, NULL, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 5, 1, &R.blb_srv);
			ID3D11DeviceContext_Draw(R.ctx, 3, 0);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 5, 1, nul);
			ID3D11DeviceContext_RSSetViewports(R.ctx, 1, &v);
		}
		ID3D11DeviceContext_OMSetRenderTargets(R.ctx, 1, &bbv, NULL);
		ID3D11DeviceContext_PSSetShader(R.ctx, R.ps_post, NULL, 0);
		if (R.bloom > 0) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 5, 1, &R.bla_srv);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 1, &R.resolved_srv);
		if (R.fxaa) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 2, 1, &depth);	/* (FXAA: not where the distance is 0) */
		if (R.ssao || sun) {
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 2, 1, &depth);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 3, 1, &R.ao_srv);
		}
		if (cp[61] > 0) {	/* the beams: MLR's lights (b3), the searchlight's shadow map, the distances */
			ID3D11DeviceContext_PSSetConstantBuffers(R.ctx, 3, 1, &R.cbf);
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 2, 1, &depth);
			if (R.spl_srv) ID3D11DeviceContext_PSSetShaderResources(R.ctx, 12, 1, &R.spl_srv);
			if (R.smp_cmp) ID3D11DeviceContext_PSSetSamplers(R.ctx, 1, 1, &R.smp_cmp);
		}
		ID3D11DeviceContext_Draw(R.ctx, 3, 0);
		ID3D11DeviceContext_PSSetShaderResources(R.ctx, 0, 8, nul);
	}
	/* the next frame: its draws, and the rings from a fresh start so a frame's draws stay */
	{	/* (counted for the log: frames with soft particles, glow draws) */
		static int fr; static long gd, sf;
		fr++; gd += R.ngl; sf += R.sp_copied || R.w_copied;
		if (fr >= 600) { say("d3d11: effects: soft particles in %ld of %d frames, %ld glow draws", sf, fr, gd); fr = 0; gd = sf = 0; }
	}
	{	/* levels of detail ([d3d11] lod_boost): the game picks a shape's or an effect's LOD by its distance squared plus an
		 * offset (ElementRenderer 0x819738, gosFX 0x8195B0; the debug menu's "+25/50/100m" make it positive: less detail) -
		 * set negative, the detailed models are kept this far and the switches move out; once a frame, over whatever set it */
		static float set = 1;
		if (R.lod_boost != 0 || set != 0) {
			float o = R.lod_boost >= 0 ? -R.lod_boost * R.lod_boost : R.lod_boost * R.lod_boost;	/* (negative: less detail, as the debug menu) */
			*(volatile float *)MW4D_ElementRenderer_LODOffsetSq = o;
			*(volatile float *)MW4D_gosFX_EffectLODOffsetSq = o;
			set = R.lod_boost;
		}
	}
	R.nsh = 0;
	R.ngl = 0;
	R.wrapped = 0;
	if (R.vbpos > R11_VB_BYTES / 2) R.vbpos = R11_VB_BYTES;
	if (R.ibpos > R11_IB_BYTES / 2) R.ibpos = R11_IB_BYTES;
	R.fresh = 1;			/* a start from the top here is not a wrap within a frame */
	ID3D11RenderTargetView_Release(bbv);
	if (R.mlr_draw && ((!R.mlr_gbuffer && !R.mlr_replace) || R.mlr_replace == 2 || R.mlr_replace == 3)) r11_mlr_draw(bbv, 0);
	if (R.mlr_debug) { mlr_dump_once(); mlr_dump_detail(); r11_mlr_debug(bbv); }
	if (g_mlr_nflight > 2) {		/* research: the frame's other lights (not ambient, sun) */
		static DWORD told;
		if (GetTickCount() - told > 3000) {
			int j;
			told = GetTickCount();
			for (j = 0; j < g_mlr_nflight; j++) {
				const float *L = (const float *)g_mlr_flight[j];
				DWORD vt;
				if (!mlr_readable(L, 0x80)) continue;
				vt = *(const DWORD *)L;
				if (vt == MW4VT_MidLevelRenderer_MLRAmbientLight || vt == SUN_VTABLE || vt == SHADOW_LIGHT_VTABLE || vt == LOOKUP_SUN_VTABLE) continue;
				say("mlr: frame light %p vt %08lX: %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g", (void *)L, (unsigned long)vt,
				    L[1], L[2], L[3], L[4], L[5], L[6], L[7], L[8], L[9], L[10], L[11], L[12], L[13], L[14], L[15], L[16], L[17], L[18], L[19], L[20],
				    L[21], L[22], L[23], L[24], L[25], L[26], L[27], L[28]);
				if (mlr_readable(L, 0x100))
					say("mlr: frame light %p +0x74: %g %g %g %g %g %g %g %g | %g %g %g %g %g %g %g %g | %g %g %g %g %g %g %g %g | %08lX %08lX %08lX %08lX", (void *)L,
					    L[29], L[30], L[31], L[32], L[33], L[34], L[35], L[36], L[37], L[38], L[39], L[40], L[41], L[42], L[43], L[44],
					    L[45], L[46], L[47], L[48], L[49], L[50], L[51], L[52], ((const DWORD *)L)[53], ((const DWORD *)L)[54], ((const DWORD *)L)[55], ((const DWORD *)L)[56]);
			}
		}
	}
	if (GR.ready) { uint32_t t0 = qpc_us(); r11_grass_map(); R.t_us[3] += qpc_us() - t0; }
	/* MLR's textures looked for until their pool is found: the scene pass waits for it, and only the G-buffer's pass
	 * had looked - without the G-buffer (or with neither occlusion nor sun shadows) the game drew its own world all
	 * along, and with game_lightmaps off for ours, without its light maps (24 December 2026) */
	if (R.mlr_replace == 1 && !g_mlr_pool && g_mlr_tscan) mlr_tex_scan();
	mlr_frame_done();
	mlr_tex_sweep();
	if (g_mlr_nlight) {			/* research: MLR's lights - vtable, intensity, colour */
		static DWORD told;
		if (GetTickCount() - told > 15000) {
			int j;
			told = GetTickCount();
			for (j = 0; j < g_mlr_nlight; j++) {
				const float *L = (const float *)g_mlr_light[j];
				if (mlr_readable(L, 0x48))
					say("mlr: light %d of %d: %p vtable %08lX, %08lX, intensity %g, colour %g %g %g; +18: %g %g %g %g", j, g_mlr_nlight, (void *)L,
					    (unsigned long)((const DWORD *)L)[0], (unsigned long)((const DWORD *)L)[1], L[2], L[3], L[4], L[5], L[6], L[7], L[8], L[9]);
			}
		}
	}
	if (g_mlr_clipper && R.mlr_hide) {	/* research: the clipper, for its camera-to-clip matrix */
		static int dumped;
		if (++dumped == 600 && mlr_readable(g_mlr_clipper, 0x300)) {
			const float *f = g_mlr_clipper;
			const DWORD *d = g_mlr_clipper;
			int j;
			say("mlr: the clipper at %p, vtable %08lX", g_mlr_clipper, (unsigned long)d[0]);
			for (j = 0; j < 0x300 / 4; j += 8)
				say("mlr: clipper +%03X: %g %g %g %g %g %g %g %g", j * 4, f[j], f[j + 1], f[j + 2], f[j + 3], f[j + 4], f[j + 5], f[j + 6], f[j + 7]);
		}
	}
	if (g_mlr_sd[0]) {
		static DWORD told;
		if (GetTickCount() - told > 10000) {
			told = GetTickCount();
			say("mlr: draws this frame: MLR's opaque %d (%d tris), blended %d (%d), no z-write %d (%d); others %d (%d)%s",
			    R.mlr_n[0], R.mlr_t[0], R.mlr_n[1], R.mlr_t[1], R.mlr_n[2], R.mlr_t[2], R.mlr_n[3], R.mlr_t[3],
			    R.mlr_hide ? " - MLR's left out" : "");
			if (R.mlr_replace == 1)
				say("mlr: drawn by us in the scene: %d runs, %d triangles; %d primitives without a texture (%d draws left to the game); %d MLR textures, %d GameOS ones",
				    R.mlr_in_runs, R.mlr_in_tris, R.mlr_in_notex, R.mlr_kept, g_nmlr_tex, g_ngos_tex);
		}
		memset(R.mlr_n, 0, sizeof R.mlr_n);
		memset(R.mlr_t, 0, sizeof R.mlr_t);
		R.mlr_upto = 0;
		if (++R.t_frames >= 600) {	/* every 10 s or so: our passes' CPU time per frame */
			say("d3d11: world draw parts per frame: tex scan %.2f ms, normals pre-pass %.2f, main loop %.2f; %.1f calls a frame",
			    R.tw[0] / R.t_frames / 1000, R.tw[1] / R.t_frames / 1000, R.tw[2] / R.t_frames / 1000, (double)R.t_calls / R.t_frames);
			memset(R.tw, 0, sizeof R.tw); R.t_calls = 0;
			say("d3d11: memory checks per frame: %u, of them system calls %u (kept shapes' %u, refused %u; up to %u regions a frame; whole clears %.1f a frame)",
			    g_mlr_nread / R.t_frames, g_mlr_nvq / R.t_frames, g_mlr_nvqf / R.t_frames, g_mlr_nvqno / R.t_frames, g_mlr_nokmax, (double)g_vm_clears / R.t_frames);
			say("d3d11:   regions asked: private %u, image %u, mapped %u, other %u; memory map changes by range %.1f a frame, %u regions dropped by them",
			    g_vm_types[0], g_vm_types[1], g_vm_types[2], g_vm_types[3], (double)g_vm_ranges / R.t_frames, g_vm_dropped);
			g_vm_clears = g_vm_ranges = g_vm_dropped = 0; memset(g_vm_types, 0, sizeof g_vm_types);
			{ int q; for (q = 0; q < 16 && g_mlr_noc[q].from; q++) {
				if (g_mlr_noc[q].n > R.t_frames) {
					HMODULE mod = NULL;
					GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)g_mlr_noc[q].from, &mod);
					say("d3d11:   refused from %08lX (as linked; %u a frame), e.g. %p", (unsigned long)((char *)g_mlr_noc[q].from - (char *)mod + 0x67500000),
					    g_mlr_noc[q].n / R.t_frames, g_mlr_noc[q].p);
				}
				g_mlr_noc[q].n = 0; } }
			g_mlr_nvqf = g_mlr_nvqno = g_mlr_nokmax = 0;
			g_mlr_nread = g_mlr_nvq = 0;
			say("d3d11: our CPU per frame: world %.2f ms, shadow map %.2f (far %.2f), G-buffer %.2f, grass map %.2f, grass %.2f",
			    R.t_us[0] / R.t_frames / 1000, R.t_us[1] / R.t_frames / 1000, R.t_far_us / R.t_frames / 1000, R.t_us[2] / R.t_frames / 1000,
			    R.t_us[3] / R.t_frames / 1000, R.t_us[4] / R.t_frames / 1000);
			if (GT.n)
				say("d3d11: GPU per frame: scene %.2f ms, shadow map %.2f, G-buffer %.2f, occlusion %.2f, composite %.2f (%d frames timed); "
				    "our world's draws %.2f; the CPU in Present %.2f ms, in Map %.2f (world %.2f, casters %.2f, their matrices %.2f, rings %.2f)",
				    GT.sum[1] / GT.n, GT.sum[2] / GT.n, GT.sum[3] / GT.n, GT.sum[4] / GT.n, GT.sum[5] / GT.n, GT.n,
				    GT.world_n ? GT.world_sum / GT.world_n : 0.0, R.t_present / R.t_frames / 1000, R.t_map / R.t_frames / 1000,
				    R.t_mapk[0] / R.t_frames / 1000, R.t_mapk[1] / R.t_frames / 1000, R.t_mapk[2] / R.t_frames / 1000, R.t_mapk[3] / R.t_frames / 1000);
			memset(GT.sum, 0, sizeof GT.sum); GT.n = 0; GT.world_sum = 0; GT.world_n = 0;
			if (R.t_shn[0] && R.t_shn[1])
				say("d3d11: the shadow map's meshes per frame (this run): %.2f ms without the far map (%d frames), %.2f with it (%d)",
				    R.t_sh[0] / R.t_shn[0] / 1000, R.t_shn[0], R.t_sh[1] / R.t_shn[1] / 1000, R.t_shn[1]);
			if (R.t_spln[1] + R.t_spln[2] + R.t_spln[3] + R.t_spln[4])
				say("d3d11: the searchlights' shadow pass per frame (this run), by how many cast: 1 %.2f ms (%d frames), 2 %.2f (%d), 3 %.2f (%d), 4 %.2f (%d)",
				    R.t_spln[1] ? R.t_spl[1] / R.t_spln[1] / 1000 : 0, R.t_spln[1], R.t_spln[2] ? R.t_spl[2] / R.t_spln[2] / 1000 : 0, R.t_spln[2],
				    R.t_spln[3] ? R.t_spl[3] / R.t_spln[3] / 1000 : 0, R.t_spln[3], R.t_spln[4] ? R.t_spl[4] / R.t_spln[4] / 1000 : 0, R.t_spln[4]);
			if (R.t_pntn) say("d3d11: the point lights' shadow pass per frame with any (this run): %.2f ms (%d frames)", R.t_pnt / R.t_pntn / 1000, R.t_pntn);
			memset(R.t_us, 0, sizeof R.t_us); R.t_far_us = 0; R.t_frames = 0; R.t_present = 0; R.t_map = 0; memset(R.t_mapk, 0, sizeof R.t_mapk);
		}
		R.mlr_in_runs = R.mlr_in_tris = R.mlr_in_notex = R.mlr_kept = 0;
		if (R.dump_now) {		/* the frame dump ends */
			if (R.dump_f) { fclose(R.dump_f); R.dump_f = NULL; }
			R.dump_now = 0;
			say("d3d11: frame dump written (%d draws and primitives)", R.dump_n);
		}
		if (R.dump_req) {		/* and starts with the next frame */
			char path[MAX_PATH];
			const float *cv = r11_view();
			R.dump_req = 0;
			snprintf(path, sizeof path, "%sd3d11-frame-dump.txt", g_dir);
			if ((R.dump_f = fopen(path, "w"))) {
				R.dump_now = 1; R.dump_n = 0;
				fprintf(R.dump_f, "frame %lu, point %d %d (game pixels of %dx%d); camera %.1f %.1f %.1f\n", (unsigned long)R.frame + 1, R.dump_x, R.dump_y, R.w, R.h,
					cv ? cv[3] : 0, cv ? cv[7] : 0, cv ? cv[11] : 0);
			}
		}
		R.wl = R.wl_next; R.wl_ok = R.wl_next_ok;
		R.wl_next_ok = 0;
		if (R.wl_want) {
			static DWORD lt;
			if (GetTickCount() - lt > 10000) {
				lt = GetTickCount();
				if (R.wl_n) say("d3d11: grass: %d flat see-through pieces within 150 m in 10 s, %d of 25 m2 or more (the largest %.0f m2)%s%.2f m",
						R.wl_n, R.wl_big, R.wl_maxa, R.wl_ok ? ": water, no blades below " : "; the last frame's level ", R.wl_ok ? R.wl : R.wl_next);
				R.wl_n = R.wl_big = 0; R.wl_maxa = 0;
			}
		}
		if (R.water_on) {
			static DWORD wt;
			if (GetTickCount() - wt > 10000) { wt = GetTickCount(); say("d3d11: water: %d draws this frame (sun colour %.2f %.2f %.2f)", R.w_n, R.w_col[0], R.w_col[1], R.w_col[2]); }
			R.w_n = 0;
		}
		R.nfrun = R.mlrf_n = 0;
		if (g_ndrawn_surf) {			/* (a display's that drew none of ours: not a generation) */
			memcpy(g_drawn_old[g_drawn_gen], g_drawn_surf, sizeof g_drawn_surf);
			g_drawn_gen = (g_drawn_gen + 1) % R11_SURF_GENS;
		}
		memset(g_drawn_surf, 0, sizeof g_drawn_surf);
		if (R.w_copied) {		/* the copies are the frame end's own targets: let go of them */
			ID3D11ShaderResourceView *none[2] = { NULL, NULL };
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 10, 2, none);
			R.w_copied = 0;
		}
		if (R.sp_copied) {		/* (soft particles' copy: the same target) */
			ID3D11ShaderResourceView *none = NULL;
			ID3D11DeviceContext_PSSetShaderResources(R.ctx, 11, 1, &none);
			R.sp_copied = 0;
		}
		g_ndrawn_surf = 0;
		R.frun_ok = 1;
		if (R.fs[0] > 20) {
			double den = R.fs[0] * R.fs[3] - R.fs[1] * R.fs[1];
			if (den > 1e-6) {
				double b = (R.fs[0] * R.fs[4] - R.fs[1] * R.fs[2]) / den, a = (R.fs[2] - b * R.fs[1]) / R.fs[0];
				if (b < 0) { R.fog_a = (float)a; R.fog_b = (float)b; }
			}
		}
		{
			static DWORD fogtold;
			if (R.mlr_replace && GetTickCount() - fogtold > 10000) {
				fogtold = GetTickCount();
				say("mlr: the fog: %.0f samples, f = %.3f %+.5f * distance (clear at %.0f m, full at %.0f m; ours x%.2f)", R.fs[0], R.fog_a, R.fog_b,
				    R.fog_b < 0 ? (1 - R.fog_a) / R.fog_b : 0, R.fog_b < 0 ? -R.fog_a / R.fog_b : 0, R.fog_scale);
			}
		}
		r11_fog_end();
		memset(R.fs, 0, sizeof R.fs);
	}
	if (R.snap_post) {
		R.snap_post = 0;
		r11_save(bb, d, "post");
	}
	ID3D11Texture2D_Release(bb);
	r11_gt_end();
	{ uint32_t t0 = qpc_us(); hr = IDXGISwapChain1_Present(R.sc, 0, 0); R.t_present += qpc_us() - t0; }
	if (FAILED(hr)) { r11_fail("Present", hr); return 0; }
	r11_gt_begin();
	if (++R.frame == 1) say("d3d11: first frame presented");
	if (R.frame == 120 && cfg_int("d3d11", "cam_dump", 0)) {	/* research: MLR's lights, found by their vtables */
		static const DWORD vts[] = { 0x6F8994, 0x6F6AA8, 0x6F8B7C, 0x6F8A90 };
		static const char *const names[] = { "MLRTexturePool", "MLRTexture", "GOSImage", "GOSImagePool" };
		MEMORY_BASIC_INFORMATION mi;
		char *a = (char *)0x10000;
		char path[MAX_PATH];
		FILE *f;
		int found = 0;
		snprintf(path, sizeof path, "%sd3d11-objects.txt", g_dir);
		f = fopen(path, "a");
		while (f && (ULONG_PTR)a < mem_top() && VirtualQuery(a, &mi, sizeof mi) == sizeof mi) {
			if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD)) {
				DWORD *p = (DWORD *)mi.BaseAddress, *e = (DWORD *)((char *)mi.BaseAddress + mi.RegionSize);
				for (; p + 64 <= e && found < 40; p++) {
					int k;
					for (k = 0; k < 4 && *p != vts[k]; k++) ;
					if (k < 4) {
						const float *fl = (const float *)p;
						int j;
						fprintf(f, "%s %p", names[k], (void *)p);
						for (j = 0; j < 32; j++) fprintf(f, " %08lX", (unsigned long)((const DWORD *)fl)[j]);
						fputc(10, f);
						found++;
					}
				}
			}
			a = (char *)mi.BaseAddress + mi.RegionSize;
		}
		if (f) fclose(f);
		say("d3d11: research: %d MLR lights written to d3d11-lights.txt", found);
	}
	if (g_cam_obj && R.frame % 60 == 0 && cfg_int("d3d11", "cam_dump", 0)) {	/* research: the camera's memory, once a second */
		char path[MAX_PATH];
		FILE *f;
		snprintf(path, sizeof path, "%sd3d11-cam.txt", g_dir);
		if ((f = fopen(path, "a"))) {
			const float *c = (const float *)g_cam_obj;
			int k;
			fprintf(f, "%lu %p", (unsigned long)R.frame, g_cam_obj);
			for (k = 0; k < 256; k++) fprintf(f, " %.5g", c[k]);
			fputc(10, f);
			fclose(f);
		}
	}
	if (GetTickCount() - R.tick > 10000) {
		R.tick = GetTickCount();
		{
			MEMORYSTATUSEX ms;
			ms.dwLength = sizeof ms;
			if (GlobalMemoryStatusEx(&ms))
				say("d3d11: the game's address space: %lu MB used of %lu MB",
				    (unsigned long)((ms.ullTotalVirtual - ms.ullAvailVirtual) >> 20), (unsigned long)(ms.ullTotalVirtual >> 20));
		}
		say("d3d11: frame %lu: %lu draws, %lu triangles a frame; %d textures, %lu uploads so far; "
		    "HD pictures %lu (%lu compressed), %.0f MB on the card",
		    (unsigned long)R.frame, (unsigned long)(R.draws / (R.frame ? R.frame : 1)),
		    (unsigned long)(R.tris / (R.frame ? R.frame : 1)), R.ntx, (unsigned long)R.uploads,
		    (unsigned long)R.hd_made, (unsigned long)R.hd_bc, R.hd_mb);
	}
	return 1;
}

/* A texture of ours into a BMP beside the shim's snapshots. */
static void r11_save(ID3D11Texture2D *src, struct dev *d, const char *what)
{
	D3D11_TEXTURE2D_DESC td;
	D3D11_MAPPED_SUBRESOURCE m;
	ID3D11Texture2D *st = NULL;
	uint32_t *rgb;
	char path[MAX_PATH];
	UINT y;

	ID3D11Texture2D_GetDesc(src, &td);
	td.Usage = D3D11_USAGE_STAGING;
	td.BindFlags = 0;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	td.MiscFlags = 0;
	if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &st))) return;
	ID3D11DeviceContext_CopyResource(R.ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
	if (SUCCEEDED(ID3D11DeviceContext_Map(R.ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		rgb = malloc((size_t)td.Width * td.Height * 4);
		if (rgb) {
			for (y = 0; y < td.Height; y++) memcpy(rgb + y * td.Width, (char *)m.pData + y * m.RowPitch, td.Width * 4);
			snprintf(path, sizeof path, "%ssnap-%s%s%d-%05u-%s.bmp", g_dir, g_tag, KIND[d->kind], d->serial, d->frames + 1, what);
			write_bmp(path, rgb, td.Width, td.Height);
			say("snapshot %s", path);
			free(rgb);
		}
		ID3D11DeviceContext_Unmap(R.ctx, (ID3D11Resource *)st, 0);
	}
	ID3D11Texture2D_Release(st);
}

/* A snapshot. With Direct3D 7 drawing too ([d3d11] d3d7_draws = 1): this
 * frame as we drew it (before the occlusion), beside the shim's of Direct3D
 * 7's picture, and 1 - the shim then reads that back. Otherwise only the
 * picture as presented is saved, from the next frame, and 0: the frame is
 * presented as usual (reading back Direct3D 7's empty picture and drawing it
 * into the window over the swap chain is no use, and costs memory). */
static int r11_snapshot(struct dev *d)
{
	if (!R.active || !R.dev7 || d != R.d || !R.scene_drawn) return 0;
	if (!R.d3d7_draws) {
		d->snapped = g_snapreq;
		R.snap_post = 1;
		return 0;
	}
	if (R.msaa > 1)
		ID3D11DeviceContext_ResolveSubresource(R.ctx, (ID3D11Resource *)R.resolved, 0, (ID3D11Resource *)R.rt, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	else
		ID3D11DeviceContext_CopyResource(R.ctx, (ID3D11Resource *)R.resolved, (ID3D11Resource *)R.rt);
	r11_save(R.resolved, d, "d3d11");
	R.snap_post = 1;
	return 1;
}

/* Whether the Direct3D 7 device should draw too. */
static int r11_d3d7_draws(void *dev7)
{
	return !r11_mine(dev7) || R.d3d7_draws || g_tv_pass;	/* (the pod's MFD target view: the game's own picture, see g_tv_pass) */
}

/* ------------------------------------------------ the shapes captured (the control port's "mlrcap")
 * For the Mech Bay's models: every shape MLR draws for 0.4 s, in every view (the radar's turning 'Mech
 * among them), to <game>\mlrcap\cap-<tick>.txt - per shape its view (clipper, and the clipper's camera),
 * its matrix (3x4, rows), per primitive its vertices (local), uv, 8-bit indices and texture; the textures
 * to mlrcap\tex\<name>.png, named as d3d11\textures' pictures are (so an HD one can stand in). */
static FILE *g_cap_f;
static DWORD g_cap_shapes;

static void r11_cap_texture(LPDIRECTDRAWSURFACE7 s, char *name, size_t n)
{
	DDSURFACEDESC2 sd;
	struct r11_tex tt;
	uint32_t *px;
	char path[MAX_PATH];

	memset(&sd, 0, sizeof sd);
	sd.dwSize = sizeof sd;
	if (FAILED(IDirectDrawSurface7_GetSurfaceDesc(s, &sd)) || (sd.ddpfPixelFormat.dwFlags & DDPF_FOURCC)) return;
	if (!sd.dwWidth || !sd.dwHeight || sd.dwWidth > 4096 || sd.dwHeight > 4096) return;
	memset(&tt, 0, sizeof tt);
	tt.w = sd.dwWidth; tt.h = sd.dwHeight; tt.bits = sd.ddpfPixelFormat.dwRGBBitCount;
	tt.rm = sd.ddpfPixelFormat.dwRBitMask; tt.gm = sd.ddpfPixelFormat.dwGBitMask; tt.bm = sd.ddpfPixelFormat.dwBBitMask;
	tt.am = (sd.ddpfPixelFormat.dwFlags & DDPF_ALPHAPIXELS) ? sd.ddpfPixelFormat.dwRGBAlphaBitMask : 0;
	if (!(px = malloc((size_t)tt.w * tt.h * 4))) return;
	if (r11_read_level(s, px, tt.w, tt.h, &tt)) {
		r11_tex_name(name, n, px, tt.w, tt.h);
		snprintf(path, sizeof path, "%smlrcap\\tex\\%s.png", g_dir, name);
		if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) r11_pic_save(path, px, tt.w, tt.h);
	}
	free(px);
}

static void r11_mlr_capture(void *clipper, DWORD *info)
{
	const float *M, *cam;
	void **prims;
	int np, k;

	if (GetTickCount() >= g_mlr_cap_until) {		/* over */
		if (g_cap_f) { fprintf(g_cap_f, "end %lu shapes\n", (unsigned long)g_cap_shapes); fclose(g_cap_f); g_cap_f = NULL; say("mlrcap: %lu shapes", (unsigned long)g_cap_shapes); }
		g_mlr_cap_until = 0;
		return;
	}
	if (!g_cap_f) {
		char path[MAX_PATH];
		int i;
		snprintf(path, sizeof path, "%smlrcap", g_dir); CreateDirectoryA(path, NULL);
		snprintf(path, sizeof path, "%smlrcap\\tex", g_dir); CreateDirectoryA(path, NULL);
		snprintf(path, sizeof path, "%smlrcap\\cap-%lu.txt", g_dir, (unsigned long)GetTickCount());
		if (!(g_cap_f = fopen(path, "w"))) { g_mlr_cap_until = 0; return; }
		g_cap_shapes = 0;
		if (!g_mlr_pool) {				/* the textures' pool, found now (the menus do not look for it) */
			if (!g_mlr_tscan) g_mlr_tscan = (char *)0x10000;
			for (i = 0; i < 400 && g_mlr_tscan; i++) mlr_tex_scan();
		}
		fprintf(g_cap_f, "mlrcap 1 pool %p\n", (const void *)g_mlr_pool);
	}
	if (!info || !info[0] || !mlr_readable((const void *)info[8], 48)) return;
	M = (const float *)info[8];
	np = mlr_shape_prims((void *)info[0], &prims);
	cam = mlr_readable((const BYTE *)clipper + 0x44, 48) ? (const float *)((const BYTE *)clipper + 0x44) : NULL;
	fprintf(g_cap_f, "shape %p clipper %p prims %d\nm", (void *)info[0], clipper, np);
	for (k = 0; k < 12; k++) fprintf(g_cap_f, " %g", M[k]);
	fprintf(g_cap_f, "\ncam");
	for (k = 0; k < 12; k++) fprintf(g_cap_f, " %g", cam ? cam[k] : 0.0f);
	fputc('\n', g_cap_f);
	g_cap_shapes++;
	for (k = 0; k < np; k++) {
		const float *pv, *uv;
		const BYTE *ix;
		int nv, ni, nuv, j;
		char name[48] = "-";
		LPDIRECTDRAWSURFACE7 surf;
		if (!mlr_readable(prims[k], 0x50) || !mlr_prim(prims[k], &pv, &nv, &ix, &ni)) continue;
		uv = *(const float **)((const BYTE *)prims[k] + 0x1C);
		nuv = *(const int *)((const BYTE *)prims[k] + 0x20);
		if (nuv < nv || !mlr_readable(uv, (size_t)nv * 8)) nuv = 0;
		if ((surf = mlr_prim_surface(prims[k]))) r11_cap_texture(surf, name, sizeof name);
		fprintf(g_cap_f, "prim vt %08lX nv %d ni %d uv %d tex %s handle %lX\n", *(const unsigned long *)prims[k], nv, ni, nuv ? 1 : 0, name,
			(unsigned long)(*(const DWORD *)((const BYTE *)prims[k] + 0x24) & 0xFFFF));
		for (j = 0; j < nv; j++) fprintf(g_cap_f, "v %g %g %g\n", pv[j * 3], pv[j * 3 + 1], pv[j * 3 + 2]);
		for (j = 0; nuv && j < nv; j++) fprintf(g_cap_f, "t %g %g\n", uv[j * 2], uv[j * 2 + 1]);
		fprintf(g_cap_f, "i");
		for (j = 0; j < ni; j++) fprintf(g_cap_f, " %u", ix[j]);
		fputc('\n', g_cap_f);
	}
}

#include "r11radar.c"
#include "r11flip.c"
#include "r11lamps.c"

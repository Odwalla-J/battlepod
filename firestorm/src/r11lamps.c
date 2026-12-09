/* r11lamps.c: street lamps where a city map's ground shows their light ([d3d11] street_lamps, default 1).
 *
 * Included by r11.c. BigCity's lamps were baked into its ground's light layer as pools of light, but the
 * map places no lamps (its maps carry no culturals). FirestormPlay\tools\mw4res\lamps.py finds the pools and writes
 * d3d11\lamps\MISSION.txt - each lamp's place as a uv of the map's look-up sun grid (r11_lookup_grid: world
 * = its far corner - uv x its size) and the way to its partner across the street - and the game's own lamp,
 * props.mw4's culturals\urban_streetlight, as d3d11\lamps\urban_streetlight.erf. The game builds it as an
 * MLRShape from that file (MLRShape::Make 0x4CAD70 over a Stuff::MemoryStream, ctor 0x482810), and each
 * frame the lamps near the camera are drawn through MLRClipper::DrawShape as the game draws any shape - so
 * the renderer records them with the rest (lit, shadowed, the game's textures). Visual only: the game does
 * not know them ('Mechs walk through them). Their height: the ground's, found under each lamp in the
 * terrain's patches as they are drawn. */

#define MLR_SHAPE_MAKE MW4F_MidLevelRenderer_MLRShape_Make		/* MLRShape *__cdecl (MemoryStream *, int MLR version) */
#define MEMSTREAM_CTOR MW4F_Stuff_MemoryStream_ctor		/* thiscall (const void *data, DWORD size, DWORD where to start), RET 0xC: +0x10 its start, +0x14 the place, +0x1C its size */
#define LAMPS_NEAR 450.0f		/* drawn within this of the camera */
#define LAMPS_MAX_DRAWN 200

typedef void *(__cdecl *lamp_make_t)(void *stream, int version);
typedef void *(__fastcall *lamp_ms_t)(void *self, void *edx, const void *data, DWORD size, DWORD at);

struct r11_lamp { float u, v, du, dv, x, z, y; int hy; float m[12], im[12]; };
static struct r11_lamp *g_slamp;
static int *g_lamp_byx, g_lamp_byxn = -1;
static float *g_lamp_x0;			/* their x as sorted (a placed lamp's x moves an arm's length after) */	/* the lamps' indices by x (as loaded), for r11_lamps_ground: each terrain patch drawn
						 * had looked at every lamp - BigCity's thousands, ~6% of the game thread (9 Dec 2026) */
static int g_nslamp, g_lamps_inside;
static const void *g_lamps_for;		/* the look-up light they were placed by (a map's) */
static void *g_lamp_shape;
static DWORD g_lamps_frame;
static float g_lamp_arm[3];		/* the model's head, from its pole, in its own space */

/* The mission's name from the look-up light's map name (+0xA4: "content\missions\NAME\..."). */
static int r11_lamps_mission(const BYTE *L, char *out, int n)
{
	const char *s = NULL, *a, *b;
	const void *p;
	if (!mlr_readable(L + 0xA4, 4)) return 0;
	p = *(const void *const *)(L + 0xA4);
	if (mlr_readable(p, 16) && strstr((const char *)p, "issions")) s = p;	/* a char * */
	else if (mlr_readable(p, 12) && mlr_readable(((const void *const *)p)[2], 16)) s = ((const char *const *)p)[2];	/* an MString's text */
	if (!s || !(a = strstr(s, "issions\\"))) return 0;
	a += 8;
	if (!(b = strchr(a, '\\')) || b - a >= n) return 0;
	memcpy(out, a, b - a); out[b - a] = 0;
	return 1;
}

static void r11_lamps_load(const BYTE *L)
{
	char m[64], p[MAX_PATH], line[128];
	FILE *f;
	BYTE *erf = NULL;
	long sz;
	int i;
	g_lamps_for = L;
	g_nslamp = 0;
	g_lamp_byxn = -1;
	if (!r11_lamps_mission(L, m, sizeof m)) { say("d3d11: street lamps: the map's name not found"); return; }
	snprintf(p, sizeof p, "%sd3d11\\lamps\\%s.txt", g_dir, m);
	if (!(f = fopen(p, "r"))) return;		/* (no lamps for this map) */
	if (!g_slamp) g_slamp = calloc(8192, sizeof *g_slamp);
	while (g_slamp && g_nslamp < 8192 && fgets(line, sizeof line, f)) {
		struct r11_lamp *q = &g_slamp[g_nslamp];
		if (line[0] == '#' || sscanf(line, "%f %f %f %f", &q->u, &q->v, &q->du, &q->dv) != 4) continue;
		q->x = R.lk_c[0] - q->u / R.lk_c[2];
		q->z = R.lk_c[1] - q->v / R.lk_c[3];
		q->hy = 0;
		g_nslamp++;
	}
	fclose(f);
	if (!g_lamp_shape) {				/* the model, once */
		snprintf(p, sizeof p, "%sd3d11\\lamps\\urban_streetlight.erf", g_dir);
		if ((f = fopen(p, "rb"))) {
			fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
			if (sz > 64 && sz < 1 << 20 && (erf = malloc(sz)) && fread(erf, 1, sz, f) != (size_t)sz) { free(erf); erf = NULL; }
			fclose(f);
		}
		for (i = 0; erf && i + 28 < sz; i++)
			if (!memcmp(erf + i, "#RLM", 4)) {	/* "#RLM", its version; a LOD's 3 words; class 0x4B (an MLRShape), the shape */
				int ver = *(const int *)(erf + i + 4);
				static BYTE ms[64];
				if (*(const DWORD *)(erf + i + 20) != 0x4B || ver < 10 || ver > 0x12) break;
				memset(ms, 0, sizeof ms);
				((lamp_ms_t)MEMSTREAM_CTOR)(ms, NULL, erf + i + 24, (DWORD)(sz - i - 24), 0);
				g_lamp_shape = ((lamp_make_t)MLR_SHAPE_MAKE)(ms, ver);	/* (the file is kept: the shape may point into it) */
				break;
			}
		if (g_lamp_shape) {			/* its pole and head: the head is the point farthest out from the pole's axis */
			void **prims;
			int np = mlr_shape_prims(g_lamp_shape, &prims), k, e;
			float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f }, fr = 0;
			for (k = 0; k < np; k++) {
				const float *pv; const BYTE *ix; int nv, ni;
				if (!mlr_prim(prims[k], &pv, &nv, &ix, &ni)) continue;
				for (e = 0; e < nv; e++) {
					int c;
					float h = pv[e * 3] * pv[e * 3] + pv[e * 3 + 2] * pv[e * 3 + 2];
					for (c = 0; c < 3; c++) { mn[c] = fminf(mn[c], pv[e * 3 + c]); mx[c] = fmaxf(mx[c], pv[e * 3 + c]); }
					if (h > fr) { fr = h; g_lamp_arm[0] = pv[e * 3]; g_lamp_arm[1] = pv[e * 3 + 1]; g_lamp_arm[2] = pv[e * 3 + 2]; }
				}
			}
			if (mx[0] > mn[0]) {	/* the arm: from the pole (the box's middle across) to the head's side, level (the farthest corner leaned it 8 degrees) */
				float cx = (mn[0] + mx[0]) * 0.5f, cz = (mn[2] + mx[2]) * 0.5f;
				g_lamp_arm[0] = fabsf(g_lamp_arm[0] - cx) > fabsf(g_lamp_arm[2] - cz) ? g_lamp_arm[0] : cx;
				g_lamp_arm[2] = g_lamp_arm[0] == cx ? g_lamp_arm[2] : cz;
			}
			say("d3d11: street lamp model: %d primitives, box %.2f %.2f %.2f to %.2f %.2f %.2f, head at %.2f %.2f %.2f",
			    np, mn[0], mn[1], mn[2], mx[0], mx[1], mx[2], g_lamp_arm[0], g_lamp_arm[1], g_lamp_arm[2]);
		} else {
			say("d3d11: street lamps: no model (%s)", erf ? "not built" : "d3d11\\lamps\\urban_streetlight.erf missing");
			free(erf);
		}
	}
	say("d3d11: street lamps: %d for %s", g_nslamp, m);
}

static int r11_lamp_xcmp(const void *a, const void *b)
{
	float d = g_slamp[*(const int *)a].x - g_slamp[*(const int *)b].x;
	return d < 0 ? -1 : d > 0;
}

static int r11_lamps_placed(void)
{
	int j, n = 0;
	for (j = 0; j < g_nslamp; j++) n += g_slamp[j].hy != 0;
	return n;
}

/* A terrain patch drawn: the ground's height under the lamps it covers (their triangles, in x and z). */
static void r11_lamps_ground(void *shape, const float *M)
{
	void **prims;
	int np = mlr_shape_prims(shape, &prims), k, t, j, lo, hi, jj;
	float w[3], r = r11_shape_sphere(shape, M, w), near2 = (LAMPS_NEAR + 100) * (LAMPS_NEAR + 100);
	const float *c = r11_view();
	if (r <= 0 || np <= 0 || !c) return;
	if (g_lamp_byxn != g_nslamp) {		/* (the index, once a load) */
		free(g_lamp_byx); free(g_lamp_x0);
		g_lamp_byx = g_nslamp > 0 ? malloc(sizeof(int) * g_nslamp) : NULL;
		g_lamp_x0 = g_nslamp > 0 ? malloc(sizeof(float) * g_nslamp) : NULL;
		if (!g_lamp_byx || !g_lamp_x0) { g_lamp_byxn = -1; return; }
		for (j = 0; j < g_nslamp; j++) g_lamp_byx[j] = j;
		qsort(g_lamp_byx, g_nslamp, sizeof(int), r11_lamp_xcmp);
		for (j = 0; j < g_nslamp; j++) g_lamp_x0[j] = g_slamp[g_lamp_byx[j]].x;
		g_lamp_byxn = g_nslamp;
	}
	static int full = -1;
	if (full < 0) full = cfg_int("d3d11", "lamps_fullscan", 0);	/* research: 1 every lamp, as before the index; 2 the index checked against that */
	if (full == 1) { lo = 0; hi = g_nslamp; goto scan; }
	for (lo = 0, hi = g_nslamp; lo < hi; ) {	/* the first lamp at or past the patch's west edge */
		int mid = (lo + hi) / 2;
		if (g_lamp_x0[mid] < w[0] - r) lo = mid + 1; else hi = mid;
	}
	hi = -1;
	if (full == 2) {	/* research (lamps_fullscan=2): every lamp the full scan would take is in the index's range */
		static unsigned checked, missed; static DWORD told;
		int a, b = lo;
		while (b < g_nslamp && g_lamp_x0[b] <= w[0] + r) b++;
		for (a = 0; a < g_nslamp; a++) {
			int pos;
			const struct r11_lamp *q = &g_slamp[g_lamp_byx[a]];
			if (q->hy || fabsf(q->x - w[0]) > r || fabsf(q->z - w[2]) > r) continue;
			pos = a;
			checked++;
			if (pos < lo || pos >= b) missed++;
		}
		if (GetTickCount() - told > 10000) { told = GetTickCount(); say("d3d11: street lamps: index check: %u lamps a full scan takes, %u outside the index's range", checked, missed); }
	}
scan:
	for (jj = lo; jj < g_nslamp && (hi >= 0 || g_lamp_x0[jj] <= w[0] + r); jj++) {
		struct r11_lamp *q = &g_slamp[j = g_lamp_byx[jj]];
		const float *pv; const BYTE *ix; int nv, ni;
		if (q->hy || fabsf(q->x - w[0]) > r || fabsf(q->z - w[2]) > r) continue;
		if ((q->x - c[3]) * (q->x - c[3]) + (q->z - c[11]) * (q->z - c[11]) > near2) continue;
		for (k = 0; k < np && !q->hy; k++) {
			if (!mlr_readable(prims[k], 4) || *(const DWORD *)prims[k] != MLR_TERRAIN2_VT || !mlr_prim(prims[k], &pv, &nv, &ix, &ni)) continue;
			for (t = 0; t + 2 < ni && !q->hy; t += 3) {
				float P[3][3], d, l1, l2, l3;
				int e;
				for (e = 0; e < 3; e++) {
					const float *v = pv + (ix[t + e] < nv ? ix[t + e] : 0) * 3;
					P[e][0] = M[0] * v[0] + M[1] * v[1] + M[2] * v[2] + M[3];
					P[e][1] = M[4] * v[0] + M[5] * v[1] + M[6] * v[2] + M[7];
					P[e][2] = M[8] * v[0] + M[9] * v[1] + M[10] * v[2] + M[11];
				}
				d = (P[1][2] - P[2][2]) * (P[0][0] - P[2][0]) + (P[2][0] - P[1][0]) * (P[0][2] - P[2][2]);
				if (fabsf(d) < 1e-6f) continue;
				l1 = ((P[1][2] - P[2][2]) * (q->x - P[2][0]) + (P[2][0] - P[1][0]) * (q->z - P[2][2])) / d;
				l2 = ((P[2][2] - P[0][2]) * (q->x - P[2][0]) + (P[0][0] - P[2][0]) * (q->z - P[2][2])) / d;
				l3 = 1 - l1 - l2;
				if (l1 < -1e-4f || l2 < -1e-4f || l3 < -1e-4f) continue;
				q->y = l1 * P[0][1] + l2 * P[1][1] + l3 * P[2][1];
				q->hy = 1;
			}
		}
		if (q->hy) {			/* its matrix: the pole on the ground, the arm turned towards its partner (else as built) */
			float ca = 1, sa = 0, ax = g_lamp_arm[0], az = g_lamp_arm[2], al = sqrtf(ax * ax + az * az);
			float wx = -q->du / R.lk_c[2], wz = -q->dv / R.lk_c[3], wl = sqrtf(wx * wx + wz * wz);	/* (uv -> world: the axes reversed) */
			if (al > 0.1f && wl > 1e-6f) {	/* the angle from the model's arm to the partner's way, about y */
				float a = atan2f(wz / wl, wx / wl) - atan2f(az / al, ax / al);
				ca = cosf(a); sa = -sinf(a);
			}
			q->x -= ca * ax + sa * az;	/* the pool is under the head: the pole stands an arm's length back */
			q->z -= -sa * ax + ca * az;
			memset(q->m, 0, sizeof q->m);
			q->m[0] = ca; q->m[2] = sa; q->m[3] = q->x;
			q->m[5] = 1; q->m[7] = q->y;
			q->m[8] = -sa; q->m[10] = ca; q->m[11] = q->z;
			memset(q->im, 0, sizeof q->im);	/* (its inverse: the rotation's transpose) */
			q->im[0] = ca; q->im[2] = -sa; q->im[8] = sa; q->im[10] = ca; q->im[5] = 1;
			q->im[3] = -(ca * q->x - sa * q->z); q->im[7] = -q->y; q->im[11] = -(sa * q->x + ca * q->z);
		}
	}
}

/* After each shape the game draws (mlr_DrawShape): the lamps' heights from terrain patches; once a frame, after
 * a main-view shape, the lamps near the camera drawn as the game draws a shape - with that shape's draw
 * information (its state, its lights), the lamp's matrices in place and clipping against every plane. */
static void r11_lamps_after(void *clipper, DWORD *info)
{
	const float *c;
	void **prims;
	int k, j, n = 0, np;
	if (g_lamps_inside || !g_lamps_on || !info || !info[0] || !info[8] || !R.lk_ok || !R.lk_obj) return;
	if (R.lk_obj != g_lamps_for) r11_lamps_load((const BYTE *)R.lk_obj);
	if (!g_nslamp || !g_lamp_shape) return;
	np = mlr_shape_prims((void *)info[0], &prims);
	for (k = 0; k < np && !(mlr_readable(prims[k], 4) && *(const DWORD *)prims[k] == MLR_TERRAIN2_VT); k++) ;
	if (k < np) { r11_lamps_ground((void *)info[0], (const float *)info[8]); return; }
	if (!(c = r11_view()) || !r11_main_view_shape((const float *)info[8], clipper, c)) return;
	if (!g_lamps_inject || g_lamps_frame == R.frame) return;
	g_lamps_frame = R.frame;
	{
		DWORD ci[13];
		memcpy(ci, info, sizeof ci);
		ci[0] = (DWORD)g_lamp_shape;
		ci[7] |= 0x3F;					/* every plane (MLRClippingState: top, bottom, left, right, near, far) */
		static double us; static int frames, drawn;
		uint32_t t0 = qpc_us();
		g_lamps_inside = 1;
		for (j = 0; j < g_nslamp && n < LAMPS_MAX_DRAWN; j++) {
			struct r11_lamp *q = &g_slamp[j];
			float dx = q->x - c[3], dy = q->y + 3 - c[7], dz = q->z - c[11], vx, vz;
			if (!q->hy || dx * dx + dz * dz > LAMPS_NEAR * LAMPS_NEAR) continue;
			vz = dx * c[2] + dy * c[6] + dz * c[10];	/* in view: behind, or well off to a side, left out (the game culls the rest) */
			vx = dx * c[0] + dy * c[4] + dz * c[8];
			if (vz < -8 || fabsf(vx) > vz * 1.4f + 8) continue;
			ci[8] = (DWORD)q->m; ci[9] = (DWORD)q->im;
			mlr_DrawShape(clipper, NULL, ci);
			n++;
		}
		g_lamps_inside = 0;
		us += qpc_us() - t0; frames++; drawn += n;
		if (frames >= 600) {
			say("d3d11: street lamps: %.1f a frame drawn, %.2f ms of CPU (%d of %d placed on the ground)", (double)drawn / frames, us / frames / 1000, r11_lamps_placed(), g_nslamp);
			us = 0; frames = drawn = 0;
		}
	}
}

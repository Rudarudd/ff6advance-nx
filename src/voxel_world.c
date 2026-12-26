/* Final Fantasy VI — the overworld as voxels: the model. See voxel_world.h. */
#include "voxel_world.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { N = VOX_N, M = VOX_N - 1 };
#define AT(a, x, z) ((a)[((size_t)((z) & M) << 12) | ((x) & M)])

/* ── block classes: the same block numbers mean the same thing in both worlds
 * except where noted ─────────────────────────────────────────────────────── */
enum { C_TREE = 1, C_BUILD = 2, C_FULL = 4, C_TOWN = 8, C_FOREST = 16, C_SEA = 32 };

static void Classes(int world, uint8_t cls[256])
{
  static const uint8_t trees[] = {0x34,0x36,0x39,0x3a,0x3b,0x3c,0x46,0x49,0x4a,0x4b,0x4c,0x5b,0x5c};
  static const uint8_t forest[] = {0x3d,0x3e,0x3f,0x4d,0x4e,0x4f,0x5d,0x5e,0x5f};
  static const uint8_t ruin[] = {0x37,0x38,0x47,0x48,0x45,0x52,0x62,0x65,0x75,0x85};
  static const uint8_t balance[] = {0x45,0x52,0x53,0x62,0x63,0x97,0x98,0xa7,0xa8};
  static const uint8_t water[] = {0x06,0x69};
  memset(cls, 0, 256);
  for (unsigned i = 0; i < sizeof trees; i++) cls[trees[i]] |= C_TREE;
  for (unsigned i = 0; i < sizeof forest; i++) cls[forest[i]] |= C_FOREST;
  cls[0x34] |= C_BUILD | C_TOWN; cls[0x35] |= C_BUILD | C_TOWN; cls[0x36] |= C_BUILD | C_TOWN;
  cls[0x46] |= C_BUILD;
  if (world) for (unsigned i = 0; i < sizeof ruin; i++) cls[ruin[i]] |= C_BUILD | C_FULL;
  else       for (unsigned i = 0; i < sizeof balance; i++) cls[balance[i]] |= C_BUILD | C_FULL;
  for (unsigned i = 0; i < sizeof water; i++) if (!world || !i) cls[water[i]] |= C_SEA;
}

/* ── small image operations; the map wraps on both axes ─────────────────── */
/* out = in grown by one pixel in 4 directions (value 1), or shrunk (value 0) */
static void Grow(uint8_t *out, const uint8_t *in, int value)
{
  for (int z = 0; z < N; z++) {
    const uint8_t *r = in + (size_t)z * N, *u = in + (size_t)((z - 1) & M) * N, *d = in + (size_t)((z + 1) & M) * N;
    uint8_t *o = out + (size_t)z * N;
    if (value) {
      for (int x = 1; x < N - 1; x++) o[x] = r[x] | r[x - 1] | r[x + 1] | u[x] | d[x];
      o[0] = r[0] | r[M] | r[1] | u[0] | d[0];
      o[M] = r[M] | r[M - 1] | r[0] | u[M] | d[M];
    } else {
      for (int x = 1; x < N - 1; x++) o[x] = r[x] & r[x - 1] & r[x + 1] & u[x] & d[x];
      o[0] = r[0] & r[M] & r[1] & u[0] & d[0];
      o[M] = r[M] & r[M - 1] & r[0] & u[M] & d[M];
    }
  }
}
/* close by `c` pixels, then open by one */
static void Clean(uint8_t *a, uint8_t *t, int c)
{
  if (c == 2) { Grow(t, a, 1); Grow(a, t, 1); Grow(t, a, 0); Grow(a, t, 0); }
  else        { Grow(t, a, 1); Grow(a, t, 0); }
  Grow(t, a, 0); Grow(a, t, 1);
}
/* Squared distance from each pixel where mask == inside to the nearest one
 * where it is not, up to cap; 0 elsewhere. `g` is scratch. */
static void Distance(uint16_t *out, const uint8_t *mask, int inside, int cap, uint8_t *g)
{
  for (int z = 0; z < N; z++)
    for (int x = 0; x < N; x++) g[(size_t)z * N + x] = mask[(size_t)z * N + x] == inside ? (uint8_t)cap : 0;
  for (int pass = 0; pass < 2; pass++) {                  /* twice: it wraps */
    for (int z = 0; z < N; z++) {
      uint8_t *a = g + (size_t)z * N; const uint8_t *b = g + (size_t)((z - 1) & M) * N;
      for (int x = 0; x < N; x++) if (b[x] < a[x]) a[x] = (uint8_t)(b[x] + 1);
    }
    for (int z = N - 1; z >= 0; z--) {
      uint8_t *a = g + (size_t)z * N; const uint8_t *b = g + (size_t)((z + 1) & M) * N;
      for (int x = 0; x < N; x++) if (b[x] < a[x]) a[x] = (uint8_t)(b[x] + 1);
    }
  }
  for (int z = 0; z < N; z++) {
    const uint8_t *r = g + (size_t)z * N;
    for (int x = 0; x < N; x++) {
      int best = r[x] * r[x];
      for (int k = 1; k * k < best; k++) {
        const int a = r[(x - k) & M], b = r[(x + k) & M], m = a < b ? a : b;
        if (m * m + k * k < best) best = m * m + k * k;
      }
      out[(size_t)z * N + x] = (uint16_t)best;
    }
  }
}
static uint32_t Hash(uint32_t x, uint32_t y, uint32_t s)
{
  uint32_t h = x * 0x9E3779B1u ^ y * 0x85EBCA77u ^ s * 0xC2B2AE3Du;
  h = (h ^ h >> 15) * 0x2C1B3C6Du; h = (h ^ h >> 12) * 0x297A2D39u;
  return h ^ h >> 15;
}
static float Noise(int x, int z, int c, uint32_t s)
{
  const int n = N / c, i = x / c, j = z / c;
  float a = (float)(x % c) / c, b = (float)(z % c) / c;
  a = a * a * (3 - 2 * a); b = b * b * (3 - 2 * b);
#define V(p, q) ((Hash((uint32_t)((p) % n), (uint32_t)((q) % n), s) & 0xFFFF) / 65535.0f)
  return (V(i, j) * (1 - a) + V(i + 1, j) * a) * (1 - b) + (V(i, j + 1) * (1 - a) + V(i + 1, j + 1) * a) * b;
#undef V
}
/* How much brighter a pixel's surroundings are than the wider area: rock detail */
static float Detail(const uint8_t *color, const uint8_t *lum, int x, int z)
{
  int s = 0, b = 0;
  for (int j = -5; j <= 5; j++)
    for (int i = -5; i <= 5; i++) {
      const int l = lum[AT(color, x + i, z + j)];
      b += l;
      if (i >= -1 && i <= 1 && j >= -1 && j <= 1) s += l;
    }
  const float d = (s / 9.0f - b / 121.0f) / 16.0f;
  return d < -1 ? -1 : d > 1.2f ? 1.2f : d;
}

/* ── models ─────────────────────────────────────────────────────────────── */
/* vox: w*h*d colours, 0 empty; the model's origin is at (ox, 0, oz) */
static int AddModel(VoxWorld *W, const uint8_t *vox, int w, int h, int d, int ox, int oz)
{
#define V(x, y, z) ((x) >= 0 && (x) < w && (y) >= 0 && (y) < h && (z) >= 0 && (z) < d ? vox[((y) * d + (z)) * w + (x)] : 0)
  static const int8_t dir[5][3] = {{0,1,0},{1,0,0},{-1,0,0},{0,0,1},{0,0,-1}};
  VoxModel m = {NULL, 0, h};
  for (int pass = 0; pass < 2; pass++) {
    int n = 0;
    for (int y = 0; y < h; y++) for (int z = 0; z < d; z++) for (int x = 0; x < w; x++) {
      const int c = V(x, y, z);
      if (!c) continue;
      for (int k = 0; k < 5; k++) {
        if (V(x + dir[k][0], y + dir[k][1], z + dir[k][2])) continue;
        if (pass) m.f[n] = (VoxFace){(int16_t)(x - ox), (int16_t)y, (int16_t)(z - oz), (uint8_t)k, (uint8_t)c};
        n++;
      }
    }
    if (!pass && !(m.f = malloc((size_t)(n + 1) * sizeof *m.f))) return -1;
    m.count = n;
  }
#undef V
  if (W->model_count == W->model_cap) {
    const int cap = W->model_cap ? W->model_cap * 2 : 64;
    VoxModel *p = realloc(W->models, (size_t)cap * sizeof *p);
    if (!p) { free(m.f); return -1; }
    W->models = p; W->model_cap = cap;
  }
  W->models[W->model_count] = m;
  return W->model_count++;
}
static void AddPlace(VoxWorld *W, int model, int x, int z, int y, int size)
{
  if (model < 0) return;
  if (W->place_count == W->place_cap) {
    const int cap = W->place_cap ? W->place_cap * 2 : 4096;
    VoxPlace *p = realloc(W->places, (size_t)cap * sizeof *p);
    if (!p) return;
    W->places = p; W->place_cap = cap;
  }
  x &= M; z &= M;
  const int c = z / VOX_CHUNK * VOX_NC + x / VOX_CHUNK;
  W->places[W->place_count] = (VoxPlace){(int16_t)model, (int16_t)x, (int16_t)z, (int16_t)y, (int16_t)size, W->first[c]};
  W->first[c] = W->place_count++;
}
static void AddTrees(VoxWorld *W, int id[6])
{
  static const int8_t size[6][2] = {{5,9},{6,11},{5,12},{7,12},{4,8},{6,9}};
  static const uint8_t green[2][5] = {{66,67,68,69,70},{66,67,76,68,77}};
  for (int s = 0; s < 6; s++) {
    uint8_t v[15 * 11 * 11] = {0};
    const int h = size[s][1];
    for (int y = 0; y < h + 2; y++) {
      const int k = y - 2;
      int w = 1;
      if (k >= 0) { w = (int)lrintf(size[s][0] * (1 - (float)k / h) * (k % 3 ? 1 : .75f)); if (w < 1) w = 1; }
      const float r = w / 2.0f;
      for (int z = -5; z <= 5; z++) for (int x = -5; x <= 5; x++) {
        if (x * x + z * z > r * r + .3f) continue;
        const int q = k * 3 / h + (int)(Hash((uint32_t)(x + 9), (uint32_t)(z + 9), (uint32_t)(y * 7 + s)) % 3);
        v[(y * 11 + z + 5) * 11 + x + 5] = k < 0 ? 72 : green[s & 1][q > 4 ? 4 : q];
      }
    }
    id[s] = AddModel(W, v, 11, h + 2, 11, 5, 5);
  }
}

/* ── standing objects: connected drawings are stood upright ─────────────── */
typedef struct { int32_t *stack; int cap; } Fill;
typedef struct { int x0, z0, x1, z1, n; } Box;
/* A town or castle grows as one, away from the middle of its front edge, so its
 * houses keep their places among each other. */
typedef struct { int x, z, size; } Site;
static void FindSites(Site *site, int16_t *at, const uint8_t *map, const uint8_t cls[256], int world, int32_t *stack)
{
  int n = 0;
  memset(at, 0xFF, 65536 * sizeof *at);
  for (int i = 0; i < 65536; i++) {
    if (!(cls[map[i]] & C_BUILD) || at[i] >= 0 || n == 1024) continue;
    int top = 0, x0 = 255, x1 = 0, z1 = 0, size = 3;
    stack[top++] = i; at[i] = (int16_t)n;
    while (top) {
      const int p = stack[--top], x = p & 255, z = p >> 8, b = map[p];
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (z > z1) z1 = z;
      if (world && (b == 0x52 || b == 0x65)) size = 4;    /* the two towers of Ruin */
      for (int v = z - 1; v <= z + 1; v++) for (int u = x - 1; u <= x + 1; u++) {
        const int q = v * 256 + u;
        if (u < 0 || v < 0 || u > 255 || v > 255 || at[q] >= 0 || !(cls[map[q]] & C_BUILD)) continue;
        at[q] = (int16_t)n; stack[top++] = q;
      }
    }
    site[n++] = (Site){(x0 + x1 + 1) * 8, z1 * 16 + 15, size};
  }
}
/* Where something at (x,z) of a site goes; it stays put if that is no level ground. */
static void Move(const VoxWorld *W, const Site *s, int *x, int *z)
{
  if (!s) return;
  const int nx = s->x + (*x - s->x) * s->size / 2, nz = s->z + (*z - s->z) * s->size / 2, h = AT(W->height, nx, nz);
  if (h >= 4 && h <= 8) { *x = nx; *z = nz; }
}
/* Flood fill (8 directions) of `bit` in a from (x,z), moving it to `mark`. */
static Box Flood(uint8_t *a, int x, int z, uint8_t bit, uint8_t mark, Fill *f)
{
  Box b = {x, z, x, z, 0};
  int top = 0;
  f->stack[top++] = z * N + x;
  AT(a, x, z) = (uint8_t)((AT(a, x, z) & ~bit) | mark);
  while (top) {
    const int p = f->stack[--top], px = p & M, pz = p >> 12;
    b.n++;
    if (px < b.x0) b.x0 = px;
    if (px > b.x1) b.x1 = px;
    if (pz < b.z0) b.z0 = pz;
    if (pz > b.z1) b.z1 = pz;
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
      const int qx = px + i, qz = pz + j;
      if (qx < 0 || qz < 0 || qx >= N || qz >= N || !(AT(a, qx, qz) & bit) || top >= f->cap) continue;
      AT(a, qx, qz) = (uint8_t)((AT(a, qx, qz) & ~bit) | mark);
      f->stack[top++] = qz * N + qx;
    }
  }
  return b;
}
static void AddBuilding(VoxWorld *W, const uint8_t *src, const uint8_t *a, Box b, uint8_t mark, const Site *s)
{
  const int w = b.x1 - b.x0 + 1, h = b.z1 - b.z0 + 1;
  if (b.n < 14 || w > 64 || h > 120) return;
  int depth = w <= 12 ? 6 : h > w * 3 / 2 ? w : w / 2;    /* towers are square */
  uint8_t *v = calloc((size_t)w * h * depth, 1);
  if (!v) return;
#define S(x, z) ((x) >= 0 && (z) >= 0 && (x) < w && (z) < h && (AT(a, b.x0 + (x), b.z0 + (z)) & mark))
  for (int r = 0; r < h; r++) {
    const int y = h - 1 - r;
    int d = depth, count[256] = {0}, mid = 0;
    if (y >= h * .55f) { d = (int)lrintf(depth * (1 - ((float)y / h - .55f) / .6f)); if (d < 1) d = 1; }
    for (int x = 0; x < w; x++) {
      const int c = AT(src, b.x0 + x, b.z0 + r);
      if (S(x, r) && ++count[c] > count[mid]) mid = c;
    }
    for (int x = 0; x < w; x++) {
      if (!S(x, r) && !(S(x - 1, r) && S(x + 1, r)) && !(S(x, r - 1) && S(x, r + 1))) continue;
      const int off = (depth - d) / 2;
      /* The drawing is the front and, mirrored, the back; on the sides it goes on
       * round the corner, reversed again from the middle. */
      const int in = !S(x - 1, r) ? 1 : !S(x + 1, r) ? -1 : 0;
      for (int z = 0; z < d; z++) {
        const int deep = z < d - 1 - z ? z : d - 1 - z;
        int c = mid;
        if (!deep) c = AT(src, b.x0 + x, b.z0 + r);
        else if (in && S(x + in * deep, r)) c = AT(src, b.x0 + x + in * deep, b.z0 + r);
        v[(y * depth + off + z) * w + x] = (uint8_t)c;
      }
    }
  }
#undef S
  int x = b.x0 + w / 2, z = b.z1;
  Move(W, s, &x, &z);
  AddPlace(W, AddModel(W, v, w, h, depth, w / 2, depth - 1), x, z, AT(W->height, x, z), s ? s->size : 2);
  free(v);
}

/* ── ways into the mountains: the game draws a cave's mouth (block 0x41) or a
 * bright gap (0x43) flat on the slope; here they are openings one can see ── */
static void Stones(const uint8_t *src, const uint8_t *mont, const uint8_t *lum, int rock[3])
{
  int count[256] = {0}, all = 0, sum = 0, k = 0;
  for (size_t p = 0; p < (size_t)N * N; p += 7) if (mont[p] && src[p] > 56 && src[p] < 64) { count[src[p]]++; all++; }
  rock[0] = rock[1] = rock[2] = 49;
  uint8_t by[128];
  for (int i = 0; i < 128; i++) by[i] = (uint8_t)i;
  for (int i = 1; i < 128; i++) for (int j = i; j && lum[by[j]] < lum[by[j - 1]]; j--) { const uint8_t x = by[j]; by[j] = by[j - 1]; by[j - 1] = x; }
  for (int i = 0; i < 128 && all; i++) {
    sum += count[by[i]];
    for (; k < 3 && sum * 100 >= all * (k == 0 ? 2 : k == 1 ? 55 : 90) && count[by[i]]; k++) rock[k] = by[i];
  }
}
static void Entrance(VoxWorld *W, const uint8_t *src, int cave, int cx, int z1, const int rock[3])
{
  for (int k = -1; k < 34; k++) for (int i = -18; i <= 18; i++) {
    const int x = cx + i, z = z1 - k, far = abs(i);
    uint8_t *h = &AT(W->height, x, z);
    if (!*h || (cave && k < 0)) continue;
    if (cave) {                                            /* a shoulder of rock behind the arch */
      const float y = 27 - i * i * .055f - (k > 14 ? (k - 14) * 1.4f : 0);
      if (k > 26 || far > 14) continue;
      if (k < 7 && far < 9) { *h = VOX_GROUND; AT(W->color, x, z) = 63; continue; }      /* the mouth */
      if (*h < y) *h = (uint8_t)y;
      AT(W->color, x, z) = AT(src, x, z - 16 - (k < 8 ? 8 : 0));
      if (AT(W->color, x, z) < 57 || AT(W->color, x, z) > 63) AT(W->color, x, z) = (uint8_t)rock[1];
      continue;
    }
    const float half = k < 10 ? 9.5f : 9.5f - (k - 10) * .2f, over = far - half;
    if (over <= 0) {                                       /* the floor climbs into the dark */
      const int y = VOX_GROUND + (k > 14 ? (k - 14) * 2 / 3 : 0);
      if (*h > y) *h = (uint8_t)y;
      AT(W->color, x, z) = (uint8_t)(k > 24 ? rock[0] : k > 1 || far < 5 ? rock[2] : AT(W->color, x, z));
    } else if (over <= 6 && k >= 2) {                      /* between two walls */
      const int y = (int)(20 - over * 1.2f + (float)(Hash((uint32_t)x, (uint32_t)z / 3, 5) % 3));
      if (*h < y) *h = (uint8_t)y;
      if (AT(W->color, x, z) < 57 || AT(W->color, x, z) > 63) AT(W->color, x, z) = (uint8_t)rock[1];
    }
  }
}
/* A mouth of dressed stone, its inside black. */
static int AddArch(VoxWorld *W, const int rock[3])
{
  enum { w = 19, h = 15, d = 6 };
  uint8_t v[w * h * d] = {0};
  for (int y = 0; y < h; y++) for (int z = 0; z < d; z++) for (int x = 0; x < w; x++) {
    const float a = fabsf(x - 9.0f), up = y > 5 ? y - 5.0f : 0, r = sqrtf(a * a + up * up);
    if (r > 9.3f) continue;
    const int hole = r < 5.6f, joint = y > 5 ? ((int)(atan2f(up, x - 9.0f) * 5)) & 1 : (y / 3) & 1;
    if (hole && z > d - 3) continue;
    v[(y * d + z) * w + x] = (uint8_t)(hole ? 16 : r < 8.0f && z == d - 1 ? (joint ? 50 : rock[2]) : rock[1]);      /* 50: pale stone */
  }
  return AddModel(W, v, w, h, d, 9, d - 1);
}
/* A burning torch: one on each side says "way in" from afar. */
static int AddTorch(VoxWorld *W, const int rock[3])
{
  enum { w = 3, h = 10, d = 3 };
  uint8_t v[w * h * d] = {0};
  for (int y = 0; y < h; y++) for (int z = 0; z < d; z++) for (int x = 0; x < w; x++) {
    const int mid = x == 1 && z == 1, on = y < 6 ? mid : y < 9 ? 1 : mid;
    if (on) v[(y * d + z) * w + x] = (uint8_t)(y < 6 ? rock[0] : VOX_FIRE);
  }
  return AddModel(W, v, w, h, d, 1, 1);
}

/* ── the build ──────────────────────────────────────────────────────────── */
VoxWorld *VoxWorldBuild(int world, const uint8_t *map, const uint8_t *px, const uint8_t *pal)
{
  const size_t A = (size_t)N * N;
  VoxWorld *W = calloc(1, sizeof *W);
  uint8_t *src = malloc(A), *sea = malloc(A), *mont = malloc(A), *forest = malloc(A), *obj = malloc(A), *t = malloc(A);
  uint16_t *ds = malloc(A * 2), *dm = malloc(A * 2);
  Site *site = malloc(1024 * sizeof *site);
  int16_t *at = malloc(65536 * sizeof *at);
  Fill fill = {malloc(65536 * sizeof(int32_t)), 65536};
  if (W) { W->color = malloc(A); W->height = malloc(A); W->shade = malloc(A); }
  if (!W || !W->color || !W->height || !W->shade || !src || !sea || !mont || !forest || !obj || !t || !ds || !dm || !fill.stack || !site || !at) {
    VoxWorldFree(W); W = NULL;
    goto done;
  }
  W->world = world;
  memset(W->first, 0xFF, sizeof W->first);
  uint8_t cls[256], lum[256] = {0};
  Classes(world, cls);
  FindSites(site, at, map, cls, world, fill.stack);
  for (int i = 0; i < 128; i++) lum[i] = (uint8_t)((pal[i * 3] * 30 + pal[i * 3 + 1] * 59 + pal[i * 3 + 2] * 11) / 100);
  const uint8_t *plain = px + (world ? 0x18 : 0xAF) * 256; /* what an object stands on */

  /* bits of obj: 1 tree, 2 building, 4 and 8 houses in alternate 8-row bands, 16 done */
  for (int z = 0; z < N; z++) for (int x = 0; x < N; x++) {
    const size_t p = (size_t)z * N + x;
    const int b = map[(z >> 4) * 256 + (x >> 4)], in = (z & 15) * 16 + (x & 15), c = px[b * 256 + in], k = cls[b];
    const int isobj = k & (C_TREE | C_BUILD), low = world ? c >= 18 && c <= 24 : c >= 19 && c <= 21;
    const int tree = (k & C_TREE) && c >= 65 && c <= 74;
    /* the ground drawn inside building blocks, in the buildings' own palettes */
    const int soil = c == 94 || c == 95 || (world ? c == 93 || c == 122 : c >= 97 && c <= 99);
    const int build = (k & C_BUILD) && !tree && !soil && ((c >= 65 && c <= 95) || ((k & C_FULL) && !low));
    src[p] = (uint8_t)c;
    W->color[p] = isobj ? plain[in] : (uint8_t)c;
    sea[p] = (k & C_SEA) || (!isobj && c >= 26 && c <= 31) || (!world && !isobj && c >= 109 && c <= 111);
    mont[p] = !isobj && c >= 49 && c <= 63 && !(world && c >= 53 && c <= 55);
    forest[p] = (k & C_FOREST) && c >= 65;
    obj[p] = tree ? 1 : !build ? 0 : !(k & C_TOWN) ? 2 : (z / 8) & 1 ? 4 : 8;
  }
  Clean(sea, t, 1);
  for (int z = 0; z < N; z++) for (int x = 0; x < N; x++)
    if (cls[map[(z >> 4) * 256 + (x >> 4)]] & C_SEA) sea[(size_t)z * N + x] = 1;
  Clean(mont, t, 2);
  Clean(forest, t, 2);
  Distance(ds, sea, 0, 9, t);
  Distance(dm, mont, 1, 60, t);

  for (int z = 0; z < N; z++) for (int x = 0; x < N; x++) {
    const size_t p = (size_t)z * N + x;
    if (sea[p]) { W->height[p] = 0; continue; }
    float h = VOX_GROUND;
    const float d = sqrtf(ds[p]);
    if (d < 7 || mont[p]) {
      const float det = Detail(W->color, lum, x, z);
      const float s = 1 + d * .9f + (d < 5 ? det : 0);    /* only the coast steps down */
      if (s < h) h = s;
      if (mont[p]) {
        const float m = sqrtf(dm[p]), ridge = 1 - fabsf(Noise(x, z, 32, 4) * 2 - 1);
        const float peak = .35f + .65f * ridge * (.5f + .5f * Noise(x, z, 64, 5)) + .18f * Noise(x, z, 16, 6);
        h += 44 * (1 - expf(-m / 15)) * peak + (m < 4 ? m : 4) * .7f + det * 1.5f;
      }
    }
    const int v = (int)lrintf(h);
    W->height[p] = (uint8_t)(v < 1 ? 1 : v);
    if (forest[p]) W->color[p] = (x + z) % 3 ? (world ? 54 : 20) : 66;
  }

  int rock[3];                                             /* dark, middle and light stone */
  Stones(src, mont, lum, rock);
  for (int b = 0; b < 65536; b++)
    if (map[b] == 0x41 || map[b] == 0x43) Entrance(W, src, map[b] == 0x41, (b & 255) * 16 + 8, (b >> 8) * 16 + 15, rock);
  Distance(ds, sea, 1, 10, t);
  for (int z = 0; z < N; z++) for (int x = 0; x < N; x++) {
    const size_t p = (size_t)z * N + x;
    const int h = W->height[p];
    if (!h) { W->shade[p] = (uint8_t)(255 * (1 - sqrtf(ds[p]) / 10)); continue; }
    float a = 0;
    for (int j = -3; j <= 3; j++) for (int i = -3; i <= 3; i++) {
      const int q = AT(W->height, x + i, z + j) - h;
      if (q > 0) a += (q > 7 ? 7 : q - .5f) / (1 + i * i + j * j);
    }
    a *= .034f;
    W->shade[p] = (uint8_t)(255 * (1 - (a > .6f ? .6f : a)));
  }

  int tree[6];
  AddTrees(W, tree);
  const int arch = AddArch(W, rock), torch = AddTorch(W, rock);
  for (int b = 0; b < 65536; b++)
    if (map[b] == 0x41 || map[b] == 0x43) {
      const int x = (b & 255) * 16 + 8, z = (b >> 8) * 16 + 15;
      if (map[b] == 0x41) AddPlace(W, arch, x, z, VOX_GROUND, 3);
      for (int i = -1; i < 2; i += 2) AddPlace(W, torch, x + i * 15, z + 3, AT(W->height, x + i * 15, z + 3), 3);
    }
  for (int z = 0; z < N; z += 5) for (int x = 0; x < N; x += 5) {
    const uint32_t r = Hash((uint32_t)x, (uint32_t)z, 11);
    const int tx = x + (int)(r & 3), tz = z + (int)(r >> 2 & 3);
    if (tx < N && tz < N && AT(forest, tx, tz)) AddPlace(W, tree[(r >> 8) % 6], tx, tz, AT(W->height, tx, tz), 2);
  }
  for (int z = 0; z < N; z++) for (int x = 0; x < N; x++) {
    const uint8_t o = AT(obj, x, z) & 15;
    if (!o) continue;
    Box b = Flood(obj, x, z, o, 16, &fill);
    const int g = at[(z >> 4) * 256 + (x >> 4)];
    if (o == 1) {
      int cx = (b.x0 + b.x1 + 1) / 2, cz = b.z1 - 1;
      const int kind = (cx * 7 + b.z1) % 6;
      Move(W, g < 0 ? NULL : &site[g], &cx, &cz);
      if (b.z1 - b.z0 >= 3) AddPlace(W, tree[kind], cx, cz, AT(W->height, cx, cz), 2);
    } else {
      AddBuilding(W, src, obj, b, 16, g < 0 ? NULL : &site[g]);
    }
    for (int j = b.z0; j <= b.z1; j++) for (int i = b.x0; i <= b.x1; i++) AT(obj, i, j) &= 15;
  }
done:
  free(site); free(at); free(src); free(sea); free(mont); free(forest); free(obj); free(t); free(ds); free(dm); free(fill.stack);
  return W;
}

void VoxWorldFree(VoxWorld *w)
{
  if (!w) return;
  for (int i = 0; i < w->model_count; i++) free(w->models[i].f);
  free(w->models); free(w->places); free(w->color); free(w->height); free(w->shade); free(w->dark); free(w->mesh); free(w);
}

/* ── meshing ────────────────────────────────────────────────────────────── */
/* a: extent along the face; b: its height, or its depth for a top */
static void Quad(VoxVertex *v, int n, int c, int x, int y, int z, int a, int b)
{
  const int16_t w = (int16_t)(n | c << 3);
#define P(i, X, Y, Z) v[i] = (VoxVertex){(int16_t)(X), (int16_t)(Y), (int16_t)(Z), w}
  switch (n) {
    case 0: P(0, x, y, z); P(1, x, y, z + b); P(2, x + a, y, z); P(3, x + a, y, z + b); break;
    case 1: P(0, x, y + b, z); P(1, x, y + b, z + a); P(2, x, y, z); P(3, x, y, z + a); break;
    case 2: P(0, x, y + b, z); P(1, x, y, z); P(2, x, y + b, z + a); P(3, x, y, z + a); break;
    case 3: P(0, x, y + b, z); P(1, x, y, z); P(2, x + a, y + b, z); P(3, x + a, y, z); break;
    default: P(0, x, y + b, z); P(1, x + a, y + b, z); P(2, x, y, z); P(3, x + a, y, z);
  }
#undef P
}
/* Adds the quads of one chunk from quad n on; returns the new count. *buf grows. */
static int Chunk(const VoxWorld *W, int cx, int cz, VoxVertex **buf, int *cap, int n)
{
  enum { C = VOX_CHUNK };
  static const int8_t dir[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
  const int X = cx * C, Z = cz * C;
  const uint8_t *H = W->height;
  int need = n + C * C * 5;
  for (int i = W->first[cz * VOX_NC + cx]; i >= 0; i = W->places[i].next) need += W->models[W->places[i].model].count;
  if (need * 4 > *cap) {
    const int room = need * 4 + *cap / 2;
    VoxVertex *p = realloc(*buf, (size_t)room * sizeof *p);
    if (!p) return -1;
    *buf = p; *cap = room;
  }
#define ADD(k, c, x, y, z, a, b) Quad(*buf + 4 * n++, k, c, 2 * (X + (x)), 2 * (y), 2 * (Z + (z)), 2 * (a), 2 * (b))
  uint8_t done[C * C] = {0};
  for (int z = 0; z < C; z++) for (int x = 0; x < C; x++) {
    if (done[z * C + x]) continue;
    const int h = AT(H, X + x, Z + z);
    int w = 1, d = 1;
    while (x + w < C && !done[z * C + x + w] && AT(H, X + x + w, Z + z) == h) w++;
    for (; z + d < C; d++) {
      int i = 0;
      while (i < w && !done[(z + d) * C + x + i] && AT(H, X + x + i, Z + z + d) == h) i++;
      if (i < w) break;
    }
    for (int j = 0; j < d; j++) memset(done + (z + j) * C + x, 1, (size_t)w);
    ADD(0, 0, x, h, z, w, d);
  }
  for (int k = 0; k < 4; k++) {
    const int dx = dir[k][0], dz = dir[k][1];
    for (int u = 0; u < C; u++) for (int v = 0; v < C;) {
      const int x = k < 2 ? u : v, z = k < 2 ? v : u;
      const int h = AT(H, X + x, Z + z), g = AT(H, X + x + dx, Z + z + dz);
      if (h <= g) { v++; continue; }
      int l = 1;
      for (; v + l < C; l++) {
        const int x2 = k < 2 ? u : v + l, z2 = k < 2 ? v + l : u;
        if (AT(H, X + x2, Z + z2) != h || AT(H, X + x2 + dx, Z + z2 + dz) != g) break;
      }
      ADD(k + 1, 0, x + (dx > 0), g, z + (dz > 0), l, h - g);
      v += l;
    }
  }
  for (int i = W->first[cz * VOX_NC + cx]; i >= 0; i = W->places[i].next) {
    const VoxPlace *p = &W->places[i];
    const VoxModel *m = &W->models[p->model];
    for (int j = 0; j < m->count; j++) {
      const VoxFace *f = &m->f[j];
      const int s = p->size;
      Quad(*buf + 4 * n++, f->n, f->c, 2 * p->x + s * (f->x + (f->n == 1)), 2 * p->y + s * (f->y + (f->n == 0)),
           2 * p->z + s * (f->z + (f->n == 3)), s, s);
    }
  }
#undef ADD
  return n;
}
int VoxWorldMesh(VoxWorld *W)
{
  VoxVertex *row = NULL;
  int cap = 0, room = 0, total = 0;
  for (int cz = 0; cz < VOX_NC; cz++) {
    int from[VOX_NC + 1], n = 0;
    for (int cx = 0; cx < VOX_NC; cx++) {
      from[cx] = n;
      if ((n = Chunk(W, cx, cz, &row, &cap, n)) < 0) { free(row); return 0; }
    }
    from[VOX_NC] = n;
    if (total + n > room) {
      room = total + n + room / 2;
      VoxVertex *p = realloc(W->mesh, (size_t)room * 4 * sizeof *p);
      if (!p) { free(row); return 0; }
      W->mesh = p;
    }
    for (int k = 0; k < 5; k++) for (int cx = 0; cx < VOX_NC; cx++) {
      W->start[(cz * 5 + k) * VOX_NC + cx] = total;
      for (int i = from[cx]; i < from[cx + 1]; i++)
        if ((row[i * 4].w & 7) == k) memcpy(W->mesh + (size_t)total++ * 4, row + i * 4, 4 * sizeof *row);
    }
  }
  free(row);
  W->start[VOX_NC * 5 * VOX_NC] = total;
  VoxVertex *p = realloc(W->mesh, (size_t)total * 4 * sizeof *p);
  if (p) W->mesh = p;
  return 1;
}

/* ── sunlight, once and for all: nothing in the world moves but the player ── */
int VoxWorldDark(VoxWorld *W, const float s[3])
{
  uint8_t *top = malloc((size_t)N * N);                    /* objects count as solid columns */
  float *line = malloc(2 * N * sizeof *line);
  W->dark = malloc((size_t)N * N);
  if (!top || !line || !W->dark) { free(top); free(line); free(W->dark); W->dark = NULL; return 0; }
  memcpy(top, W->height, (size_t)N * N);
  for (int i = 0; i < W->place_count; i++) {
    const VoxPlace *p = &W->places[i];
    const VoxModel *m = &W->models[p->model];
    for (int j = 0; j < m->count; j++) if (!m->f[j].n) {
      const int x0 = p->x + (p->size * m->f[j].x >> 1), z0 = p->z + (p->size * m->f[j].z >> 1), y = p->y + p->size * (m->f[j].y + 1) / 2;
      for (int z = z0; z < z0 + (p->size + 1) / 2; z++) for (int x = x0; x < x0 + (p->size + 1) / 2; x++)
        if (AT(top, x, z) < y) AT(top, x, z) = (uint8_t)(y > 255 ? 255 : y);
    }
  }
  /* Row by row away from the sun: the shadow over a point is the one over the
   * point a step nearer to it, or that point's own top, less the ray's fall. */
  const float fall = s[1] / s[2], side = s[0] / s[2];
  const int whole = (int)floorf(side);
  const float part = side - whole;
  float *was = line, *now = line + N;
  memset(was, 0, N * sizeof *was);
  for (int i = N + 255; i >= 0; i--) {                     /* past the edge first: it wraps */
    const int z = i & M;
    const uint8_t *T = top + (size_t)((z + 1) & M) * N, *H = W->height + (size_t)z * N, *O = top + (size_t)z * N;
    uint8_t *D = W->dark + (size_t)z * N;
    for (int x = 0; x < N; x++) {
      const int a = (x + whole) & M, b = (a + 1) & M;
      const float p = was[a] > T[a] ? was[a] : T[a], q = was[b] > T[b] ? was[b] : T[b];
      const float d = p + (q - p) * part - fall;
      now[x] = d > 0 ? d : 0;
      const float under = O[x] > H[x] ? O[x] : 0;          /* beneath a crown or a roof */
      D[x] = (uint8_t)(d > under ? d : under);
    }
    float *t = was; was = now; now = t;
  }
  free(top); free(line);
  return 1;
}

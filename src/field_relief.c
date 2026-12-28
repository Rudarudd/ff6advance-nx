#include "field_relief.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef PULL
#define PULL .05f                 /* how hard a cliff pulls the floors it parts */
#define STAIR .01f                /* how stiff stairs are, next to a floor */
#define HOME .004f                /* and how much every floor would rather be at zero */
#endif
/* How much each row of a thing rises, from its foot up: a front stands upright,
 * then leans back (a roof, a crown), then goes on level. */
static float Rise(int row) { return row < 2 ? 16 : row < 6 ? 10 : 0; }

static int Repeats(const Relief *r, int x, int y)
{
  const int k = r->look[y][x];
  int n = 0;
  if (x > 0) n += r->look[y][x - 1] == k; else n++;
  if (x < r->w - 1) n += r->look[y][x + 1] == k; else n++;
  if (y > 0) n += r->look[y - 1][x] == k; else n++;
  if (y < r->h - 1) n += r->look[y + 1][x] == k; else n++;
  return n >= 3;
}

static int Width(const Relief *r, int x, int y)           /* of the thing, on this row */
{
  int a = x, b = x;
  while (a > 0 && r->kind[y][a - 1] == REL_SOLID && x - a < 5) a--;
  while (b < r->w - 1 && r->kind[y][b + 1] == REL_SOLID && b - x < 5) b++;
  return b - a + 1;
}

typedef struct { int16_t x, below, above; float rise, trust; } Wall;   /* between two floors of a column */

/* Rooms: what hangs together without crossing the void. 0: void. */
static void Rooms(Relief *r)
{
  static uint16_t queue[REL_W * REL_H];
  int next = 1;
  memset(r->room, 0, sizeof r->room);
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    if (r->room[y][x] || r->kind[y][x] == REL_VOID) continue;
    int n = 0;
    queue[n++] = (uint16_t)(y * REL_W + x);
    r->room[y][x] = (uint16_t)next;
    for (int i = 0; i < n; i++) for (int k = 0; k < 9; k++) {
      const int X = queue[i] % REL_W + k % 3 - 1, Y = queue[i] / REL_W + k / 3 - 1;
      if (X < 0 || Y < 0 || X >= r->w || Y >= r->h || r->room[Y][X] || r->kind[Y][X] == REL_VOID) continue;
      r->room[Y][X] = (uint16_t)next;
      queue[n++] = (uint16_t)(Y * REL_W + X);
    }
    next++;
  }
}

/* Water and sky are level: one height for each piece, that of the floors around it. */
static void Levels(const Relief *r, float f[REL_H][REL_W])
{
  static uint8_t seen[REL_H][REL_W];
  static uint16_t queue[REL_W * REL_H];
  static int count[1024];
  memset(seen, 0, sizeof seen);
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    if (seen[y][x] || r->kind[y][x] != REL_FLAT) continue;
    int n = 0, around = 0;
    memset(count, 0, sizeof count);
    queue[n++] = (uint16_t)(y * REL_W + x);
    seen[y][x] = 1;
    for (int i = 0; i < n; i++) for (int k = 1; k < 9; k += 2) {
      const int X = queue[i] % REL_W + k % 3 - 1, Y = queue[i] / REL_W + k / 3 - 1;
      if (X < 0 || Y < 0 || X >= r->w || Y >= r->h) continue;
      if (r->kind[Y][X] == REL_FLOOR) {
        const int at = (int)floorf(f[Y][X]) + 512;
        count[at < 0 ? 0 : at > 1023 ? 1023 : at]++; around++;
      }
      if (seen[Y][X] || r->kind[Y][X] != REL_FLAT) continue;
      seen[Y][X] = 1;
      queue[n++] = (uint16_t)(Y * REL_W + X);
    }
    int at = 512;
    if (around) for (int sum = 0, i = 0; i < 1024; i++) if ((sum += count[i]) * 2 >= around) { at = i; break; }
    for (int i = 0; i < n; i++) f[queue[i] / REL_W][queue[i] % REL_W] = around ? (float)(at - 512) : 1e9f;
  }
}

static void ReliefRock(Relief *r);
void ReliefSolve(Relief *r)
{
  Rooms(r);
  if (r->rock) { ReliefRock(r); return; }
  const int W = r->w, H = r->h;
  static float f[REL_H][REL_W];
  static Wall wall[REL_W * REL_H / 2];
  int walls = 0;
  memset(f, 0, sizeof f);
  if (!r->level) for (int x = 0; x < W; x++) for (int y = H - 1; y > 0; y--) {
    if (r->kind[y][x] != REL_FLOOR || r->kind[y - 1][x] != REL_SOLID) continue;
    int t = y - 1;
    float rise = 0;
    for (; t >= 0 && r->kind[t][x] == REL_SOLID; t--) rise += Repeats(r, x, t) ? 0 : 16;
    if (t >= 0 && r->kind[t][x] == REL_FLOOR && y - t - 1 >= 2 && y - t - 1 <= 9)
      wall[walls++] = (Wall){(int16_t)x, (int16_t)y, (int16_t)t, rise, 1};
  }
  /* Floors hang together: level where they are wide, sloping where they are
   * narrow or stairs. A cliff lifts the floor above it; where the way round
   * says otherwise (a house, with the street behind it), it gives in. */
  static struct { int16_t to[6]; float c[6]; float rise[6]; int n; int wall[6]; } cell[REL_W * REL_H];
  static int16_t id[REL_H][REL_W];
  static float v[REL_W * REL_H];
  int n = 0;
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (r->kind[y][x] == REL_FLOOR) { cell[n].n = 0; v[n] = 0; id[y][x] = (int16_t)n++; }
  for (int y = 0; walls && y < H; y++) for (int x = 0; x < W; x++) for (int d = 0; d < 2; d++) {
    const int X = x + !d, Y = y + d;
    if (X >= W || Y >= H || r->kind[y][x] != REL_FLOOR || r->kind[Y][X] != REL_FLOOR) continue;
    const int a = id[y][x], b = id[Y][X];
    const float c = r->stair[y][x] || r->stair[Y][X] ? STAIR : 1;
    #define LINK(A, B, C, R, I) do { const int k = cell[A].n++; cell[A].to[k] = (int16_t)(B); cell[A].c[k] = (C); cell[A].rise[k] = (R); cell[A].wall[k] = (I); } while (0)
    LINK(a, b, c, 0, -1); LINK(b, a, c, 0, -1);
  }
  for (int i = 0; i < walls; i++) {
    const int a = id[wall[i].above][wall[i].x], b = id[wall[i].below][wall[i].x];
    LINK(a, b, PULL, wall[i].rise, i); LINK(b, a, PULL, -wall[i].rise, i);
  }
  for (int round = 0; round < 6 && walls; round++) {
    for (int step = 0; step < 90; step++) for (int k = 0; k < n; k++) {
      const int i = step & 1 ? n - 1 - k : k;
      float sum = 0, w = HOME;
      for (int j = 0; j < cell[i].n; j++) {
        const float c = cell[i].wall[j] < 0 ? cell[i].c[j] : cell[i].c[j] * wall[cell[i].wall[j]].trust;
        sum += c * (v[cell[i].to[j]] + cell[i].rise[j]); w += c;
      }
      v[i] += (sum / w - v[i]) * 1.4f;                     /* a little too far: it settles sooner */
    }
    for (int i = 0; i < walls; i++) {
      Wall *w = &wall[i];
      const float off = w->rise > 0 ? fabsf(v[id[w->above][w->x]] - v[id[w->below][w->x]] - w->rise) / w->rise : 1;
      w->trust = off < .35f ? 1 : off > .75f ? .02f : .3f;
    }
  }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (r->kind[y][x] == REL_FLOOR) f[y][x] = v[id[y][x]];
  /* ── every column, from the bottom up ──
   * What bars the way is a cliff where the floor behind it lies higher; else a
   * thing that stands on the ground, whose tiles are ground here. */
  Levels(r, f);
  enum { NONE, CLIFF, EDGE, THING };
  static uint8_t is[REL_H][REL_W];
  static float foot[REL_H][REL_W], over[REL_H][REL_W];
  static uint8_t len[REL_H][REL_W], row[REL_H][REL_W];
  memset(is, 0, sizeof is);
  memset(r->stands, 0, sizeof r->stands);
  for (int x = 0; x < W; x++) {
    float at = 0;
    int first = H - 1, on = 0;
    while (first >= 0 && r->kind[first][x] != REL_FLOOR) first--;
    if (first >= 0) at = f[first][x];
    for (int y = H - 1; y >= 0; y--) {
      const int k = r->kind[y][x];
      if (k == REL_FLOOR) { r->lo[y][x] = r->hi[y][x] = at = f[y][x]; on = 1; continue; }
      if (k == REL_FLAT && f[y][x] < 1e8f) at = f[y][x];
      if (k == REL_FLAT || k == REL_VOID) { r->lo[y][x] = r->hi[y][x] = at; on = k == REL_FLAT; continue; }
      int t = y;
      while (t >= 0 && r->kind[t][x] == REL_SOLID) t--;     /* the whole run: rows t+1 .. y */
      const int n = y - t;
      const float up = t >= 0 && r->kind[t][x] == REL_FLOOR ? f[t][x] : -1e9f;
      const int what = r->level ? THING : !on ? up > -1e8f ? EDGE : THING : up - at > (float)n * 16 * .4f ? CLIFF : THING;
      for (int i = 0; i < n; i++) { is[y - i][x] = (uint8_t)what; foot[y - i][x] = at; over[y - i][x] = up; len[y - i][x] = (uint8_t)n; row[y - i][x] = (uint8_t)i; }
      if (what == CLIFF) at = up;
      y = t + 1;
      on = 0;
    }
  }
  /* A cliff's neighbours are cliff as well, where most of what hangs together is. */
  static uint8_t seen[REL_H][REL_W];
  static uint16_t queue[REL_W * REL_H];
  memset(seen, 0, sizeof seen);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    if (seen[y][x] || (is[y][x] != CLIFF && is[y][x] != THING)) continue;
    int m = 0, cliff = 0;
    queue[m++] = (uint16_t)(y * REL_W + x);
    seen[y][x] = 1;
    for (int i = 0; i < m; i++) {
      const int qx = queue[i] % REL_W, qy = queue[i] / REL_W;
      cliff += is[qy][qx] == CLIFF;
      for (int k = 1; k < 9; k += 2) {
        const int X = qx + k % 3 - 1, Y = qy + k / 3 - 1;
        if (X < 0 || Y < 0 || X >= W || Y >= H || seen[Y][X] || (is[Y][X] != CLIFF && is[Y][X] != THING)) continue;
        seen[Y][X] = 1;
        queue[m++] = (uint16_t)(Y * REL_W + X);
      }
    }
    /* Rock goes on and on, or climbs, and people are seldom behind it; what is built is drawn over them. */
    int over = 0, bare = 0;
    for (int i = 0; i < m; i++) {
      const int qx = queue[i] % REL_W, qy = queue[i] / REL_W;
      over += r->over[qy][qx] > 25;
      bare += qy && r->kind[qy - 1][qx] == REL_VOID;
    }
    const int rock = !r->level && (cliff * 2 > m || (m >= 200 && over * 10 < m * 3 && bare * 20 < m) || (m >= 12 && cliff * 7 > m && over * 10 < m));
    for (int i = 0; i < m; i++) {
      uint8_t *k = &is[queue[i] / REL_W][queue[i] % REL_W];
      if (rock && *k == THING) *k = CLIFF;
    }
  }
  for (int x = 0; x < W; x++) for (int y = H - 1; y >= 0; y--) {
    const int k = is[y][x], n = len[y][x];
    if (!k) continue;
    if (k == EDGE) { r->lo[y][x] = r->hi[y][x] = over[y][x]; continue; }   /* the near edge of a room: level with it */
    if (k == THING) { r->lo[y][x] = r->hi[y][x] = foot[y][x]; r->stands[y][x] = 1; continue; }
    const float base = foot[y][x], whole = over[y][x] - base;
    const int real = over[y][x] > -1e8f && whole > (float)n * 16 * .4f, i = row[y][x];
    float each = real ? whole / (float)n : 0, at = i ? r->hi[y + 1][x] : base;
    if (!real) each = Repeats(r, x, y) ? 0 : Rise(i);
    if (each > 16) each = 16;
    if (!real && n > 3) { const float most = base + 24.0f * (float)Width(r, x, y); if (at + each > most) each = most > at ? most - at : 0; }
    r->lo[y][x] = at; r->hi[y][x] = at + each;
  }
  /* A column out of step with its neighbours goes with them. */
  for (int pass = 0; pass < 3; pass++) for (int y = 0; y < H; y++) {
    float line[REL_W];
    for (int x = 0; x < W; x++) {
      const float c = r->hi[y][x], a = x && is[y][x - 1] == CLIFF ? r->hi[y][x - 1] : c;
      const float b = x < W - 1 && is[y][x + 1] == CLIFF ? r->hi[y][x + 1] : c;
      line[x] = is[y][x] == CLIFF && a != c && b != c ? fmaxf(fminf(a, b), fminf(fmaxf(a, b), c)) : c;
    }
    memcpy(r->hi[y], line, sizeof(float) * (size_t)W);
  }
  for (int y = 0; y < H - 1; y++) for (int x = 0; x < W; x++)
    if (is[y][x] == CLIFF && is[y + 1][x] == CLIFF) r->lo[y][x] = r->hi[y + 1][x];
  /* ── light: what stands to the left and in front keeps it away ── */
  for (int y = 0; y <= H; y++) for (int x = 0; x <= W; x++) {
    #define LOW(X, Y) ((X) < 0 || (Y) < 0 || (X) >= W || (Y) >= H ? 1e9f : r->lo[Y][X])
    #define TOP(X, Y) ((X) < 0 || (Y) < 0 || (X) >= W || (Y) >= H ? -1e9f : r->hi[Y][X])
    const float here = fminf(fminf(LOW(x, y), LOW(x - 1, y)), fminf(LOW(x, y - 1), LOW(x - 1, y - 1)));
    float dark = 0;
    for (int d = 1; d <= 3; d++) {
      const float up = fmaxf(TOP(x - d, y), TOP(x - d, y - 1)) - here - d * 11.0f;
      if (up > dark) dark = up;
    }
    const float near = fmaxf(TOP(x, y - 1), TOP(x - 1, y - 1)) - here;
    const int none = (x == W || y == H || r->kind[y][x] == REL_VOID) && (!x || y == H || r->kind[y][x - 1] == REL_VOID) &&
                     (x == W || !y || r->kind[y - 1][x] == REL_VOID) && (!x || !y || r->kind[y - 1][x - 1] == REL_VOID);
    r->light[y][x] = none ? 1 : 1 - fminf(dark / 30, 1) * .34f - (near > 8 ? fminf(near / 32, 1) * .16f : 0);
  }
}

/* ── the painting, from the game's memory ───────────────────────────────── */
static int Word(const RelIn *in, int l, int x, int y)      /* the tile map's word at a dot */
{
  const int w = l ? in->w2 : in->w, h = l ? in->h2 : in->h;
  const int m = in->lay[l][(y >> 4) & (h - 1) & (REL_H - 1)][(x >> 4) & (w - 1)];
  return in->tile[l][(y >> 3 & 1) << 9 | (x >> 3 & 1) << 8 | m];
}
static int Dot4(const RelIn *in, int l, int e, int x, int y)
{
  if (e & 0x4000) x = 7 - x;
  if (e & 0x8000) y = 7 - y;
  const uint16_t *v = &in->vram[(in->chars[l] + (e & 1023) * 16 + y) & 0x7FFF];
  const int b = 7 - x;
  return (v[0] >> b & 1) | (v[0] >> (b + 8) & 1) << 1 | (v[8] >> b & 1) << 2 | (v[8] >> (b + 8) & 1) << 3;
}
uint32_t ReliefDot(const RelIn *in, int x, int y, int *near)
{
  const int a = Word(in, 0, x, y), b = Word(in, 1, x, y);
  const int ca = in->on & 1 ? Dot4(in, 0, a, x & 7, y & 7) : 0, cb = in->on & 2 ? Dot4(in, 1, b, x & 7, y & 7) : 0;
  *near = ca != 0;
  if (ca && (!cb || (a & 0x2000) || !(b & 0x2000))) return in->rgb[(a >> 10 & 7) << 4 | ca];
  return cb ? in->rgb[(b >> 10 & 7) << 4 | cb] : 0;
}
/* Which tiles are floor, which stand, which are nothing at all. */
void ReliefKinds(Relief *r, const RelIn *in)
{
  static uint16_t seen[65536];                             /* the void: its commonest tile, and that one's colour */
  static uint8_t known[65536];                             /* by the drawing: 1 stands, 2 empty, 3 lies, 4 stands in part, 5 the far layer's */
  const int w = in->w, h = in->h;
  int most = 0, common = -1, near;
  memset(known, 0, sizeof known);
  memset(seen, 0, sizeof seen);
  r->w = w; r->h = h;
  r->nothing = 0xFF000000u;
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    const int m = in->lay[0][y][x], n = in->lay[1][y][x], prop = in->prop[m], look = m | n << 8, walk = (prop & 7) != 7;
    r->stair[y][x] = 0;
    r->look[y][x] = (uint16_t)look;
    if (!known[look]) {
      float sum = 0, sq = 0;
      int moving = 0, dots = 0, none = 0, close = 0;
      for (int j = 1; j < 16; j += 3) for (int i = 1; i < 16; i += 3) {
        const uint32_t c = ReliefDot(in, x * 16 + i, y * 16 + j, &near);
        const float l = (float)((c & 255) + (c >> 8 & 255) + (c >> 16 & 255)) / 3.0f;
        sum += l; sq += l * l; dots++; none += !c; close += near;
        const int e = Word(in, !near, x * 16 + i, y * 16 + j) & 1023;
        moving += e >= 0x280 && e < 0x300;
      }
      const float mean = sum / (float)dots, dev = sqrtf(fmaxf(sq / (float)dots - mean * mean, 0));
      /* What only the far layer has is a sky, a sea, a pit: nothing that stands. */
      known[look] = none > dots * 9 / 10 || (mean < 14 && dev < 9) || (mean < 26 && dev < 2.5f) ? 2 : moving > dots * 2 / 3 ? 3 : close * 5 < dots * 2 ? 5 : close * 10 < dots * 9 ? 4 : 1;
    }
    if (known[look] == 2 && ++seen[look] > most) { most = seen[look]; common = look; r->nothing = 0xFF000000u | ReliefDot(in, x * 16 + 8, y * 16 + 8, &near); }
    if (walk) r->stair[y][x] = (prop & 0xC0) != 0;
    r->kind[y][x] = walk ? REL_FLOOR : known[look] == 2 ? REL_VOID : known[look] == 3 || known[look] == 5 ? REL_FLAT : REL_SOLID;
  }
  /* An edge against the sky would lift the sky with it: it lies too. */
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (r->kind[y][x] == REL_SOLID && known[r->look[y][x]] == 4)
    for (int d = 0; d < 9; d++) {
      const int X = x + d % 3 - 1, Y = y + d / 3 - 1;
      if (X >= 0 && Y >= 0 && X < w && Y < h && known[r->look[Y][X]] == 5 && r->kind[Y][X] == REL_FLAT) { r->kind[y][x] = REL_FLAT; break; }
    }
  /* One tile fills all that is not part of any room; it may count as floor. */
  if (most >= 40) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (r->look[y][x] == common ||
    (known[r->look[y][x]] == 2 && (0xFF000000u | ReliefDot(in, x * 16 + 8, y * 16 + 8, &near)) == r->nothing)) r->kind[y][x] = REL_VOID;
}

/* ── what stands ────────────────────────────────────────────────────────── */
enum { NEAR = 1, FAR = 2, TOP = 4, OVER = 8, DARK = 16, LINE = 32, UP = 64 };   /* of a dot; TOP: the near layer is seen; OVER: it hides people */
static uint8_t s_dot[REL_PH][REL_PW];
static uint16_t s_run[REL_PH][REL_PW];                     /* which run of dots, one above the other; 0: none */
uint8_t g_relief_dots[REL_PH][REL_PW][2];
uint32_t g_relief_rows[REL_H];
typedef struct {
  int16_t own, x, top, foot, set;                               /* dots top .. foot - 1; set: the row it stands on */
  float base, up, lean, h, back;                           /* upright for so far, then leaning so much; its height; how far back it goes */
  int32_t of;                                              /* the thing */
  int16_t next;                                            /* the same surface, a column on; -1 */
  uint8_t mark, solid, open;
} Run;
enum { RUNS = 65535 };
static Run s_r[RUNS + 1];
static int32_t s_of[RUNS + 1];
static int Of(int i) { while (s_of[i] != i) i = s_of[i] = s_of[s_of[i]]; return i; }
typedef struct { int16_t x0, x1, top, foot; int solid, dots; } Thing;
static Thing s_thing[RUNS + 1];

static void Dots(const Relief *r, const RelIn *in)
{
  const uint32_t black = r->nothing;
  static uint16_t had[65536];                              /* where the same tile has been done already, + 1 */
  uint8_t dark[256];
  memset(had, 0, sizeof had);
  for (int i = 0; i < 256; i++) {
    int far = 0;
    for (int k = 0; k < 24; k += 8) far += abs((int)(in->rgb[i] >> k & 255) - (int)(black >> k & 255));
    dark[i] = far < 12 ? DARK : 0;
  }
  for (int ty = 0; ty < r->h; ty++) for (int tx = 0; tx < r->w; tx++) {
    const int look = r->look[ty][tx], from = had[look] - 1;
    if (from >= 0) {
      const int fx = from % REL_W * 16, fy = from / REL_W * 16;
      for (int y = 0; y < 16; y++) memcpy(&s_dot[ty * 16 + y][tx * 16], &s_dot[fy + y][fx], 16);
      continue;
    }
    had[look] = (uint16_t)(ty * REL_W + tx + 1);
    for (int cy = ty * 2; cy < ty * 2 + 2; cy++) for (int cx = tx * 2; cx < tx * 2 + 2; cx++) {
      const int a = Word(in, 0, cx * 8, cy * 8), b = Word(in, 1, cx * 8, cy * 8);
      for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
        const int ca = in->on & 1 ? Dot4(in, 0, a, x, y) : 0, cb = in->on & 2 ? Dot4(in, 1, b, x, y) : 0;
        const int near = ca && (!cb || (a & 0x2000) || !(b & 0x2000)), e = near ? a : b, c = near ? ca : cb;
        s_dot[cy * 8 + y][cx * 8 + x] = (uint8_t)((ca ? NEAR : 0) | (cb ? FAR : 0) | (near ? TOP : 0) | (c && (e & 0x2000) ? OVER : 0) | (c ? dark[(e >> 10 & 7) << 4 | c] : DARK));
      }
    }
  }
}
static int16_t s_floors[256];
static uint8_t s_green[REL_H][REL_W];                      /* leaves or grass, by its colour */
static uint8_t s_some[REL_H][REL_W];                       /* tiles with a dot above the ground: the others are passed over */
void ReliefLook(Relief *r, const RelIn *in)
{
  Dots(r, in);
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    int n = 0;
    for (int j = 1; j < 16; j += 2) for (int i = 1; i < 16; i += 2) n += (s_dot[y * 16 + j][x * 16 + i] & (OVER | DARK)) == OVER;
    r->over[y][x] = (uint8_t)(n * 100 / 64);
  }
}
static uint8_t s_lift[REL_H][REL_W];
/* Which dots are above the ground. */
static void Raise(const Relief *r, const RelIn *in)
{
  const int W = r->w, H = r->h;
  /* s_floors: the far layer's tiles: seen as floor, or as something that stands */
  static uint8_t cover[REL_H][REL_W], dim[REL_H][REL_W], door[REL_H][REL_W];
  memset(s_floors, 0, sizeof s_floors);
  memset(door, 0, sizeof door);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    int near = 0, over = 0, dark = 0;
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) { const int d = s_dot[y * 16 + j][x * 16 + i]; dark += (d & DARK) != 0; near += d & NEAR; over += (d & OVER) != 0; }
    cover[y][x] = (uint8_t)(near * 100 / 256);
    dim[y][x] = dark > 80;                                  /* a rim against the void */
    if (r->kind[y][x] == REL_FLOOR ? near < 128 && over < 128 : near < 8) s_floors[in->lay[1][y][x]] += r->kind[y][x] == REL_FLOOR ? 1 : -1;
  }
  for (int y = 1; y < H; y++) for (int x = 1; x < W - 1; x++)       /* a door is walked through, but stands */
    door[y][x] = r->kind[y][x] == REL_FLOOR && (in->prop[in->lay[0][y][x]] & 0x20) &&
                 (r->stands[y - 1][x] || door[y - 1][x]) && (r->stands[y][x - 1] || r->stands[y][x + 1]);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    const int k = r->kind[y][x], cut = cover[y][x] >= 3 && cover[y][x] <= 96, lies = s_floors[in->lay[1][y][x]] > 0;
    const int thing = r->stands[y][x], cliff = k == REL_SOLID && !thing;
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) {
      uint8_t *d = &s_dot[y * 16 + j][x * 16 + i];
      int up = 0;
      if (cliff) up = 0;
      else if (thing) up = (*d & OVER) || !cut || (*d & NEAR) || !lies;
      else if (r->rock) up = (*d & OVER) && (s_lift[y][x] || (y < H - 1 && r->stands[y + 1][x]) || (y && r->stands[y - 1][x]));
      else up = (*d & OVER) || (door[y][x] && !(*d & DARK));
      if (up && (*d & DARK) && !(thing && !cut && !dim[y][x])) up = 0;
      if (up) *d |= UP;
    }
  }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    int c[3] = {0, 0, 0}, near;
    for (int j = 1; j < 16; j += 3) for (int i = 1; i < 16; i += 3) { const uint32_t v = ReliefDot(in, x * 16 + i, y * 16 + j, &near); for (int k = 0; k < 3; k++) c[k] += (int)(v >> k * 8 & 255); }
    s_green[y][x] = c[1] * 10 > c[0] * 11 && c[1] * 10 > c[2] * 13;
  }
  /* The grass about a trunk lies: what has the colours of the grass below and touches the rim of the tile. */
  for (int y = 0; y < H - 1; y++) for (int x = 0; x < W; x++) {
    if (!r->stands[y][x] || r->kind[y + 1][x] != REL_FLOOR || !s_green[y + 1][x]) continue;
    uint32_t of[16];
    uint8_t todo[256], is[256] = {0};
    int n = 0, m = 0, near;
    for (int k = 0; k < 256 && n < 16; k++) {
      const uint32_t v = ReliefDot(in, x * 16 + k % 16, y * 16 + 16 + k / 16, &near);
      int j = 0;
      while (j < n && of[j] != v) j++;
      if (j == n && (v >> 8 & 255) > (v & 255) + 12 && (v >> 8 & 255) > (v >> 16 & 255) + 24 && (v >> 8 & 255) > 72) of[n++] = v;
    }
    for (int k = 0; k < 256; k++) {
      const uint32_t v = ReliefDot(in, x * 16 + k % 16, y * 16 + k / 16, &near);
      for (int j = 0; j < n; j++) if (of[j] == v) is[k] = 1;
      if (is[k] && (k >= 240 || k % 16 == 0 || k % 16 == 15)) { is[k] = 2; todo[m++] = (uint8_t)k; }
    }
    while (m) {
      const int k = todo[--m];
      s_dot[y * 16 + k / 16][x * 16 + k % 16] &= (uint8_t)~UP;
      if (k > 15 && is[k - 16] == 1) { is[k - 16] = 2; todo[m++] = (uint8_t)(k - 16); }
      if (k < 240 && is[k + 16] == 1) { is[k + 16] = 2; todo[m++] = (uint8_t)(k + 16); }
      if (k % 16 && is[k - 1] == 1) { is[k - 1] = 2; todo[m++] = (uint8_t)(k - 1); }
      if (k % 16 < 15 && is[k + 1] == 1) { is[k + 1] = 2; todo[m++] = (uint8_t)(k + 1); }
    }
  }
  /* Where a wall fades into the void dot by dot: no holes in it. */
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    int any = 0;
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) any |= s_dot[y * 16 + j][x * 16 + i];
    s_some[y][x] = (any & UP) != 0;
  }
#define PASS(y) if (!((y) & 15) && !s_some[(y) >> 4][x >> 4]) { y += 15; continue; }
  for (int x = 0; x < W * 16; x++) for (int y = 0, last = -9; y < H * 16; y++) {
    PASS(y)
    if (!r->stands[y >> 4][x >> 4]) { last = -9; continue; }
    if (!(s_dot[y][x] & UP)) continue;
    if (y - last > 1 && y - last < 6) for (int k = last + 1; k < y; k++) s_dot[k][x] |= UP;
    last = y;
  }
  /* A plate hung on a wall that the far layer draws: wall right above it and right below. */
  int empty = 0;
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) empty += r->kind[y][x] == REL_VOID;
  for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++) {
    if (empty * 8 > W * H || !r->stands[y][x] || !r->stands[y - 1][x] || !r->stands[y + 1][x]) continue;
    int edge = 0, any = 0;
    for (int i = 0; i < 16; i++) edge += ((s_dot[y * 16 - 1][x * 16 + i] & UP) != 0) + ((s_dot[y * 16 + 16][x * 16 + i] & UP) != 0);
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) any += (s_dot[y * 16 + j][x * 16 + i] & UP) != 0;
    if (edge < 31 || any > 250) continue;
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) s_dot[y * 16 + j][x * 16 + i] |= UP;
    s_some[y][x] = 1;
  }
  /* A sign, a lintel: a hole in a front with front all around it, where nobody walks. */
  for (int x = 0; x < W * 16; x++) for (int y = 0, last = -99; y < H * 16; y++) {
    PASS(y)
    if (!(s_dot[y][x] & UP)) continue;
    const int gap = y - last - 1, mid = (y + last) / 2, from = last;
    last = y;
    if (gap < 1 || gap > 24 || r->kind[mid >> 4][x >> 4] == REL_FLOOR || r->kind[mid >> 4][x >> 4] == REL_VOID) continue;
    int sides = 0;
    for (int s = -1; s < 2; s += 2) for (int d = 1; d < 48; d++) {
      const int X = x + d * s;
      if (X < 0 || X >= W * 16 || r->kind[mid >> 4][X >> 4] == REL_FLOOR) break;
      if (d > 2 && (s_dot[mid][X] & UP) && r->stands[mid >> 4][X >> 4]) { sides++; break; }
    }
    if (sides == 2) for (int k = from + 1; k < y; k++) { s_dot[k][x] |= UP; s_some[k >> 4][x >> 4] = 1; }
  }
  /* A bed's foot, a pillow: not drawn over people, but part of what is. */
  for (int x = 0; x < W * 16; x++) for (int y = 16, n = 0; y < H * 16; y++) {
    if (!(y & 15) && !s_some[y >> 4][x >> 4] && !s_some[(y >> 4) - 1][x >> 4]) { y += 15; continue; }
    uint8_t *d = &s_dot[y][x];
    const int c = cover[y >> 4][x >> 4];
    if (*d & UP) { n = 0; continue; }
    if (n < 20 && (s_dot[y - 1][x] & UP) && r->kind[y >> 4][x >> 4] == REL_FLOOR && c >= 3 && c <= 90 && (*d & (NEAR | FAR | TOP)) == (NEAR | FAR | TOP) && !(*d & DARK)) { *d |= UP; n++; s_some[y >> 4][x >> 4] = 1; }
  }
  for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++) {
    if (r->kind[y][x] != REL_FLOOR) continue;
    int any = 0, left = 0, right = 0, low = 0, high = 0;
    for (int i = 0; i < 16; i++) {
      left += (s_dot[y * 16 + i][x * 16 - 1] & UP) != 0; right += (s_dot[y * 16 + i][x * 16 + 16] & UP) != 0;
      low += (s_dot[y * 16 + 16][x * 16 + i] & UP) != 0; high += (s_dot[y * 16 - 1][x * 16 + i] & UP) != 0;
      any += (s_dot[y * 16 + i][x * 16 + 8] & UP) != 0;
    }
    if (any < 12 && left > 10 && right > 10 && low > 10 && high > 10 && (s_some[y][x] = 1))
      for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) s_dot[y * 16 + j][x * 16 + i] |= UP;
  }
}
static int Low(const RelIn *in, int x, int y)              /* is the near layer dark there? */
{
  const int e = Word(in, 0, x, y), c = Dot4(in, 0, e, x & 7, y & 7);
  const uint32_t q = in->rgb[(e >> 10 & 7) << 4 | c];
  return !c || (q & 255) + (q >> 8 & 255) + (q >> 16 & 255) < 60;
}
/* What the ground looks like under things: the far layer, where that is floor;
 * else the nearest piece of bare ground. */
static void Under(Relief *r, const RelIn *in)
{
  static uint16_t queue[REL_W * REL_H];
  int n = 0;
  for (int y = 0; y < REL_H; y++) for (int x = 0; x < REL_W; x++) {
    r->under[y][x][0] = r->under[y][x][1] = 255;
    if (x >= r->w || y >= r->h) continue;
    int up = 0, dark = 0;
    for (int j = 1; j < 16; j += 2) for (int i = 1; i < 16; i += 2) { const int d = s_dot[y * 16 + j][x * 16 + i]; up += (d & UP) != 0; dark += (d & DARK) != 0; }
    if (up || dark > 20 || r->kind[y][x] == REL_VOID || r->kind[y][x] == REL_FLAT || (r->kind[y][x] == REL_SOLID && !r->stands[y][x])) continue;
    r->under[y][x][0] = (uint8_t)x; r->under[y][x][1] = (uint8_t)y;
    queue[n++] = (uint16_t)(y * REL_W + x);
  }
  for (int i = 0; i < n; i++) for (int k = 1; k < 9; k += 2) {
    const int x = queue[i] % REL_W, y = queue[i] / REL_W, X = x + k % 3 - 1, Y = y + k / 3 - 1;
    if (X < 0 || Y < 0 || X >= r->w || Y >= r->h || r->under[Y][X][1] != 255 || r->kind[Y][X] == REL_VOID) continue;
    memcpy(r->under[Y][X], r->under[y][x], 2);
    queue[n++] = (uint16_t)(Y * REL_W + X);
  }
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    int far = 0, up = 0, low = 0;                          /* 254: the other layer has it */
    for (int j = 1; j < 16; j += 2) for (int i = 1; i < 16; i += 2) { const int d = s_dot[y * 16 + j][x * 16 + i]; if (d & UP) { up++; far += (d & (NEAR | FAR)) == (NEAR | FAR); low += (d & TOP) ? s_floors[in->lay[1][y][x]] <= 0 : Low(in, x * 16 + i, y * 16 + j); } }
    if (up && far * 10 > up * 9 && low * 3 < up) r->under[y][x][0] = 254;
  }
}
static float Ground(const Relief *r, int x, int row)       /* where something with its foot on this row stands */
{
  const int tx = x >> 4, ty = row >> 4 >= r->h ? r->h - 1 : row >> 4;
  return r->kind[ty][tx] == REL_SOLID && !r->stands[ty][tx] ? r->hi[ty][tx] : r->lo[ty][tx];
}
static float Height(const Run *q, int row)
{
  const float k = (float)(q->set - row);
  return q->base + (k <= q->up ? k : q->up + (k - q->up) * q->lean);
}
static int Runs(const Relief *r)
{
  int n = 0;
  /* A line on the floor, the rim of a room: too low to stand. */
  for (int x = 0; x < r->w * 16; x++) for (int y = 0, a = 0; y <= r->h * 16; y++) {
    if (y == a && y < r->h * 16 && !(y & 15) && !s_some[y >> 4][x >> 4]) { y += 15; a = y + 1; continue; }
    if (y < r->h * 16 && (s_dot[y][x] & UP)) continue;
    if (y > a && y - a < 7) {
      int wide = 1;                                        /* unless it is the end of something */
      for (int s = -1; s < 2; s += 2) for (int d = 1; d < 40; d++) {
        const int X = x + d * s;
        if (X < 0 || X >= r->w * 16 || !(s_dot[a][X] & UP) || (a && (s_dot[a - 1][X] & UP)) || (y + 2 < r->h * 16 && (s_dot[y + 2][X] & UP))) break;
        wide++;
      }
      if (wide > 12) for (int k = a; k < y; k++) s_dot[k][x] |= LINE;
    }
    a = y + 1;
  }
  for (int y = 0; y < r->h * 16; y++) for (int x = 0; x < r->w * 16; x++) if (s_dot[y][x] & LINE) s_dot[y][x] &= (uint8_t)~UP;
  memset(s_run, 0, sizeof s_run);
  for (int x = 0; x < r->w * 16; x++) {
    Run *q = NULL;
    for (int y = r->h * 16 - 1; y >= 0; y--) {
      if ((y & 15) == 15 && !s_some[y >> 4][x >> 4]) { y -= 15; q = NULL; continue; }
      if (!(s_dot[y][x] & UP)) { q = NULL; continue; }
      const int ty = y >> 4, tx = x >> 4;
      /* Behind a place one can walk, something else begins. */
      if (q && (y & 15) == 15 && r->stands[ty][tx] && !r->stands[ty + 1][tx]) q = NULL;
      if (!q) {
        if (n >= RUNS - 1) return n;
        q = &s_r[++n];
        memset(q, 0, sizeof *q);
        q->x = (int16_t)x; q->foot = q->set = (int16_t)(y + 1); q->next = -1;
        q->base = Ground(r, x, y + 1);
        s_of[n] = n;
      }
      q->top = (int16_t)y;
      q->solid |= r->stands[ty][tx];
      s_run[y][x] = (uint16_t)n;
    }
  }
  for (int i = 1; i <= n; i++) {
    const int up = s_r[i].top - 1, tx = s_r[i].x >> 4;
    s_r[i].open = up < 0 || (r->kind[up >> 4][tx] == REL_VOID) || ((s_dot[up][s_r[i].x] & DARK) && r->kind[up >> 4][tx] != REL_FLOOR);
  }
  /* Nor single hairs on top of it. */
  static int16_t cut[RUNS + 1];
  for (int i = 1; i <= n; i++) {
    const Run *q = &s_r[i];
    int tops[13], m = 0;
    cut[i] = q->top;
    if (!q->open || q->foot - q->top < 24) continue;
    for (int d = -6; d < 7; d++) {
      const int x = q->x + d, y = (q->top + q->foot * 2) / 3, j = x < 0 || x >= r->w * 16 ? 0 : s_run[y][x];
      if (!j) continue;
      int k = m++;
      for (; k > 0 && tops[k - 1] > s_r[j].top; k--) tops[k] = tops[k - 1];
      tops[k] = s_r[j].top;
    }
    const int most = tops[m / 2];
    if (m > 6 && q->top < most - 1 && q->top > most - 20) cut[i] = (int16_t)most;
  }
  for (int i = 1; i <= n; i++) {
    for (int y = s_r[i].top; y < cut[i]; y++) s_run[y][s_r[i].x] = 0;
    s_r[i].top = cut[i];
  }
  for (int i = 1; i <= n; i++) {
    if (s_r[i].x + 1 >= r->w * 16) continue;
    for (int y = s_r[i].top; y < s_r[i].foot; y++) {
      const int j = s_run[y][s_r[i].x + 1];
      if (j) s_of[Of(j)] = Of(i);
    }
  }
  return n;
}
static void Things(int n)
{
  for (int i = 1; i <= n; i++) s_thing[i] = (Thing){.x0 = 32767, .top = 32767, .x1 = -1, .foot = -1};
  for (int i = 1; i <= n; i++) {
    Thing *t = &s_thing[s_r[i].of = Of(i)];
    if (s_r[i].x < t->x0) t->x0 = s_r[i].x;
    if (s_r[i].x > t->x1) t->x1 = s_r[i].x;
    if (s_r[i].top < t->top) t->top = s_r[i].top;
    if (s_r[i].foot > t->foot) t->foot = s_r[i].foot;
    t->solid += s_r[i].solid; t->dots += s_r[i].foot - s_r[i].top;
  }
}
/* The lowest foot of the same thing within `reach` columns to one side; 0: none lower by at most `most`. */
static int s_col[REL_PW + 1];                              /* the first run of each column: they come in order */
static int Lower(const Run *q, int side, int reach, int most, int w)
{
  int best = 0;
  for (int d = 1; d <= reach; d++) {
    const int x = q->x + d * side;
    if (x < 0 || x >= w) break;
    for (int j = s_col[x]; j < s_col[x + 1]; j++) {
      const int f = s_r[j].foot;
      if (s_r[j].of == q->of && f > q->foot && f <= q->foot + most && (!best || f > s_r[best].foot)) best = j;
    }
  }
  return best;
}
static void Stand(const Relief *r, int n)
{
  const int w = r->w * 16;
  static int16_t set[RUNS + 1];
  static float base[RUNS + 1];
  for (int x = 0, i = 1; x <= w; x++) { while (i <= n && s_r[i].x < x) i++; s_col[x] = i; }
  /* An arch, the bay between two posts, a cloth beyond the legs: they hang from what stands beside them. */
  for (int i = 1; i <= n; i++) {
    const Run *q = &s_r[i];
    const Thing *t = &s_thing[q->of];
    set[i] = q->foot; base[i] = q->base;
    const int a = q->open ? 0 : Lower(q, -1, 48, 56, w), b = a ? Lower(q, 1, 48, 56, w) : 0;
    int to = a && b ? s_r[a].foot < s_r[b].foot ? a : b : 0;
    if (t->x1 - t->x0 < 64) for (int s = -1; s < 2; s += 2) { const int k = Lower(q, s, 9, 14, w); if (k && (!to || s_r[k].foot > s_r[to].foot)) to = k; }
    if (to) { set[i] = s_r[to].foot; base[i] = s_r[to].base; }
  }
  for (int i = 1; i <= n; i++) {
    Run *q = &s_r[i];
    const Thing *t = &s_thing[q->of];
    q->set = set[i]; q->base = base[i];
    const int H = q->set - q->top, wide = t->x1 - t->x0 + 1, tall = t->foot - t->top;
    int own = 1;                                           /* how wide it is about here, where it is widest */
    for (int k = 1; k < 4; k++) {
      const int row = q->top + (q->foot - q->top) * k / 4;
      int m = 1;
      if (q->open && k != 2) continue;
      for (int s = -1; s < 2; s += 2) for (int d = 1; d < 64; d++) {
        const int x = q->x + d * s;
        if (x < 0 || x >= w || !s_run[row][x] || s_r[s_run[row][x]].of != q->of) break;
        m++;
      }
      if (m > own) own = m;
    }
    int sole = 1;                                          /* and at its foot */
    for (int s = -1; s < 2; s += 2) for (int d = 1; d < 12; d++) {
      const int x = q->x + d * s, j = x < 0 || x >= w ? 0 : s_run[q->foot > 3 ? q->foot - 3 : 0][x];
      if (!j || s_r[j].of != q->of) break;
      sole++;
    }
    q->lean = 0;
    if (!t->solid) q->up = fminf(12, (float)tall * .5f);                            /* a bed, flowers */
    else if (wide <= 40 && tall <= 48) q->up = (float)tall > 1.9f * (float)wide ? (float)tall : fmaxf(8, (float)tall * .5f);
    else if (q->open && H > 48 && sole < 10) q->up = 8;                             /* the rim of a side wall */
    else if (H > 48 && own * 5 < H * 2) q->up = fminf(28, (float)own * .5f + 6);     /* a counter, a side wall: seen from above */
    else if (q->open) q->up = fminf(72, (float)own * 1.3f + 16);                    /* a room's wall */
    else if (wide < 64) q->up = (float)H;                                           /* a tree, a post, a tower */
    else { q->up = 36; q->lean = .5f; }                                             /* a house: front, then roof */
    if (r->level && t->solid) { q->up = 32; q->lean = 0; }  /* machines and pipes: all as high as each other, level on top */
    q->own = (int16_t)own;
  }
  /* A few columns alone among others that agree go with them: no blades across a front. */
  for (int i = 1; i <= n; i++) {
    Run *q = &s_r[i];
    const int row = (q->top + q->foot) / 2;
    const Run *side[2] = {NULL, NULL};
    if (q->open) continue;
    for (int s = 0; s < 2; s++) for (int d = 1; d < 7 && !side[s]; d++) {
      const int x = q->x + (s ? d : -d), j = x < 0 || x >= w ? 0 : s_run[row][x];
      if (!j || s_r[j].of != q->of) break;
      if (abs(s_r[j].set - q->set) > 1 || fabsf(s_r[j].up - q->up) > 6 || s_r[j].lean != q->lean) side[s] = &s_r[j];
    }
    const Run *a = side[0], *b = side[1];
    if (!a || !b || abs(a->set - b->set) > 2 || fabsf(a->up - b->up) > 6 || a->lean != b->lean || a->set < q->foot - 24) continue;
    q->set = a->set > q->foot ? a->set : q->foot; q->base = a->base; q->up = a->up; q->lean = a->lean;
  }
  for (int i = 1; i <= n; i++) {
    Run *q = &s_r[i];
    const int H = q->set - q->top, own = q->own;
    q->h = Height(q, q->top);
    const int level = (float)H > q->up + 1;
    q->back = (float)q->top + q->h - (level ? 2 : q->open ? 3 : fmaxf(3, fminf(fminf(10, (float)own * .4f), (float)H * .3f)));
  }
}

/* ── the shape, as quads ────────────────────────────────────────────────── */
enum { QUADS = 90000 };
static RelV s_v[QUADS][4];
static uint8_t s_chunk[QUADS];
static int s_q, s_lost;
static void At(int k, float x, float z, float h, float tx, float ty, float light, float id)
{
  #define E(v) (int16_t)lrintf((v) * 8)
  s_v[s_q][k] = (RelV){{E(x), E(h), E(z)}, {E(tx), E(ty)}, (uint8_t)(light * 128 + .5f), (uint8_t)id};
}
static void Done(int x, int y)
{
  const int cx = x < 0 ? 0 : x >> 7, cy = y < 0 ? 0 : y >> 7;
  s_chunk[s_q] = (uint8_t)((cy < REL_CH ? cy : REL_CH - 1) * REL_CW + (cx < REL_CW ? cx : REL_CW - 1));
  if (s_q < QUADS - 1) s_q++; else s_lost++;
}
static void Corner(int k, float x, float row, float h, float tx, float light) { At(k, x, row + h, h, tx, row, light, 255); }
#ifdef _WIN32
/* The height solver works one column at a time. Two adjacent columns can
 * disagree by several tiles. A vertical strip between them used to sample
 * that many pixels of unrelated artwork. Give both tiles the same vertex
 * instead. Leave the solved heights for feet and object placement alone. */
static void Land(const Relief *r)
{
  static float height[REL_H + 1][REL_W + 1];
  for (int y = 0; y <= r->h; y++) for (int x = 0; x <= r->w; x++) {
    float sum = 0, all = 0;
    int n = 0, count = 0;
    for (int j = y - 1; j <= y; j++) for (int i = x - 1; i <= x; i++) {
      if (j < 0 || i < 0 || j >= r->h || i >= r->w) continue;
      const float h = j < y ? r->lo[j][i] : r->hi[j][i];
      all += h; count++;
      if (r->kind[j][i] != REL_VOID) { sum += h; n++; }
    }
    height[y][x] = n ? sum / n : count ? all / count : 0;
  }
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    for (int k = 0; k < 4; k++) {
      const int i = x + (k >> 1), j = y + (k & 1);
      const float X = (float)i * 16, Y = (float)j * 16;
      Corner(k, X, Y, height[j][i], X, r->light[j][i]);
    }
    Done(x * 16, y * 16);
  }
}
#else
static void Land(const Relief *R)
{
  for (int y = 0; y < R->h; y++) for (int x = 0; x < R->w; x++) {
    const float X = (float)x * 16, Y = (float)y * 16, lo = R->lo[y][x], hi = R->hi[y][x];
    const int none = R->kind[y][x] == REL_VOID;
#define SIDE(d) (1 - .4f * fminf((d) / 12, 1))               /* a mere seam keeps its light */
#define LIT(X, Y) (none ? 1 : R->light[Y][X])
    Corner(0, X, Y, hi, X, LIT(x, y)); Corner(1, X, Y + 16, lo, X, LIT(x, y + 1));
    Corner(2, X + 16, Y, hi, X + 16, LIT(x + 1, y)); Corner(3, X + 16, Y + 16, lo, X + 16, LIT(x + 1, y + 1));
    Done(x * 16, y * 16);
    if (x + 1 < R->w && fabsf(R->lo[y][x + 1] - lo) + fabsf(R->hi[y][x + 1] - hi) > .02f) {
      const float lo1 = R->lo[y][x + 1], hi1 = R->hi[y][x + 1], l = none && R->kind[y][x + 1] == REL_VOID ? 1 : SIDE(fmaxf(fabsf(lo1 - lo), fabsf(hi1 - hi))), in = lo1 + hi1 > lo + hi ? 1 : -1, e = X + 16 + in * .6f;
      /* the paint of the higher one, going round the corner */
      Corner(0, X + 16, Y, hi, in > 0 ? e + fabsf(hi1 - hi) : e, l); Corner(1, X + 16, Y + 16, lo, in > 0 ? e + fabsf(lo1 - lo) : e, l);
      Corner(2, X + 16, Y, hi1, in > 0 ? e : e - fabsf(hi1 - hi), l); Corner(3, X + 16, Y + 16, lo1, in > 0 ? e : e - fabsf(lo1 - lo), l);
      Done(x * 16, y * 16);
    }
    if (y + 1 < R->h && fabsf(R->hi[y + 1][x] - lo) > .02f) {
      const float h1 = R->hi[y + 1][x], d = fabsf(h1 - lo), l = none && R->kind[y + 1][x] == REL_VOID ? 1 : SIDE(d);
      Corner(0, X, Y + 16, lo, X, l); Corner(1, X, Y + 16, h1, X, l);
      Corner(2, X + 16, Y + 16, lo, X + 16, l); Corner(3, X + 16, Y + 16, h1, X + 16, l);
      s_v[s_q][lo > h1].t[1] += E(d); s_v[s_q][2 + (lo > h1)].t[1] += E(d);
      Done(x * 16, y * 16);
    }
  }
}
#endif
#include "field_rock.inc"
static int Same(const Run *a, const Run *b)
{
  return a->of == b->of && a->set == b->set && a->base == b->base && a->up == b->up && a->lean == b->lean;
}
static void Fronts(int n, int w)
{
  static uint8_t done[RUNS + 1];
  memset(done, 0, sizeof done);
  for (int i = 1; i <= n; i++) {
    if (done[i]) continue;
    const int mark = (s_r[i].x * 7 + s_r[i].foot * 31) % 252 + 1;      /* by its place: the same when another thing changes */
    int top = s_r[i].top, foot = s_r[i].foot, last = i;
    for (int j = i; j;) {
      done[j] = 1; s_r[j].mark = (uint8_t)mark; last = j;
      if (s_r[j].top < top) top = s_r[j].top;
      if (s_r[j].foot > foot) foot = s_r[j].foot;
      int k = 0, had = 0;
      if (s_r[j].x + 1 < w) for (int y = s_r[j].top; y < s_r[j].foot; y++) {
        const int c = s_run[y][s_r[j].x + 1];
        if (!c || c == had) continue;
        had = c;
        if (!done[c] && Same(&s_r[c], &s_r[j])) { k = c; break; }
      }
      j = k;
    }
    const Run *q = &s_r[i];
    const float x0 = q->x, x1 = (float)s_r[last].x + 1;
    int a = foot;
    const int knee = q->set - (int)q->up;
    while (a > top) {
      const int b = knee < a && knee > top ? knee : top;
      const float light = (float)(q->set - a) < q->up ? .92f : q->lean > 0 ? 1.0f : 1.06f;
      const float ha = Height(q, a), hb = Height(q, b);
      At(0, x0, (float)b + hb, hb, x0, (float)b, light, (float)mark); At(1, x0, (float)a + ha, ha, x0, (float)a, light, (float)mark);
      At(2, x1, (float)b + hb, hb, x1, (float)b, light, (float)mark); At(3, x1, (float)a + ha, ha, x1, (float)a, light, (float)mark);
      Done(q->x, a - 1);
      a = b;
    }
  }
}
/* Limit how far the inferred sides can stretch one column of artwork. */
static float SideBack(float z, float back)
{
#ifdef _WIN32
  return fmaxf(back, z - 2);
#else
  (void)z;
  return back;
#endif
}
static void Sides(int n, int w)
{
  for (int i = 1; i <= n; i++) {
    const Run *q = &s_r[i];
    const int knee = q->set - (int)q->up;
    for (int s = -1; s < 2; s += 2) {
      const int x = q->x + s;
      const float X = (float)q->x + (s > 0), tx = (float)q->x + .5f;
#ifdef _WIN32
      const float light = s < 0 ? .86f : .76f;
#else
      const float light = s < 0 ? .70f : .56f;
#endif
      for (int y = q->foot; y > q->top;) {
        int b = y;
        float back = q->back;                              /* no gap before what goes on behind */
        const int stop = y > knee ? knee > q->top ? knee : q->top : q->top;
        for (; b > stop; b--) {                             /* as long as nothing stands beside it there */
          const int j = x < 0 || x >= w ? 0 : s_run[b - 1][x];
          if (j && Height(&s_r[j], b - 1) > Height(q, b - 1) - .6f) break;
          if (j) { const float z = (float)b + Height(&s_r[j], b - 1) - 1; if (z > q->back - 20) back = fminf(back, z); }
        }
        if (b == y) { y--; continue; }
        const float ha = Height(q, y), hb = Height(q, b), za = (float)y + ha, zb = (float)b + hb;
        if (y > knee) {
          At(0, X, zb, hb, tx, (float)b, light, 0); At(1, X, za, ha, tx, (float)y - .5f, light, 0);
          At(2, X, SideBack(zb, back), hb, tx, (float)b, light, 0);
          At(3, X, SideBack(za, back), ha, tx, (float)y - .5f, light, 0);
        } else {
#ifdef _WIN32
          const float d = fminf(2, q->up);
#else
          const float d = q->lean > 0 && !s_green[(q->top + q->foot) >> 5][q->x >> 4] ? 400 : fminf(6, q->up);  /* a house is solid, a table is not */
#endif
          At(0, X, zb, hb, tx, (float)b, light, 0); At(1, X, za, ha, tx, (float)y, light, 0);
          At(2, X, zb, fmaxf(hb - d, q->base), tx, (float)b, light, 0); At(3, X, za, fmaxf(ha - d, q->base), tx, (float)y, light, 0);
        }
        Done(q->x, y - 1);
        y = b;
      }
    }
    /* The top of what is upright, as thick as it is. */
    if (q->set - q->top > (int)q->up + 1) continue;
    const int j = q->x ? s_run[q->top][q->x - 1] : 0;
    if (j && s_r[j].top == q->top && Same(&s_r[j], q) && s_r[j].back == q->back) continue;
    int e = i;
    for (int x = q->x + 1; x < w; x++) {
      const int k = s_run[q->top][x];
      if (!k || s_r[k].top != q->top || !Same(&s_r[k], q) || s_r[k].back != q->back) break;
      e = k;
    }
    const float x0 = q->x, x1 = (float)s_r[e].x + 1, z = (float)q->top + q->h, ty = (float)q->top + .5f;
    const float back = SideBack(z, q->back);
    At(0, x0, back, q->h, x0, ty, 1.08f, 0); At(1, x0, z, q->h, x0, ty, 1.08f, 0);
    At(2, x1, back, q->h, x1, ty, 1.08f, 0); At(3, x1, z, q->h, x1, ty, 1.08f, 0);
    Done(q->x, q->top);
  }
}
#include "field_mouth.inc"
/* The ground's light: dark under things and beside them, on the side away from the sun. */
static void Shadows(const Relief *r, int n)
{
  const int W = r->w * 16, H = r->h * 16;
  memset(s_dot, 0, sizeof s_dot);                          /* from here on: how high something is above the ground */
  for (int i = 1; i <= n; i++) {
    const Run *q = &s_r[i];
    int a = (int)(q->back - q->base), b = q->foot;
    if (a < 0) a = 0;
    if (b > H) b = H;
    const uint8_t h = (uint8_t)fminf(255, fmaxf(0, q->h - q->base));
    for (int y = a; y < b; y++) if (s_dot[y][q->x] < h) s_dot[y][q->x] = h;
  }
  static float down[REL_PW];
  memset(down, 0, sizeof down);
  for (int y = 0; y < H; y++) {
    float cast = 0;
    for (int x = 0; x < W; x++) {
      const float h = s_dot[y][x];
      cast = fmaxf(cast - 1.5f, fminf(h, 40));
      down[x] = fmaxf(down[x] - 5, fminf(h, 20));
      float l = 1 - fminf(cast / 18, 1) * .32f - fminf(down[x] / 20, 1) * .14f;
      if (h > 4) l = .5f;
#ifdef _WIN32
      /* Keep contact shadows, but the guessed silhouette can span a whole
       * tile of bright floor. Only attenuate the added shadow, not the art. */
      l = 1 - (1 - l) * .60f;
#endif
      g_relief_dots[y][x][0] = s_run[y][x] ? s_r[s_run[y][x]].mark : 0;
      g_relief_dots[y][x][1] = (uint8_t)(l * 255);
    }
    if (!(y & 15)) g_relief_rows[y >> 4] = 2166136261u;
    for (int x = 0; x < W; x += 2) { uint32_t v; memcpy(&v, g_relief_dots[y][x], 4); g_relief_rows[y >> 4] = (g_relief_rows[y >> 4] ^ v) * 16777619u; }
  }
}
void ReliefObjects(Relief *r, const RelIn *in)
{
  s_q = s_lost = 0;
  Raise(r, in);
  Under(r, in);
  const int n = Runs(r), w = r->w * 16;
  Things(n);
  Stand(r, n);
  if (r->rock) RockLand(r); else Land(r);
  Fronts(n, w);
  Sides(n, w);
  Mouths(r, in);
  Shadows(r, n);
  int count[REL_CW * REL_CH] = {0};
  for (int i = 0; i < s_q; i++) count[s_chunk[i]]++;
  r->start[0] = 0;
  for (int c = 0; c < REL_CW * REL_CH; c++) r->start[c + 1] = r->start[c] + count[c];
  free(r->v);
  r->v = malloc((size_t)(s_q ? s_q : 1) * sizeof s_v[0]);
  r->quads = r->v ? s_q : 0; r->lost = s_lost;
  memset(count, 0, sizeof count);
  if (r->v) for (int i = 0; i < s_q; i++) memcpy(&r->v[(r->start[s_chunk[i]] + count[s_chunk[i]]++) * 4], s_v[i], sizeof s_v[i]);
}

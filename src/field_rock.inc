/* Caves, mountains: one skin over everything, as on the world map, so that
 * nothing tears. The floors lie, each quite level at its own height; stairs and
 * gaps in a cliff go from one to the other; the rock climbs from the floors'
 * edges, upright where it faces the viewer. */
#define GRID(X, Y) r->skin[Y][X]
enum { SKINW = REL_W * 2 + 1, SKINH = REL_H * 2 + 1 };
#define ROCK_UP 8.0f                 /* for half a tile: upright */
#define ROCK_SIDE 5.0f
#define ROCK_DOWN 7.0f
#define ROCK_MOST 52.0f

typedef struct { int16_t above, below; float rise, n, trust; } Step;
static uint16_t s_reg[REL_H][REL_W];                        /* which floor; 0: none, or stairs */
static uint8_t s_steps[REL_H][REL_W];
static uint8_t s_lift[REL_H][REL_W];                       /* floor with a thing on it, drawn over people: a bed */

static void RockFloors(const Relief *r, float level[REL_H * REL_W / 2])
{
  const int W = r->w, H = r->h;
  static uint8_t part[REL_H][REL_W];                       /* rock between two floors, one above the other */
  static uint16_t queue[REL_W * REL_H];
  static Step step[4096];
  static int area[REL_H * REL_W / 2];
  memset(part, 0, sizeof part); memset(s_steps, 0, sizeof s_steps); memset(s_reg, 0, sizeof s_reg);
  for (int x = 0; x < W; x++) for (int y = H - 1; y > 0; y--) {
    if (r->kind[y][x] != REL_FLOOR || r->kind[y - 1][x] != REL_SOLID) continue;
    int t = y - 1;
    while (t >= 0 && r->kind[t][x] == REL_SOLID) t--;
    if (t >= 0 && r->kind[t][x] == REL_FLOOR && y - t - 1 <= 10) for (int k = t + 1; k < y; k++) part[k][x] = 1;
  }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    if (r->kind[y][x] != REL_FLOOR) continue;
    if (r->stair[y][x]) { s_steps[y][x] = 1; continue; }
    int a = x, b = x;
    while (a > 0 && r->kind[y][a - 1] == REL_FLOOR && x - a < 5) a--;
    while (b < W - 1 && r->kind[y][b + 1] == REL_FLOOR && b - x < 5) b++;
    if (b - a > 3 || !a || b == W - 1) continue;
    if (r->kind[y][a - 1] == REL_SOLID && r->kind[y][b + 1] == REL_SOLID && (part[y][a - 1] || part[y][b + 1])) s_steps[y][x] = 1;
  }
  int n = 0, steps = 0;
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    if (r->kind[y][x] != REL_FLOOR || s_steps[y][x] || s_reg[y][x] || n >= REL_H * REL_W / 2 - 2) continue;
    int m = 0;
    s_reg[y][x] = (uint16_t)++n; level[n] = 0;
    queue[m++] = (uint16_t)(y * REL_W + x);
    for (int i = 0; i < m; i++) for (int k = 1; k < 9; k += 2) {
      const int X = queue[i] % REL_W + k % 3 - 1, Y = queue[i] / REL_W + k / 3 - 1;
      if (X < 0 || Y < 0 || X >= W || Y >= H || r->kind[Y][X] != REL_FLOOR || s_steps[Y][X] || s_reg[Y][X]) continue;
      s_reg[Y][X] = (uint16_t)n;
      queue[m++] = (uint16_t)(Y * REL_W + X);
    }
    area[n] = m;
  }
  for (int x = 0; x < W; x++) for (int y = H - 1; y > 0; y--) {
    if (!s_reg[y][x] || r->kind[y - 1][x] != REL_SOLID) continue;
    int t = y - 1;
    while (t >= 0 && r->kind[t][x] == REL_SOLID) t--;
    if (t < 0 || !s_reg[t][x] || s_reg[t][x] == s_reg[y][x] || y - t - 1 > 10) continue;
    const int a = s_reg[t][x], b = s_reg[y][x];
    const float rise = fminf((float)(y - t - 1) * 16, 32);
    int i = 0;
    while (i < steps && (step[i].above != a || step[i].below != b)) i++;
    if (i == steps) { if (steps == 4096) continue; step[steps++] = (Step){(int16_t)a, (int16_t)b, 0, 0, 1}; }
    step[i].rise += rise; step[i].n += 1;
  }
  for (int i = 0; i < steps; i++) step[i].rise /= step[i].n;
  static float sum[REL_H * REL_W / 2], w[REL_H * REL_W / 2];
  for (int round = 0; round < 5; round++) {
    for (int turn = 0; turn < 120; turn++) {
      for (int i = 1; i <= n; i++) { sum[i] = 0; w[i] = .05f + (float)area[i] * .002f; }
      for (int i = 0; i < steps; i++) {
        const float c = step[i].n * step[i].trust;
        sum[step[i].above] += c * (level[step[i].below] + step[i].rise); w[step[i].above] += c;
        sum[step[i].below] += c * (level[step[i].above] - step[i].rise); w[step[i].below] += c;
      }
      for (int i = 1; i <= n; i++) level[i] += (sum[i] / w[i] - level[i]) * .8f;
    }
    for (int i = 0; i < steps; i++) {
      const float off = fabsf(level[step[i].above] - level[step[i].below] - step[i].rise) / step[i].rise;
      step[i].trust = off < .35f ? 1 : off > .8f ? .03f : .3f;
    }
  }
  /* Side by side, floors are at much the same height: else the rock between them
   * is a sheer wall that the painting does not show. */
  static struct { int16_t a, b; float most; } side[4096];
  int sides = 0;
  for (int y = 0; y < H; y++) for (int x = 0, last = -1; x < W; x++) {
    if (r->kind[y][x] == REL_VOID || r->kind[y][x] == REL_FLAT) { last = -1; continue; }
    if (!s_reg[y][x]) continue;
    const int a = last < 0 ? 0 : s_reg[y][last], b = s_reg[y][x], d = x - last;
    last = x;
    if (!a || a == b || d > 8) continue;
    const float most = (float)d * 7;
    int i = 0;
    while (i < sides && !((side[i].a == a && side[i].b == b) || (side[i].a == b && side[i].b == a))) i++;
    if (i == sides) { if (sides == 4096) continue; side[sides].a = (int16_t)a; side[sides].b = (int16_t)b; side[sides++].most = most; }
    else if (most < side[i].most) side[i].most = most;
  }
  for (int turn = 0; turn < 200; turn++) {
    int moved = 0;
    for (int i = 0; i < sides; i++) {
      const float d = level[side[i].a] - level[side[i].b], over = fabsf(d) - side[i].most;
      if (over < .5f) continue;
      level[side[i].a] -= d > 0 ? over / 2 : -over / 2; level[side[i].b] += d > 0 ? over / 2 : -over / 2; moved = 1;
    }
    for (int i = 0; i < steps; i++) {
      const float over = level[step[i].above] - level[step[i].below] - step[i].rise;
      if (over > .5f) { level[step[i].above] -= over / 2; level[step[i].below] += over / 2; moved = 1; }
    }
    if (!moved) break;
  }
  /* No floor higher than the rock that leads up to it. */
  for (int turn = 0, moved = 1; turn < 64 && moved; turn++) {
    moved = 0;
    for (int i = 0; i < steps; i++) if (level[step[i].above] > level[step[i].below] + step[i].rise + .5f) { level[step[i].above] = level[step[i].below] + step[i].rise; moved = 1; }
  }
}
static void ReliefRock(Relief *r)
{
  const int W = r->w, H = r->h, GW = W * 2 + 1, GH = H * 2 + 1;
  static float level[REL_H * REL_W / 2], base[SKINH][SKINW], next[SKINH][SKINW], water[REL_H][REL_W];
  static uint8_t held[SKINH][SKINW];                       /* 1 floor, 2 stairs, 3 water; 0 rock */
  static uint8_t dark[SKINH][SKINW];                       /* nothing but the void around it */
  static uint8_t end[REL_H][REL_W];                        /* rock with nothing in front of it */
  #define KIND(X, Y) ((X) < 0 || (Y) < 0 || (X) >= W || (Y) >= H ? REL_VOID : r->kind[Y][X])
  RockFloors(r, level);
  /* small things stand on their own, cut out: a crate, a table */
  static uint8_t seen[REL_H][REL_W];
  static uint16_t queue[REL_W * REL_H];
  memset(seen, 0, sizeof seen); memset(r->stands, 0, sizeof r->stands);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    if (seen[y][x] || r->kind[y][x] != REL_SOLID) continue;
    int m = 0, over = 0, alone = 1;
    queue[m++] = (uint16_t)(y * REL_W + x); seen[y][x] = 1;
    for (int i = 0; i < m; i++) for (int k = 0; k < 9; k++) {
      const int qx = queue[i] % REL_W, qy = queue[i] / REL_W, X = qx + k % 3 - 1, Y = qy + k / 3 - 1;
      if (k == 4) { over += r->over[qy][qx]; continue; }
      if (X < 0 || Y < 0 || X >= W || Y >= H || r->kind[Y][X] == REL_VOID) { alone = 0; continue; }
      if (r->kind[Y][X] != REL_SOLID || seen[Y][X]) continue;
      seen[Y][X] = 1; queue[m++] = (uint16_t)(Y * REL_W + X);
    }
    (void)over;
    if (alone && m <= 12) for (int i = 0; i < m; i++) r->stands[queue[i] / REL_W][queue[i] % REL_W] = 1;
  }
  memset(seen, 0, sizeof seen); memset(s_lift, 0, sizeof s_lift);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    if (seen[y][x] || r->kind[y][x] != REL_FLOOR || r->over[y][x] < 5) continue;
    int m = 0, alone = 1;
    queue[m++] = (uint16_t)(y * REL_W + x); seen[y][x] = 1;
    for (int i = 0; i < m; i++) for (int k = 0; k < 9; k++) {
      const int X = queue[i] % REL_W + k % 3 - 1, Y = queue[i] / REL_W + k / 3 - 1, what = KIND(X, Y);
      if (what != REL_FLOOR) { if (!(k & 1)) continue; if (what != REL_SOLID || !r->stands[Y][X]) alone = 0; continue; }
      if (seen[Y][X] || r->over[Y][X] < 5) continue;
      seen[Y][X] = 1; queue[m++] = (uint16_t)(Y * REL_W + X);
    }
    if (alone && m <= 12) for (int i = 0; i < m; i++) s_lift[queue[i] / REL_W][queue[i] % REL_W] = 1;
  }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) water[y][x] = s_reg[y][x] ? level[s_reg[y][x]] : 0;
  Levels(r, water);
  for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) { held[y][x] = 0; GRID(x, y) = 1e6f; base[y][x] = 0; }
  #define LAY(what, h) for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) { \
      const int gx = x * 2 + i, gy = y * 2 + j; \
      if (held[gy][gx] != (what) || (h) < GRID(gx, gy)) GRID(gx, gy) = (h); \
      held[gy][gx] = (what); }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (r->kind[y][x] == REL_FLAT && water[y][x] < 1e8f) { LAY(3, water[y][x]) }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (s_steps[y][x]) { LAY(2, 0) }
  /* things stand on the floor beside them */
  for (int pass = 0; pass < 6; pass++) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (r->stands[y][x] && !s_reg[y][x])
    for (int k = 1; k < 9; k += 2) {
      const int X = x + (k == 3 ? -1 : k == 5), Y = y + (k == 7 ? 1 : k == 1 ? -1 : 0);
      if (X >= 0 && Y >= 0 && X < W && Y < H && s_reg[Y][X]) { s_reg[y][x] = s_reg[Y][X]; break; }
    }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (s_reg[y][x]) { LAY(1, level[s_reg[y][x]]) }
  /* stairs: from one floor to the next */
  for (int turn = 0; turn < 400; turn++) for (int q = 0; q < GW * GH; q++) {
    const int k = turn & 1 ? GW * GH - 1 - q : q, x = k % GW, y = k / GW;
    if (held[y][x] != 2) continue;
    float sum = 0, n = 0;
    if (x && held[y][x - 1] % 3) { sum += GRID(x - 1, y); n++; }
    if (y && held[y - 1][x] % 3) { sum += GRID(x, y - 1); n++; }
    if (x < GW - 1 && held[y][x + 1] % 3) { sum += GRID(x + 1, y); n++; }
    if (y < GH - 1 && held[y + 1][x] % 3) { sum += GRID(x, y + 1); n++; }
    if (n) GRID(x, y) += (sum / n - GRID(x, y)) * 1.5f;
  }
  /* rock */
  for (int x = 0; x < W; x++) for (int y = H - 1, on = 0; y >= 0; y--) {
    const int k = r->kind[y][x];
    if (k == REL_FLOOR || k == REL_FLAT) on = 1; else if (k == REL_VOID) on = 0;
    end[y][x] = !on;
  }
  for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
    if (held[y][x]) base[y][x] = GRID(x, y);
    dark[y][x] = !held[y][x] && KIND((x - 1) >> 1, (y - 1) >> 1) == REL_VOID && KIND(x >> 1, (y - 1) >> 1) == REL_VOID && KIND((x - 1) >> 1, y >> 1) == REL_VOID && KIND(x >> 1, y >> 1) == REL_VOID;
  }
  for (int turn = 0, moved = 1; turn < 40 && moved; turn++) {
    moved = 0;
    for (int q = 0; q < GW * GH; q++) {
      const int k = turn & 1 ? GW * GH - 1 - q : q, x = k % GW, y = k / GW;
      if (held[y][x] || dark[y][x]) continue;
      /* the four tiles round the point: the way there leads through one of them */
      #define SOL(X, Y) (KIND(X, Y) == REL_SOLID)
      const int l = (x - 1) >> 1, m = x >> 1, u = (y - 1) >> 1, v = y >> 1;
      float best = GRID(x, y), from = base[y][x];
      #define COME(DX, DY, COST) if (x + (DX) >= 0 && x + (DX) < GW && y + (DY) >= 0 && y + (DY) < GH && !dark[y + (DY)][x + (DX)]) { \
          const float h = fminf(GRID(x + (DX), y + (DY)) + (COST), base[y + (DY)][x + (DX)] + ROCK_MOST); \
          if (h < best - .01f) { best = h; from = base[y + (DY)][x + (DX)]; } }
      COME(0, 1, SOL(l, v) || SOL(m, v) ? ROCK_UP : 0)
      COME(0, -1, SOL(l, u) || SOL(m, u) ? (end[u < 0 ? 0 : u][l < 0 ? 0 : l] && end[u < 0 ? 0 : u][m >= W ? W - 1 : m] ? 1 : ROCK_DOWN) : 0)
      COME(-1, 0, SOL(l, u) || SOL(l, v) ? ROCK_SIDE : 0)
      COME(1, 0, SOL(m, u) || SOL(m, v) ? ROCK_SIDE : 0)
      if (best < GRID(x, y)) { GRID(x, y) = best; base[y][x] = from; moved = 1; }
    }
  }
  for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) if (!dark[y][x] && GRID(x, y) > 1e5f) GRID(x, y) = 0;
  /* rounded, but no front leans over */
  for (int pass = 0; pass < 3; pass++) {
    for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
      next[y][x] = GRID(x, y);
      if (held[y][x] || !x || !y || x == GW - 1 || y == GH - 1) continue;
      if (dark[y][x]) continue;
      #define BY(X, Y) (dark[Y][X] ? GRID(x, y) : GRID(X, Y))
      next[y][x] = GRID(x, y) * .4f + (BY(x - 1, y) + BY(x + 1, y)) * .22f + (BY(x, y - 1) + BY(x, y + 1)) * .08f;
    }
    for (int y = 0; y < GH; y++) memcpy(r->skin[y], next[y], sizeof(float) * (size_t)GW);
  }
  for (int y = GH - 2; y >= 0; y--) for (int x = 0; x < GW; x++) if (!held[y][x] && !dark[y][x] && !dark[y + 1][x] && GRID(x, y) > GRID(x, y + 1) + 8) GRID(x, y) = GRID(x, y + 1) + 8;
  /* the void hangs between what there is; it has no look of its own */
  for (int y = 0; y < GH; y++) {
    float at = 0; int on = 0;
    for (int x = 0; x < GW; x++) { if (!dark[y][x]) { at = GRID(x, y); on = 1; } next[y][x] = on ? at : 0; }
    for (int x = GW - 1; x >= 0; x--) { if (!dark[y][x]) at = GRID(x, y); else GRID(x, y) = fminf(at, next[y][x]); }
  }
  for (int x = 0; x < GW; x++) { if (!held[0][x]) GRID(x, 0) = 0; if (!held[GH - 1][x]) GRID(x, GH - 1) = 0; }
  for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) if (dark[y][x] && (!x || !y || x == GW - 1 || y == GH - 1)) GRID(x, y) = 0;   /* the map may come round again */
  for (int turn = 0; turn < 12; turn++) for (int y = GH - 2; y > 0; y--) for (int x = 1; x < GW - 1; x++)
    if (dark[y][x]) GRID(x, y) = fminf((GRID(x - 1, y) + GRID(x + 1, y) + GRID(x, y - 1) + GRID(x, y + 1)) * .25f, GRID(x, y + 1) + 8);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
    r->hi[y][x] = GRID(x * 2 + 1, y * 2); r->lo[y][x] = GRID(x * 2 + 1, y * 2 + 2);
  }
  /* ── light: from the left, as on the world map ── */
  for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
    const float h = GRID(x, y), a = x ? GRID(x - 1, y) : h, b = x < GW - 1 ? GRID(x + 1, y) : h;
    float l = 1 + fmaxf(-.26f, fminf(.10f, (b - a) * .013f)), shade = 0;
    if (dark[y][x]) { r->gleam[y][x] = 1; continue; }
    for (int d = 1; d < 7 && x - d >= 0; d++) { const float up = GRID(x - d, y) - h - (float)d * 5; if (up > shade) shade = up; }
    l -= fminf(shade / 30, 1) * .24f;
    if (y) { const float up = GRID(x, y - 1) - h; if (held[y][x] && up > 5) l -= .10f; }
    r->gleam[y][x] = l;
  }
}
/* The skin, as quads: one for a tile that is level, else four. */
static void RockLand(const Relief *r)
{
  #define PUT(k, gx, gy) Corner(k, (float)(gx) * 8, (float)(gy) * 8, GRID(gx, gy), (float)(gx) * 8, r->gleam[gy][gx])
  for (int y = 0; y < r->h; y++) for (int x = 0; x < r->w; x++) {
    const int gx = x * 2, gy = y * 2;
    int flat = 1;
    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) flat &= fabsf(GRID(gx + i, gy + j) - GRID(gx, gy)) < .05f && fabsf(r->gleam[gy + j][gx + i] - r->gleam[gy][gx]) < .02f;
    const int s = flat ? 2 : 1;
    for (int j = 0; j < 2; j += s) for (int i = 0; i < 2; i += s) {
      PUT(0, gx + i, gy + j); PUT(1, gx + i, gy + j + s); PUT(2, gx + i + s, gy + j); PUT(3, gx + i + s, gy + j + s);
      Done(x * 16, y * 16);
    }
  }
}
float ReliefSkin(const Relief *r, float x, float y)
{
  const float gx = fmaxf(0, fminf(x / 8, (float)r->w * 2 - .01f)), gy = fmaxf(0, fminf(y / 8, (float)r->h * 2 - .01f));
  const int i = (int)gx, j = (int)gy;
  const float a = gx - (float)i, b = gy - (float)j;
  return (GRID(i, j) * (1 - a) + GRID(i + 1, j) * a) * (1 - b) + (GRID(i, j + 1) * (1 - a) + GRID(i + 1, j + 1) * a) * b;
}

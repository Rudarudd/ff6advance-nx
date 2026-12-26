/* Doors and the mouths of caves: painted flat on the wall. Their dots are left
 * out of it and shown again further back, at the end of a short way in, with
 * its two sides and its floor. Where they are, the game's own table of
 * entrances says; how far they reach, the paint: a mouth is darker than its rock. */
enum { HOLE = RUNS, HOLE_MARK = 253 };                     /* s_run: such a dot; its mark */
static uint8_t s_hole[REL_PH][REL_PW];                     /* how far back it goes; 0: no hole */

/* Rock: the tile one leaves by is part of the mouth, not of the floor before it. */
void ReliefMouths(Relief *r, const RelIn *in)
{
  if (!r->rock) return;
  for (int i = 0; i < in->doors; i++) {
    const int x = in->door[i][0], y = in->door[i][1];
    if (x >= r->w || y < 1 || y + 1 >= r->h || r->kind[y][x] != REL_FLOOR || r->kind[y + 1][x] != REL_FLOOR) continue;
    const int wood = in->prop[in->lay[0][y][x]] & 0x20;    /* a door that opens: the tile above is its upper half */
    if (r->kind[y - 1][x] != REL_SOLID && !wood) continue;
    r->kind[y][x] = REL_SOLID; r->stair[y][x] = 0;
    if (r->kind[y - 1][x] == REL_FLOOR) { r->kind[y - 1][x] = REL_SOLID; r->stair[y - 1][x] = 0; }
  }
}
static float Front(const Relief *r, int x, int row, int side)       /* the wall's height there; side: -1 the dot to the left */
{
  const int X = side ? x - 1 : x, Y = row ? row - 1 : 0, run = s_run[Y][X] ? s_run[Y][X] : row < r->h * 16 ? s_run[row][X] : 0;
  return run && run != HOLE ? Height(&s_r[run], row) : r->rock ? ReliefSkin(r, (float)x, (float)row) : Ground(r, X, row);
}
static int Grass(const RelIn *in, int x, int y)
{
  int near;
  const uint32_t c = ReliefDot(in, x, y, &near);
  const int g = c >> 8 & 255;
  return g * 10 > (int)(c & 255) * 11 && g > (int)(c >> 16 & 255) + 20;
}
/* The ground before a mouth, to lay its floor with: a tile's column; 0: none near. */
static int Before(const Relief *r, const RelIn *in, int x, int y, int *row)
{
  for (int i = 0; i < in->doors; i++) {
    const int tx = in->door[i][0], ty = in->door[i][1] + 1;
    if (ty >= r->h || tx >= r->w || abs(tx * 16 + 8 - x) > 30 || y < ty * 16 - 24 || y > ty * 16 + 4 || r->kind[ty][tx] != REL_FLOOR) continue;
    *row = ty * 16;
    const int here = x >> 4;
    return r->kind[ty][here] == REL_FLOOR && s_green[ty][here] == s_green[ty][tx] ? here : tx;
  }
  return -1;
}
static int Dark(const Relief *r, const RelIn *in, int tx, int ty)   /* a mouth in the rock */
{
  enum { WIDE = 80, TALL = 72 };
  static float sum[TALL + 1][WIDE + 1];
  const int X = tx * 16 - 32, Y = ty * 16 + 18 - TALL;
  int near;
  if (X < 0 || Y < 0 || X + WIDE > r->w * 16 || Y + TALL > r->h * 16) return 0;
  memset(sum, 0, sizeof sum);
  for (int y = 0; y < TALL; y++) for (int x = 0; x < WIDE; x++) {
    const uint32_t c = ReliefDot(in, X + x, Y + y, &near);
    sum[y + 1][x + 1] = sum[y][x + 1] + sum[y + 1][x] - sum[y][x] + (float)((c & 255) + (c >> 8 & 255) + (c >> 16 & 255)) / 3;
  }
  const float most = sum[TALL][WIDE] / (WIDE * TALL) * .62f;
  #define DIM(x, y) (sum[(y) + 3][(x) + 3] - sum[(y) - 2][(x) + 3] - sum[(y) + 3][(x) - 2] + sum[(y) - 2][(x) - 2] < most * 25)
  /* From the foot up, one piece on every row, until it closes; its edges do not jump. */
  int from = -1, to = -1, l = 0, m = 0;
  for (int y = TALL - 5; y > 2; y--) {
    int a = from < 0 ? 40 : (l + m) / 2, b = a;
    if (from < 0) { if (y < TALL - 30) break; for (int d = 0; d < 9 && !DIM(a, y); d++) a = 40 + (d & 1 ? -d : d); b = a; }
    if (!DIM(a, y)) { if (from < 0) continue; break; }
    while (a > 3 && DIM(a - 1, y)) a--;
    while (b < WIDE - 4 && DIM(b + 1, y)) b++;
    if (from < 0) { if (b - a < 12 || b - a > 48) continue; from = y; l = a; m = b; }
    l = a < l ? l - 1 : a > l + 1 ? l + 2 : a; m = b > m ? m + 1 : b < m - 1 ? m - 2 : b;
    if (m - l < 7) break;
    if (from - y > 46) { to = from; break; }                /* it goes on: no mouth, a dark place */
    to = y;
    for (int x = l; x <= m; x++) s_hole[Y + y][X + x] = 20;
  }
  if (from - to >= 14) {
    /* Down to the grass, past the rim of earth: it goes on inside. */
    if (s_green[ty + 1][tx]) for (int x = X; x < X + WIDE; x++) if (s_hole[Y + from][x]) {
      int y = Y + from + 1;
      while (y < ty * 16 + 18 && !Grass(in, x, y)) y++;
      if (y < ty * 16 + 18) for (int k = Y + from + 1; k < y; k++) s_hole[k][x] = 20;
    }
    return 1;
  }
  if (from >= 0) for (int y = 0; y < TALL; y++) memset(&s_hole[Y + y][X], 0, WIDE);
  return 0;
}
static int Top(int x, int y, int D) { while (y && s_hole[y - 1][x] == D) y--; return y; }
static void Mouths(const Relief *r, const RelIn *in)
{
  const int W = r->w * 16, H = r->h * 16;
  memset(s_hole, 0, sizeof s_hole);
  int any = 0;
  for (int i = 0; i < in->doors; i++) {
    const int x = in->door[i][0], y = in->door[i][1];
    if (x >= r->w || y < 2 || y >= r->h) continue;
    const Run *q = NULL;
    int stands = 0;
    for (int k = 2; k < 14; k++) { const int j = s_run[y * 16 + 8][x * 16 + k]; if (j) { stands++; q = &s_r[j]; } }
    if (stands < 11) {
      if (!r->rock) continue;
      if (Dark(r, in, x, y)) { any = 1; continue; }
      /* a door of wood in the rock: as bright as it, but its tile is marked as a door */
      if (r->kind[y][x] != REL_SOLID || !(in->prop[in->lay[0][y][x]] & 0x20)) continue;
      for (int Y = y * 16 - 9; Y < y * 16 + 16; Y++) for (int X = x * 16; X < x * 16 + 16; X++) s_hole[Y][X] = 5;
      any = 1;
      continue;
    }
    /* on steps, it has them for a floor already */
    if (q->foot < y * 16 + 12 || q->foot > y * 16 + 20 || q->set > q->foot + 2 || q->up < 24) continue;
    if (s_dot[y * 16 + 20][x * 16 + 8] & UP) continue;
    for (int Y = y * 16 - 14; Y < y * 16 + 16; Y++) for (int X = x * 16; X < x * 16 + 16; X++) {
      const int j = s_run[Y][X];
      if (j && s_r[j].of == q->of && s_r[j].set == q->set && s_r[j].set - Y <= (int)s_r[j].up) s_hole[Y][X] = 6;
    }
    any = 1;
  }
  if (!any) return;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      const int D = s_hole[y][x];
      if (!D) continue;
      int e = x;
      while (e < W && s_hole[y][e] == D) e++;
      /* the end of the way in, and its sides: for rows that reach as far as each other */
      const int same = y && y % 8 && s_hole[y - 1][x] == D && (!x || s_hole[y - 1][x - 1] != D) && s_hole[y - 1][e - 1] == D && (e == W || s_hole[y - 1][e] != D);
      int gap = 0;
      if (same) for (int k = x; k < e && !gap; k++) gap = s_hole[y - 1][k] != D;
      if (!same || gap) {
        int b = y + 1;
        for (; b < H && b % 8; b++) {
          if ((x && s_hole[b][x - 1] == D) || (e < W && s_hole[b][e] == D)) break;
          int k = x;
          while (k < e && s_hole[b][k] == D) k++;
          if (k < e) break;
        }
        const float deep = D > 10 ? .2f : .86f;
        /* never further back than the lintel hides: the rock above it may lie */
        #define IN(X, Y) fmaxf(0, fminf((float)D, (float)((Y) - Top(X, y, D))))
        const float d0 = IN(x, y), d1 = IN(x, b), c0 = IN(e - 1, y), c1 = IN(e - 1, b);
        const float h0 = Front(r, x, y, 0), h1 = Front(r, x, b, 0), g0 = Front(r, e, y, -1), g1 = Front(r, e, b, -1);
        const float x0 = (float)x, x1 = (float)e, ya = (float)y, yb = (float)b;
        const float l = x0 - 1.5f, m = x1 + 1.5f;
        At(0, x0, ya + h0, h0, l, ya, .62f, 0); At(1, x0, yb + h1, h1, l, yb, .62f, 0);
        At(2, x0, ya + h0 - d0, h0, l, ya, deep * .6f, 0); At(3, x0, yb + h1 - d1, h1, l, yb, deep * .6f, 0);
        Done(x, y);
        At(0, x1, ya + g0, g0, m, ya, .8f, 0); At(1, x1, yb + g1, g1, m, yb, .8f, 0);
        At(2, x1, ya + g0 - c0, g0, m, ya, deep * .8f, 0); At(3, x1, yb + g1 - c1, g1, m, yb, deep * .8f, 0);
        Done(x, y);
      }
      /* the end of the way, from as high as it can be seen */
      for (int k = x, m; k < e; k = m) {
        const int top = Top(k, y, D);
        const int foot = y + 1 >= H || s_hole[y + 1][k] != D;
        for (m = k + 1; m < e && Top(m, y, D) == top && (y + 1 >= H || s_hole[y + 1][m] != D) == foot; m++) {}
        const int a = y / 8 * 8 > top + D - 2 ? y / 8 * 8 : top + D - 2;
        if ((!foot && y % 8 != 7) || a > y) continue;
        const float deep = D > 10 ? .2f : .86f, h0 = Front(r, k, a, 0), h1 = Front(r, k, y + 1, 0), g0 = Front(r, m, a, -1), g1 = Front(r, m, y + 1, -1), d = (float)D;
        At(0, (float)k, (float)a + h0 - d, h0, (float)k, (float)a, deep, 0); At(1, (float)k, (float)y + 1 + h1 - d, h1, (float)k, (float)y + 1, deep, 0);
        At(2, (float)m, (float)a + g0 - d, g0, (float)m, (float)a, deep, 0); At(3, (float)m, (float)y + 1 + g1 - d, g1, (float)m, (float)y + 1, deep, 0);
        Done(k, y);
      }
      /* its floor */
      for (int k = x; k < e; k++) if (y + 1 >= H || s_hole[y + 1][k] != D) {
        int m = k;
        const int back = Top(k, y, D) > y + 1 - D ? y + 1 - Top(k, y, D) : D;
        while (m < e && (y + 1 >= H || s_hole[y + 1][m] != D) && (Top(m, y, D) > y + 1 - D ? y + 1 - Top(m, y, D) : D) == back) m++;
        int row = 0;
        const int tile = D > 10 ? Before(r, in, k, y, &row) : -1;
        if (tile >= 0 && m > (k | 15) + 1) m = (k | 15) + 1;
        const float h = Front(r, k, y + 1, 0), g = Front(r, m, y + 1, -1), z = (float)y + 1, end = D > 10 ? .22f : .6f, near = D > 10 ? 1.0f : .8f;
        const float t1 = tile >= 0 ? (float)row + 15.5f : D > 10 ? z - 2.5f : fminf(z + 3.5f, (float)H - .5f), t0 = tile >= 0 ? t1 - (float)back * .75f : t1;
        const float u0 = tile >= 0 ? (float)(tile * 16 + (k & 15)) : (float)k, u1 = u0 + (float)(m - k);
        At(0, (float)k, z + h - (float)back, h, u0, t0, end, 0); At(1, (float)k, z + h, h, u0, t1, near, 0);
        At(2, (float)m, z + g - (float)back, g, u1, t0, end, 0); At(3, (float)m, z + g, g, u1, t1, near, 0);
        Done(k, y);
        k = m - 1;
      }
      x = e - 1;
    }
  }
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (s_hole[y][x]) s_run[y][x] = HOLE;
  s_r[HOLE].mark = HOLE_MARK;
}

/* Final Fantasy VI — battles as a stage with depth. Part of qol_voxel.c.
 *
 * The PPU draws the battle as always; a hook takes each finished line apart:
 *   BG2      the painted scenery: its lower part is laid down as the floor, the
 *            rest stands far behind it;
 *   OBJ      heroes and monsters, one upright picture each, on their own spot;
 *   BG1/BG3  spells, as light or paint over the scene; the message box;
 *   below    the menus, copied as they are.
 * Seen from the reference camera every pixel falls where the game drew it, so
 * cursors, numbers and spells still land on their targets. */

enum { BAT_W = 384, BAT_X = 64, BAT_H = 160, BAT_ROWS = 151, BAT_ACTORS = 10, BAT_LAYERS = 21,
       /* alpha of a pixel that hides what comes after it, adds, or mixes by halves */
       BAT_MASK = 1, BAT_ADD = 60, BAT_HALF = 160 };
/* box inclusive; feet line; mid: fits into a spell's drawing, so stands with it;
 * edge: the drawing is cut
 * where the old screen ended, right (1) or left (-1) */
typedef struct { int on, x0, y0, x1, y1, first, ground, cx, mid, edge; } BatPic;
static struct {
  uint32_t bg[224][256], fx[224][256], dim[224][256], ui[224][256];
  uint32_t far7[160][144];                                /* the turning plane past both sides, 72 dots each */
  uint8_t mode[224], menu[224], box[224];
  uint8_t px[BAT_LAYERS][BAT_H * BAT_W * 4];       /* 0-9 bodies, 10-20 what flies around them */
  BatPic pic[BAT_LAYERS];
  uint32_t hash;
  int lit, seen, horizon, scene, dims;                    /* dims: some spell takes light away */
  int veil;            /* the monsters are still fading in, as a layer, and touch this edge */
} s_cap;
static struct { int valid, box, menu, tick, last, shown, horizon, scene, dims, seven, rays; float glow[3], gx, gy, push[BAT_ACTORS]; uint8_t touch[6]; } s_bat;
static int s_bat_failed, s_bat_ready;
#ifdef _WIN32
static int s_stage_return, s_court, s_narshe_origin;
static unsigned s_stage_last;
static int BatCourtMatch(void);
#endif
static GLuint s_bat_prog[4], s_bat_bg, s_bat_fx, s_bat_dim, s_bat_ui, s_bat_px, s_bat_side;
enum { B_STAGE, B_SPRITE, B_FLAT, B_FINAL };

/* Where the floor of each painted scenery begins, by its tile map; 0 = it has
 * none (clouds, the last battle). An unknown one gets the usual line. */
static const struct { uint32_t hash; uint8_t line; int16_t back[2], floor[2], down; } kHorizon[] = {
#include "qol_battle_horizon.inc"
};

static int InBattle(void)
{
  return g_snes && g_ppu && Ram()[W_NMI_BANK] == 0xC1 && R16(W_NMI_BANK - 2) == 0x0BA7;
}

static void SpellObject(const Ppu *p, int x, int y, int attr, int size);
static void SpellReady(void);
/* ── taking the picture apart (on the raster's thread, per line) ────────── */
static void BatGrow(BatPic *p, int x, int y, int size)
{
  if (!p->on) { p->on = 1; p->x0 = p->y0 = 9999; p->x1 = p->y1 = -9999; }
  if (x < p->x0) p->x0 = x;
  if (y < p->y0) p->y0 = y;
  if (x + size - 1 > p->x1) p->x1 = x + size - 1;
  if (y + size - 1 > p->y1) p->y1 = y + size - 1;
}
static int BatAway(const BatPic *p, int cx, int cy)       /* distance from a point to the box */
{
  const int dx = cx < p->x0 ? p->x0 - cx : cx > p->x1 ? cx - p->x1 : 0;
  const int dy = cy < p->y0 ? p->y0 - cy : cy > p->y1 ? cy - p->y1 : 0;
  return dx * dx + dy * dy;
}
/* Whose piece is it? A monster is laid out in a grid from its corner, one row
 * more than its height at times; its place may be a step ahead of the sprites. */
static int BatMonster(const uint8_t *r, int shown, int x, int y, int size)
{
  int best = 1 << 30, who = 99;
  for (int m = 0; m < 6; m++) {
    if (!(shown >> m & 1)) continue;
    const int dx = x - (int16_t)R16(0x80C3 + m * 2) + size / 2, dy = y - (int16_t)R16(0x80CF + m * 2) + size / 2;
    const int w = r[0x812F + m * 2] * 8, h = r[0x8130 + m * 2] * 8;
    if (dx < 0 || dy < 0) continue;
    const int col = dx / size * size, row = dy / size * size;
    if (col >= w || row >= h + size) continue;
    const int off = abs(dx - size / 2 - col) + abs(dy - size / 2 - row) + (row >= h ? 64 : 0);
    if (off < best) { best = off; who = 4 + m; }
  }
  return who;
}
/* Better than piece by piece, since monsters overlap: its pieces come in a row
 * in the list, each with the graphics that go with its place in the grid. */
static void BatMonsters(const Ppu *p, const uint8_t *r, int shown, const int *x, const int *y, const int *size, int *who)
{
  for (int i = 0, end; i < 128; i = end) {
    const int attr = p->oam[i * 2 + 1];
    who[i] = 99;
    end = i + 1;
    if (!(attr & 0x100) || y[i] >= BAT_ROWS || size[i] < 16) continue;
    int left = x[i], top = y[i];
    for (; end < 128 && y[end] < BAT_ROWS && size[end] == size[i]; end++) {
      const int a = p->oam[end * 2 + 1], across = (x[end] - x[i]) / 8, down = (y[end] - y[i]) / 8;
      if (((a ^ attr) & 0xCF00) || (a & 0xFF) != (((attr & 0xFF) + (attr & 0x4000 ? -across : across) + (attr & 0x8000 ? -down : down) * 16) & 0xFF)) break;
      if (x[end] == x[i] && y[end] == y[i]) break;
      if (x[end] < left) left = x[end];
      if (y[end] < top) top = y[end];
    }
    int best = 52, m = -1;           /* the corner; sliding in, the place runs up to 32 ahead */
    for (int k = 0; k < 6; k++) {
      const int off = abs(left - (int16_t)R16(0x80C3 + k * 2)) + abs(top - (int16_t)R16(0x80CF + k * 2)) * 4;
      if ((shown >> k & 1) && off < best) { best = off; m = k; }
    }
    for (int k = i; k < end; k++) who[k] = m >= 0 ? 4 + m : BatMonster(r, shown, x[k], y[k], size[k]);
  }
}
static void BatObjects(const Ppu *p)
{
  static const uint8_t sizes[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
  const uint8_t *r = Ram();
  int owner[128], x[128], y[128], size[128], who[128], last = -1;
  for (int k = 0; k < BAT_LAYERS; k++) {
    BatPic *q = &s_cap.pic[k];
    if (q->on)
      for (int j = q->y0 < 0 ? 0 : q->y0; j <= q->y1 && j < BAT_H; j++) memset(s_cap.px[k] + j * BAT_W * 4, 0, BAT_W * 4);
    memset(q, 0, sizeof *q);
    q->ground = -1;
  }
  if (!((p->screenEnabled[0] | p->screenEnabled[1]) & 0x10)) return;
  const int monsters = r[0x201E] & r[0x61AB], magitek = r[0x64BA];
  for (int i = 0; i < 128; i++) {
    const int a = p->oam[i * 2], hi = p->highOam[i >> 2] >> (i & 3) * 2;
    x[i] = (a & 255) - (hi & 1 ? 256 : 0);
    if (x[i] <= -BAT_X) x[i] += 512;                    /* past the right edge, then */
    y[i] = (a >> 8) > 0xE0 ? (a >> 8) - 256 : a >> 8;                  /* half above the screen */
    size[i] = sizes[PPU_objSize(p)][hi >> 1 & 1];
  }
  BatMonsters(p, r, monsters, x, y, size, who);
  for (int i = 0; i < 128; i++) {
    const int attr = p->oam[i * 2 + 1];
    owner[i] = -1;
    if (y[i] >= BAT_ROWS || y[i] + size[i] <= 0 || x[i] >= BAT_W - BAT_X) continue;
    owner[i] = 99;
    const int tile = attr & 0x1FF, cx = x[i] + size[i] / 2, cy = y[i] + size[i] / 2;
    if (tile < 0x10) owner[i] = tile >> 2;                             /* a hero */
    else if (tile == 0x2C && (attr >> 9 & 7) == 6) {                   /* the drawn shadow: his feet */
      owner[i] = -1;
      if (last < 0) continue;
      s_cap.pic[last].ground = y[i] + 8;
      s_cap.pic[last].cx = x[i] + 8;
      if (s_cap.horizon) continue;                     /* no floor to cast a real one on */
      owner[i] = last;
    } else if (magitek && last >= 0 && last < 4 && size[i] == 32 && tile == 0x10C + last * 0x40 && (attr >> 9 & 7) == 7 &&
               BatAway(&s_cap.pic[last], cx, cy) < 200) {
      owner[i] = last;                                 /* the armour he rides, among the monsters' tiles */
    } else if (tile & 0x100) {
      owner[i] = who[i];
    } else if (magitek && last >= 0 && last < 4 && BatAway(&s_cap.pic[last], cx, cy) < 200) owner[i] = last;
    if (owner[i] < BAT_ACTORS) {
      BatPic *q = &s_cap.pic[owner[i]];
      if (!q->on) q->first = i;
      BatGrow(q, x[i], y[i], size[i]);
      last = owner[i];
    }
  }
  /* The rest: pieces that touch are one thing, and go with whoever they are
   * next to; before a body in the list they are in front of it, after it,
   * behind. A large thing (an esper) stands by itself, mid-stage. */
  const BatPic body[BAT_ACTORS] = {s_cap.pic[0], s_cap.pic[1], s_cap.pic[2], s_cap.pic[3], s_cap.pic[4],
                                   s_cap.pic[5], s_cap.pic[6], s_cap.pic[7], s_cap.pic[8], s_cap.pic[9]};
  /* Two ways to be see-through: the last four palettes added to the scenery;
   * or low priority, behind the scenery, and the scenery added to them. With
   * no such sum, what is behind the scenery is not seen at all. */
  const int mix = p->cgadsub & 0x40 ? BAT_HALF : BAT_ADD, sum = (p->cgwsel & 2) && !(p->cgadsub & 0x80);
  const int blend = sum && (p->cgadsub & 0x10) && (p->screenEnabled[1] & 2) ? mix : 255;
  const int behind = !(p->screenEnabled[0] & 2) ? 255 : sum && (p->cgadsub & 2) && (p->screenEnabled[1] & 0x10) ? mix : BAT_MASK;
  int group[128], where[128];
  for (int i = 0; i < 128; i++) group[i] = where[i] = i;
  for (int pass = 1; pass;) {
    pass = 0;
    for (int i = 0; i < 128; i++) for (int j = 0; owner[i] == 99 && j < i; j++) {
      if (owner[j] != 99 || group[i] == group[j] || x[i] > x[j] + size[j] || x[j] > x[i] + size[i] ||
          y[i] > y[j] + size[j] || y[j] > y[i] + size[i]) continue;
      if (group[i] < group[j]) group[j] = group[i]; else group[i] = group[j];
      pass = 1;
    }
  }
  for (int g = 0; g < 128; g++) {
    BatPic all = {0};
    for (int i = g; i < 128; i++) if (owner[i] == 99 && group[i] == g) BatGrow(&all, x[i], y[i], size[i]);
    if (!all.on) continue;
    int best = 40 * 40, who = -1;
    for (int m = 0; m < BAT_ACTORS && all.x1 - all.x0 < 47; m++) {
      const int d = body[m].on ? BatAway(&body[m], (all.x0 + all.x1) / 2, (all.y0 + all.y1) / 2) : 1 << 30;
      if (d < best) { best = d; who = m; }
    }
    where[g] = who < 0 ? 20 : g > body[who].first && best == 0 ? who : 10 + who;
  }
  for (int i = 0; i < 128; i++) {
    if (owner[i] < 0) continue;
    const int k = owner[i] == 99 ? where[group[i]] : owner[i], attr = p->oam[i * 2 + 1];
    if (owner[i] == 99) { BatGrow(&s_cap.pic[k], x[i], y[i], size[i]); SpellObject(p, x[i], y[i], attr, size[i]); }
    ObjectFrom(p, s_cap.px[k], BAT_W, BAT_H, x[i] + BAT_X, y[i], attr, size[i],
               !(attr & 0x2000) ? behind : attr & 0x800 ? blend : 255);
  }
  int solid = 0;
  s_cap.veil = 0;
  for (int m = 0; m < 6; m++) {
    BatPic *q = &s_cap.pic[4 + m];
    const int left = (int16_t)R16(0x80C3 + m * 2), right = left + r[0x812F + m * 2] * 8 - 1;
    const int side = right >= 247 ? 1 : left <= 8 ? -1 : 0, at = (side > 0 ? right : left) + BAT_X;
    int cut = 0;
    for (int j = 0; q->on && side && at >= 0 && at < BAT_W && j < BAT_ROWS; j++) cut += s_cap.px[4 + m][(j * BAT_W + at) * 4 + 3] != 0;
    if (cut >= 10) q->edge = side;
    solid |= q->on;
    if (((r[0x201E] & r[0x61AB]) >> m & 1) && side) s_cap.veil = side;
  }
  if (solid) s_cap.veil = 0;
}
static void BatHash(const Ppu *p)
{
  uint32_t h = 2166136261u;
  const int at = PPU_bgTilemapAdr(p, 1);
  for (int i = 0; i < 32 * 18; i++) h = (h ^ (p->vram[(at + i) & 0x7FFF] & 0xC3FF)) * 16777619u;
  s_cap.hash = h;
  s_cap.horizon = 74;
  s_cap.scene = -1;
  for (size_t i = 0; i < sizeof kHorizon / sizeof *kHorizon; i++) if (kHorizon[i].hash == h) { s_cap.horizon = kHorizon[i].line; s_cap.scene = (int)i; }
}
static uint32_t BatRgb(uint32_t bgrx) { return (bgrx & 0xFF00FF00u) | (bgrx >> 16 & 255) | (bgrx & 255) << 16; }

static uint32_t BatColor(const Ppu *p, int px)
{
  const int c = p->cgram[px & 255];
  return p->brightnessMult[c & 31] | (uint32_t)p->brightnessMult[c >> 5 & 31] << 8 | (uint32_t)p->brightnessMult[c >> 10 & 31] << 16;
}
/* Odin, and a few attacks of enemies, take the whole screen for the console's
 * turning plane. It goes on past the sides as far as one likes. */
static void BatPlane(const Ppu *p, int line, uint32_t *side, uint32_t rest)
{
#define S13(v) (((int16_t)((v) << 3)) >> 3)
  const int cx = S13(p->m7matrix[4]), cy = S13(p->m7matrix[5]);
  int h = S13(p->m7matrix[6]) - cx, v = S13(p->m7matrix[7]) - cy;
#undef S13
  h = (h & 0x2000) ? (h | ~1023) : (h & 1023);
  v = (v & 0x2000) ? (v | ~1023) : (v & 1023);
  const int ry = p->m7sel & 2 ? 255 - line : line;
  const int x0 = (p->m7matrix[0] * h & ~63) + (p->m7matrix[1] * ry & ~63) + (p->m7matrix[1] * v & ~63) + cx * 256;
  const int y0 = (p->m7matrix[2] * h & ~63) + (p->m7matrix[3] * ry & ~63) + (p->m7matrix[3] * v & ~63) + cy * 256;
  for (int i = 0; i < 144; i++) {
    const int x = i < 72 ? i - 64 : i + 176, rx = p->m7sel & 1 ? 255 - x : x;
    const uint32_t px = (uint32_t)(x0 + p->m7matrix[0] * rx), py = (uint32_t)(y0 + p->m7matrix[2] * rx);
    const int out = (p->m7sel & 0x80) && (px | py) > 0x3FFFF;
    side[i] = rest;
    if (out && !(p->m7sel & 0x40)) continue;
    const int tile = out ? 0 : p->vram[(py >> 11 & 127) * 128 + (px >> 11 & 127)] & 255;
    const int dot = p->vram[tile * 64 + (py >> 8 & 7) * 8 + (px >> 8 & 7)] >> 8;
    if (dot) side[i] = BatColor(p, dot) | 0xFF000000u;
  }
}
static void BatLine(Ppu *p, int line)
{
  const int y = line - 1;
  if (y < 0 || y >= 224) return;
  uint32_t *full = s_cap.ui[y], *fx = s_cap.fx[y], tmp[256];
  uint16_t main_px[256], sub_px[256];
  const uint32_t *src = (const uint32_t *)(p->renderBuffer + y * p->renderPitch);
  int any = 0;
  const int math = p->cgadsub, adds = p->cgwsel & 2;
  s_cap.mode[y] = p->bgmode & 7;
  s_cap.menu[y] = y >= 100 && math == 0x82;
  s_cap.box[y] = (p->cgwsel & 2) && math == 0x81 && (p->fixedColor & 31) == (y - 8) / 2;
  for (int x = 0; x < 256; x++) full[x] = BatRgb(src[x]) | 0xFF000000u;
  if (y == 75) {
    BatHash(p);
    BatObjects(p);
    s_cap.lit = PPU_forcedBlank(p) ? 0 : PPU_brightness(p);
    s_cap.seen = 1;
  }
  if (y == 215) s_power.rest = (float)(SDL_GetPerformanceCounter() - s_power.t) * 1000 / (float)SDL_GetPerformanceFrequency();
  if (y >= BAT_ROWS) return;
  if (s_cap.mode[y] == 7) {
    PpuRedrawLineLayers(p, line, 0, 0, false, tmp);
    BatPlane(p, line, s_cap.far7[y], BatRgb(tmp[128]) | 0xFF000000u);
    PpuRedrawLineLayers(p, line, p->screenEnabled[0] & 1, 0, false, tmp);
    memset(s_cap.dim[y], 0, 1024);
    for (int x = 0; x < 256; x++) fx[x] = s_cap.bg[y][x] = BatRgb(tmp[x]) | 0xFF000000u;
    return;
  }
  memcpy(main_px, p->bgBuffers[0].data + kPpuLineBorder, sizeof main_px);
  memcpy(sub_px, p->bgBuffers[1].data + kPpuLineBorder, sizeof sub_px);
#define FX(v) (((v) >> 8 & 15) == 0 || ((v) >> 8 & 15) == 2)
  for (int x = 0; x < 256; x++) any |= FX(main_px[x]) || (adds && (sub_px[x] & 255) && FX(sub_px[x]));
  memset(fx, 0, 1024);
  memset(s_cap.dim[y], 0, 1024);
  for (int x = 0; any && x < 256; x++) {
    const int layer = main_px[x] >> 8 & 15, sub = adds && (sub_px[x] & 255);
    const int own = FX(main_px[x]), mixed = sub && (math >> layer & 1);
    if (!own && !(mixed && FX(sub_px[x]))) continue;
    const uint32_t c = BatColor(p, own ? main_px[x] : sub_px[x]);      /* what the spell brings */
    /* Paint, unless the scenery takes part in the sum. */
    if (!mixed || (own && (!(p->screenEnabled[1] & 2) || ((c ^ full[x]) & 0xFFFFFF) == 0))) fx[x] = full[x];
    else {
      if (math & 0x80) { s_cap.dim[y][x] = c; s_cap.dims = 1; }        /* shade */
      else fx[x] = math & 0x40 ? c >> 1 & 0x7F7F7F : c;                 /* light */
      if (math & 0x40) fx[x] |= 0x80000000u;                           /* half of each */
    }
  }
#undef FX
  PpuRedrawLineLayers(p, line, (p->screenEnabled[0] | p->screenEnabled[1]) & 2, 0, false, tmp);
  for (int x = 0; x < 256; x++) s_cap.bg[y][x] = BatRgb(tmp[x]) | 0xFF000000u;
  /* Some attacks blacken the outermost columns, once hidden by the tube's edge. */
  uint32_t *bg = s_cap.bg[y], out = 0;
  for (int x = 0; x < 8; x++) out |= bg[x] | bg[255 - x];
  if (!(out & 0xFFFFFF) && ((bg[8] | bg[247]) & 0xFFFFFF)) for (int x = 0; x < 8; x++) { bg[x] = bg[15 - x]; bg[255 - x] = bg[240 + x]; }
}

/* After each game frame. Returns 1 while in battle. */
static int BattleFrame(void)
{
  const int in = s_bat_on && !s_bat_failed && SnesOpenGLScene && QolVoxelAvailable() && InBattle();
  PpuLineLayersHook = in ? BatLine : NULL;
  PpuLineWantedHook = NULL;
#ifdef _WIN32
  if (in) { s_stage_last = s_frame; s_stage_return = 1; }
  else s_court = 0;
#endif
  if (in) s_bat.tick++;
  else s_cap.seen = s_bat.valid = s_bat.tick = s_bat.shown = 0;
  for (int k = 0; k < BAT_ACTORS; k++)                 /* what the old screen's edge cut goes to the new one */
    s_bat.push[k] = s_cap.pic[k].edge ? s_cap.pic[k].edge : fabsf(s_bat.push[k]) > .02f ? s_bat.push[k] * .85f : 0;
  if (s_bat.valid && s_cap.lit) s_bat.shown++;                /* the camera waits for the curtain */
  return in;
}
/* Before showing: the raster may finish the picture only after BattleFrame. */
static int BattleReady(void)
{
  if (!s_bat.tick || !s_cap.seen) return s_bat.valid && s_bat.tick - s_bat.last < 8;
  s_bat.last = s_bat.tick;
  s_cap.seen = 0;
  s_bat.valid = 0;
  s_bat.dims = s_cap.dims;
  s_cap.dims = 0;
  s_bat.seven = 0;
  for (int y = 8; y < BAT_ROWS; y++) s_bat.seven += s_cap.mode[y] == 7;
  if (s_bat.seven && s_bat.seven < BAT_ROWS - 8) return 0;
  for (int y = 8; y < BAT_ROWS && !s_bat.seven; y++) if (s_cap.mode[y] != 1) return 0;   /* something else: leave it */
  s_bat.menu = BAT_ROWS;
  for (int y = 100; y < 200; y++) if (s_cap.menu[y]) { s_bat.menu = y; break; }
  s_bat.box = 1;
  for (int y = 8; y < 40; y++) s_bat.box &= s_cap.box[y];
  for (int y = 0; y < s_bat.menu; y++) {                   /* what stays flat: the box and the menus */
    const int box = s_bat.box && y >= 8 && y < 40;
    for (int x = 0; x < 256; x++) {
      const uint32_t v = y < BAT_ROWS ? s_cap.fx[y][x] : 0;
      s_cap.ui[y][x] = box && v >> 24 == 255 ? v : 0;
      if (box) s_cap.fx[y][x] = s_cap.dim[y][x] = 0;
    }
  }
  int foot = 223;                                          /* no black strip under the menus */
  for (int any = 0; foot > s_bat.menu; foot--) {
    for (int x = 8; x < 248; x++) any |= (s_cap.ui[foot][x] & 0xFFFFFF) != 0;
    if (any) break;
  }
  for (int y = s_bat.menu; y < 224; y++) {
    int hand = 0;                                          /* the cursor may reach out to the left */
    while (hand < 8 && !(s_cap.ui[y][hand] & 0xFFFFFF)) hand++;
    for (int x = 0; x < 256; x++) if (x < hand || x > 247 || y > foot) s_cap.ui[y][x] = 0;
  }
  float sum[3] = {0}, w = 0, sx = 0, sy = 0;               /* the light a spell throws around */
  for (int y = 0; y < BAT_ROWS && !s_bat.seven; y += 2) for (int x = 0; x < 256; x += 2) {
    const uint32_t c = s_cap.fx[y][x];
    const float l = (float)((c & 255) + (c >> 8 & 255) + (c >> 16 & 255));
    if (l < 1) continue;
    for (int k = 0; k < 3; k++) sum[k] += (c >> k * 8 & 255) / 255.0f;
    w += l; sx += l * x; sy += l * y;
  }
  for (int k = 0; k < 3; k++) {
    float g = sum[k] / 1600;
    if (g > .7f) g = .7f;
    s_bat.glow[k] += (g - s_bat.glow[k]) * .25f;
  }
  if (w > 0) { s_bat.gx += (sx / w - s_bat.gx) * .3f; s_bat.gy += (sy / w - s_bat.gy) * .3f; }
  s_bat.horizon = s_cap.horizon;
  s_bat.scene = s_cap.scene;
#ifdef _WIN32
  if (!s_court && s_narshe_origin && BatCourtMatch()) {
    s_court = 1;
    fprintf(stderr,"[narshe] courtyard stage %08x, floor %d\n",(unsigned)s_cap.hash,s_bat.horizon);
  }
#endif
  /* Feet: the lowest drawn row, unless the game says where the shadow lies. */
  for (int k = 0; k < BAT_ACTORS; k++) {
    BatPic *q = &s_cap.pic[k];
    if (!q->on) continue;
    if (q->ground < 0) {
      int j = q->y1 < BAT_H ? q->y1 : BAT_H - 1, hit = 0;
      for (; j > q->y0 && j >= 0; j--) {
        for (int x = 0; x < BAT_W; x++) hit |= s_cap.px[k][(j * BAT_W + x) * 4 + 3] >= BAT_ADD;
        if (hit) break;
      }
      q->ground = j + 1;
      q->cx = (q->x0 + q->x1 + 1) / 2;
    }
  }
  for (int a = 0; a < 6; a++) for (int b = 0; b < 6; b++) {        /* drawings that overlap */
    const BatPic *q = &s_cap.pic[4 + a], *o = &s_cap.pic[4 + b];
    int n = 0;
    if (a != b && q->on && o->on)
      for (int y = q->y0 > o->y0 ? q->y0 : o->y0; y <= q->y1 && y <= o->y1 && y < BAT_ROWS; y++)
        for (int x = q->x0 > o->x0 ? q->x0 : o->x0; y >= 0 && x <= q->x1 && x <= o->x1; x++) {
          const int at = (y * BAT_W + x + BAT_X) * 4 + 3;
          n += x > -BAT_X && x < BAT_W - BAT_X && s_cap.px[4 + a][at] && s_cap.px[4 + b][at];
        }
    /* near feet only: one that merely stands behind another stays there */
    s_bat.touch[a] = (uint8_t)((s_bat.touch[a] & ~(1 << b)) | (n > 24 && abs(q->ground - o->ground) < 28) << b);
  }
  for (int k = BAT_ACTORS; k < BAT_LAYERS; k++) {
    BatPic *q = &s_cap.pic[k];
    int n = 0;
    for (int y = q->y0 < 0 ? 0 : q->y0; q->on && y <= q->y1 && y < BAT_ROWS; y++)
      for (int x = q->x0 < 0 ? 0 : q->x0; x <= q->x1 && x < 256; x++) n += (s_cap.fx[y][x] | s_cap.dim[y][x]) != 0;
    q->mid = k == 20 || (q->on && n * 5 > (q->x1 - q->x0 + 1) * (q->y1 - q->y0 + 1));
  }
  SpellReady();
  s_bat.valid = 1;
  return 1;
}

/* ── the stage ──────────────────────────────────────────────────────────── */
/* World units are screen pixels at row BY; depth from the reference camera
 * follows from the row: DIST * EYE / (row - VAN). */
#define BAT_DIST 420.0f
#define BAT_ROW 124.0f
#define BAT_EYE 144.0f
#define BAT_VAN (BAT_ROW - BAT_EYE)
static float BatDepth(float row) { return BAT_DIST * BAT_EYE / (row - BAT_VAN); }

#define BAT_TEX TEXT( \
  uniform vec3 uGlow; uniform vec2 uGlowAt; uniform sampler2D uT; uniform sampler2D uSpell; uniform float uDark; \
  vec3 spell(vec2 p, float floor_) { return texture(uSpell, vec2(p.x / 256., (clamp(p.y / 160., .03, .97) + floor_) * .5)).rgb; } \
  vec4 crisp(sampler2D t, vec2 p) { \
    vec2 s = vec2(textureSize(t, 0)); vec2 i = floor(p - .5) + .5; vec2 f = p - i; vec2 w = max(fwidth(p), vec2(1e-3)); \
    f = clamp((f - .5) / w + .5, 0., 1.); return texture(t, (i + f) / s); } \
  vec3 glow(vec2 p) { vec2 d = (p - uGlowAt) / vec2(150., 95.); return uGlow / (1. + dot(d, d) * 2.5); })
#define GLSL_BAT(...) "#version 330 core\n" BAT_TEX "\n" #__VA_ARGS__
static const char kStageV[] = GLSL(
  uniform mat4 uVP; uniform vec4 uA; uniform vec4 uB; uniform vec3 uRef; out vec3 w;
  void main() {
    vec2 q = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    if (uA.w > 0.) {
      vec2 uv = mix(uA.xy,uB.xy,q);
      vec2 z = mix(uA.zw,uB.zw,q.y);
      float d = mix(z.x,z.y,q.x);
      w = vec3((uv.x-128.)*d/uRef.x,uRef.y-(uv.y-uRef.z)*d/uRef.x,uRef.x-d);
    } else w = vec3(mix(uA.x, uB.x, q.x), mix(uA.y, uB.y, q.y), mix(uA.z, uB.z, q.y));
    gl_Position = uVP * vec4(w, 1.); });
/* Past the old screen the painting goes on with a piece of itself that joins well
 * (uSide: how far back, left, right and below), not with its mirror image: axes
 * of symmetry show at once. */
static const char kStageF[] = GLSL_BAT(
  in vec3 w; out vec4 o; uniform vec3 uRef; uniform vec3 uEdge; uniform vec3 uSide; uniform float uLit; uniform float uPale; uniform mat4 uSM; uniform sampler2DShadow uShadow;
  vec3 pick(vec2 p, vec2 e) {
    vec2 i = floor(p - .5) + .5; return texture(uT, (i + clamp((p - i - .5) / e + .5, 0., 1.)) / vec2(256., 224.)).rgb; }
  vec3 along(vec2 p, vec2 e) {
    float x = p.x; float k = 1.;
    if (x < 0.) {
      if (uSide.x > 1.5) x = mod(x, uSide.x); else { x = -x; if (uSide.x < .5) k = pow(max(1. - x / 34., 0.), 1.5); } }
    else if (x > 256.) {
      if (uSide.y > 1.5) x = 256. - uSide.y + mod(x - 256., uSide.y); else { x = 512. - x; if (uSide.y < .5) k = pow(max(1. - (256. - x) / 34., 0.), 1.5); } }
    x = clamp(x, .5, 255.5);
    vec3 c = pick(vec2(x, p.y), e) * k;
    if (p.x >= 0. && p.x < 8. && uSide.x > 1.5 && uSide.x < 249.) c = mix(pick(vec2(x + uSide.x, p.y), e), c, p.x / 8.);
    if (p.x <= 256. && p.x > 248. && uSide.y > 1.5 && uSide.y < 249.) c = mix(pick(vec2(x - uSide.y, p.y), e), c, (256. - p.x) / 8.);
    return c; }
  void main() {
    float d = uRef.x - w.z; vec2 p = vec2(128. + w.x * uRef.x / d, uRef.z + uRef.x * (uRef.y - w.y) / d); vec2 at = p;
    if (uEdge.x < .5 && uEdge.y < 146.5) p.y = uEdge.y - (uEdge.y - p.y) * .85;
    vec2 e = max(fwidth(p), vec2(1e-3));
    if (p.y < 4.5) p.y = 9. - p.y;
    float lo = uEdge.x > .5 ? uEdge.y + .5 : 4.5; float hi = uEdge.x > .5 ? 146. : min(uEdge.y - .5, 146.);
    vec3 c;
    if (hi < 145. || p.y <= 146.) {
      p.y = clamp(p.y, lo, hi); c = along(p, e);
      if (hi > 145. && uSide.z > 1.5 && p.y > 140.) c = mix(along(vec2(p.x, max(p.y - uSide.z, lo)), e), c, (146. - p.y) / 6.);
    } else if (uSide.z > 1.5) c = along(vec2(p.x, max(146. - uSide.z + mod(p.y - 146., uSide.z), lo)), e);
    else c = along(vec2(p.x, max(292. - p.y, lo)), e) * (uSide.z > .5 ? 1. : max(1. - (p.y - 146.) / 26., 0.));
    if (uEdge.z > 0.) c *= mix(uEdge.z,1.,uPale);
    if (hi > 145.) c *= mix(1., .4, smoothstep(140., 210., at.y));
    if (uEdge.x > .5) {
      vec3 s = (uSM * vec4(w, 1.)).xyz * .5 + .5; float a = 0.;
      if (SMALL_GPU) { for (int i = 0; i < 4; i++) a += texture(uShadow, vec3(s.xy + (vec2(i & 1, i >> 1) * 2. - 1.) / 1024., s.z - .002)) * 6.25; }
      else for (int i = -2; i < 3; i++) for (int j = -2; j < 3; j++) a += texture(uShadow, vec3(s.xy + vec2(i, j) / 1500., s.z - .002));
      c *= mix(mix(.42, 1., uPale), 1., a / 25.);
      c *= mix(.86, 1.04, smoothstep(uEdge.y, uEdge.y + 40., at.y));
    }
    vec3 g = uEdge.x > .5 ? spell(at, 1.) * 1.15 * (1. - smoothstep(150., 205., at.y)) : spell(at, 0.) * .55;
    c *= 1. - uDark; g += glow(at);
    o = vec4(c * (1. + g * 1.6) + g * uLit * .10, 1.); });
/* A picture standing on the stage: box uBox of its layer, feet at uPos. */
static const char kStandV[] = GLSL(
  uniform mat4 uVP; uniform vec3 uPos; uniform vec3 uR; uniform vec4 uBox; uniform vec3 uFoot; out vec2 v;
  void main() {
    vec2 q = vec2(gl_VertexID & 1, gl_VertexID >> 1); v = mix(uBox.xy, uBox.zw, q);
    gl_Position = uVP * vec4(uPos + uR * ((v.x - uFoot.x) * uFoot.z) + vec3(0., (uFoot.y - v.y) * uFoot.z, 0.), 1.); });
static const char kStandF[] = "#version 330 core\n" BAT_TEX "\n" TEXT(
  in vec2 v; out vec4 o; uniform sampler2DArray uA; uniform float uLayer; uniform float uLit; uniform float uCast; uniform float uOwn;
  void main() {
    vec4 c = texelFetch(uA, ivec3(ivec2(floor(v)), int(uLayer)), 0); if (c.a < .1) discard;
    if (uCast > .5) { if (c.a < .9) discard; o = vec4(1.); return; }
    vec3 g = glow(vec2(v.x - 64., v.y));
    vec2 p = vec2(v.x - 64., v.y); vec3 near = spell(p, 0.);
    /* Its edge towards the light catches most of it. */
    vec3 l = spell(p - vec2(16., 0.), 0.); vec3 r = spell(p + vec2(16., 0.), 0.); vec3 t = spell(p - vec2(0., 20.), 0.);
    float la = texelFetch(uA, ivec3(ivec2(floor(v)) - ivec2(1, 0), int(uLayer)), 0).a;
    float ra = texelFetch(uA, ivec3(ivec2(floor(v)) + ivec2(1, 0), int(uLayer)), 0).a;
    float ta = texelFetch(uA, ivec3(ivec2(floor(v)) - ivec2(0, 1), int(uLayer)), 0).a;
    vec3 rim = l * step(la, .1) * step(r.r + r.g + r.b, l.r + l.g + l.b) + r * step(ra, .1) * step(l.r + l.g + l.b, r.r + r.g + r.b) + t * step(ta, .1) * .8;
    g += near * .8; float dark = uOwn > .5 ? 1. : 1. - uDark * .55;
    if (uOwn > .5) { rim = vec3(0.); g *= .3; }
    o = vec4(c.rgb * uLit * dark * (1. + g * .8) + (g * .06 + rim * .55) * uLit, 1.);
    if (c.a < .5) o.a = 0.;
    else if (c.a < .9) { o.rgb *= .5; o.a = .5; } });
static const char kSheetV[] = GLSL(                              /* flat, or a sheet in the scene */
  uniform mat4 uVP; uniform vec4 uBox; uniform vec4 uUV; out vec2 v;
  void main() { vec2 q = vec2(gl_VertexID & 1, gl_VertexID >> 1); v = mix(uUV.xy, uUV.zw, q);
    gl_Position = uVP * vec4(mix(uBox.xy, uBox.zw, q), 0., 1.); });
static const char kSheetF[] = GLSL_BAT(
  in vec2 v; out vec4 o; uniform float uWide; uniform float uHalo; uniform float uLow; uniform sampler2D uSide; uniform float uRow; uniform float uAll; uniform vec4 uDome; uniform float uDown;
  void main() {
    if (uWide < -1.5) { o = vec4(texture(uT, v).rgb * uHalo, 0.); return; }
    vec2 p = v; float k = 1.; float side = 0.;
    if (uWide >= 0.) {
      float out1 = max(8. - p.x, p.x - 248.);
      if (out1 > 0.) { side = uWide; if (uWide < .5) k = 0.; }
      p.x = side < .5 ? clamp(p.x, 8.5, 247.5) : clamp(p.x, -63.5, 319.5);
      if (p.y > 146.) { k *= 1. - smoothstep(146., uLow, p.y); p.y = 292. - p.y; }
    }
    if (side > .5 || uAll > .5) o = crisp(uSide, p + vec2(64., uRow)); else o = crisp(uT, p);
    if (uWide >= 0. && uDome.z > 0.) {                     /* a ball: lit from above, bright where one looks along it */
      vec2 b = (v - uDome.xy) / vec2(uDome.z, v.y < uDome.y ? uDome.w : uDown); float d = min(dot(b, b), 1.); float a = min(dot(o, vec4(1.)) * 4., 1.);
      o.rgb *= 1.12 - .45 * smoothstep(-.7, 1., b.y) - .30 * d * (1. - d) * 2.;
      o.rgb += a * (pow(d, 5.) * vec3(.22, .50, .85) + (1. - smoothstep(0., .5, length(b - vec2(-.38, -.52)))) * vec3(.16, .24, .32));
    }
    o *= k; });
static const char kStageEndF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform sampler2D uB; uniform vec2 uHeat;
  void main() {
    /* Hot air. */
    vec2 h = v; if (uHeat.x > 0.) h.x += (sin(v.y * 70. - uHeat.y * 6.) + sin(v.y * 41. - uHeat.y * 9. + v.x * 9.)) * uHeat.x * .0011;
    vec3 c = texture(uT, h).rgb; vec3 b = texture(uB, v).rgb * .55; c = c + b * (1. - min(c, vec3(1.)) * .6);
    c = mix(vec3(dot(c, vec3(.3, .59, .11))), c, 1.06);
    vec2 q = v - .5; o = vec4(c * (1. - dot(q, q) * .45), 1.); });

static GLint BU(int p, const char *n) { return glGetUniformLocation(s_bat_prog[p], n); }
static void BatInit(void)
{
  static const char *const src[4][3] = {{kStageV, kStageF, "stage"}, {kStandV, kStandF, "stand"},
                                        {kSheetV, kSheetF, "sheet"}, {kFull, kStageEndF, "stage end"}};
  for (int i = 0; i < 4; i++) s_bat_prog[i] = Program(src[i][0], src[i][1], src[i][2]);
  s_bat_bg = Blank(256, 224, GL_LINEAR);
  s_bat_fx = Blank(256, 224, GL_LINEAR);
  s_bat_dim = Blank(256, 224, GL_LINEAR);
  s_bat_ui = Blank(256, 224, GL_LINEAR);
  s_bat_side = Blank(BAT_W, 320, GL_LINEAR);
  glGenTextures(1, &s_bat_px);
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_bat_px);
  void *zero = calloc(BAT_W * BAT_H * BAT_LAYERS, 4);
  if (!zero) s_failed = 1;
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, BAT_W, BAT_H, BAT_LAYERS, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
  free(zero);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  s_bat_ready = 1;
}
typedef struct { float pos[3], size; int body; } BatSpot;
#include "qol_battle_spell.inc"
static int SpellsOn(void) { return s_sp.on; }
static float SpellDark(void) { return s_sp.on ? s_sp.env * s_sp.dark * (1 - .5f * s_sp.flash) : 0; }
static void BatGlow(int prog)
{
  static const float none[3];
  glUniform3fv(BU(prog, "uGlow"), 1, SpellsOn() ? none : s_bat.glow);
  glUniform1f(BU(prog, "uDark"), SpellDark());
  Bind(5, s_sp_light); glUniform1i(BU(prog, "uSpell"), 5);
  glUniform2f(BU(prog, "uGlowAt"), s_bat.gx, s_bat.gy);
}
static int BatNear(const void *a, const void *b)
{
  const float d = ((const BatSpot *)a)->pos[2] - ((const BatSpot *)b)->pos[2];
  return d < 0 ? -1 : d > 0;
}
static void BatStand(int layer, const BatSpot *s, const Mat *vp, const float *right, int cast)
{
  static const BatPic centre = {.ground = (int)BAT_ROW, .cx = 128};
  static const BatSpot stage = {{0, 0, 0}, 1, 20};
  const BatPic *q = &s_cap.pic[layer], *f = q->mid ? &centre : &s_cap.pic[s->body];
  if (!q->on) return;
  if (q->mid) s = &stage;
  glUniformMatrix4fv(BU(B_SPRITE, "uVP"), 1, GL_FALSE, vp->m);
  glUniform3fv(BU(B_SPRITE, "uPos"), 1, s->pos);
  glUniform3fv(BU(B_SPRITE, "uR"), 1, right);
  glUniform4f(BU(B_SPRITE, "uBox"), (float)q->x0 + BAT_X, (float)q->y0, (float)q->x1 + 1 + BAT_X, (float)q->y1 + 1);
  glUniform3f(BU(B_SPRITE, "uFoot"), (float)f->cx + BAT_X, (float)f->ground, s->size);
  glUniform1f(BU(B_SPRITE, "uLayer"), (float)layer);
  glUniform1f(BU(B_SPRITE, "uCast"), (float)cast);
  glUniform1f(BU(B_SPRITE, "uOwn"), SpellsOn() && layer >= BAT_ACTORS);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void BatWall(const Mat *vp, float x0, float y0, float z0, float x1, float y1, float z1, int floor, int line)
{
  glUniformMatrix4fv(BU(B_STAGE, "uVP"), 1, GL_FALSE, vp->m);
  glUniform4f(BU(B_STAGE, "uA"), x0, y0, z0, 0);
  glUniform4f(BU(B_STAGE, "uB"), x1, y1, z1, 0);
  glUniform3f(BU(B_STAGE, "uEdge"), (float)floor, (float)line, 0);
  const int16_t *side = s_bat.scene < 0 ? NULL : floor ? kHorizon[s_bat.scene].floor : kHorizon[s_bat.scene].back;
  glUniform3f(BU(B_STAGE, "uSide"), side ? side[0] : 1, side ? side[1] : 1, s_bat.scene < 0 ? 1 : kHorizon[s_bat.scene].down);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

#ifdef _WIN32
/* The street battle has an opening through a dark shed at the right,
 * a second patch of sky to the left and a sunlit facade between them.
 * Sample only BG2, away from the figures, lettering and their shadows.
 * Compare ratios so a fade or a palette change need not move the set. */
static int BatPatch(int x, int y, int channel)
{
  int sum = 0;
  for (int j = y-2; j <= y+2; j++) for (int i = x-2; i <= x+2; i++)
    sum += (int)((s_cap.bg[j][i] >> (8*channel)) & 255);
  return sum;
}
static int BatCourtMatch(void)
{
  if (s_cap.lit < 5 || s_bat.seven || s_bat.horizon < 60 || s_bat.horizon > 80) return 0;
  int dark = BatPatch(181,37,2);
  return dark > 0 && BatPatch(161,23,2) < 2*dark && BatPatch(224,21,2) < 2*dark &&
         BatPatch(201,43,2) < 2*dark && BatPatch(214,42,2) > 2*dark &&
         BatPatch(227,42,2) > 2*dark && BatPatch(33,20,2) > 2*dark &&
         BatPatch(214,42,2)*3 > BatPatch(214,42,0)*4 && BatPatch(99,37,0) > 2*dark &&
         BatPatch(68,42,0) > 2*BatPatch(181,37,0);
}
/* Four corner depths in camera space. The stage shader back-projects
 * these screen coordinates onto the same rays as the original wall.
 * Returns, lintels and beveled edges therefore meet at shared vertices
 * while menus, fighters and targeting stay on their existing planes. */
static void BatPanel(float l, float t, float r, float b, float tl, float tr,
                     float bl, float br, float light)
{
  glUniform4f(BU(B_STAGE,"uA"),l,t,tl,tr);
  glUniform4f(BU(B_STAGE,"uB"),r,b,bl,br);
  glUniform3f(BU(B_STAGE,"uEdge"),0,(float)s_bat.horizon,light);
  glDrawArrays(GL_TRIANGLE_STRIP,0,4);
}
static void BatPier(float l, float t, float r, float b, float base, float rise, float light)
{
  const float f = base-rise, bevel = fminf(2,(r-l)*.20f);
  BatPanel(l,t,l+bevel,b,base,f,base,f,1.23f);
  BatPanel(l+bevel,t,r-bevel,b,f,f,f,f,light);
  BatPanel(r-bevel,t,r,b,f,base,f,base,.66f);
}
static void BatCourt(void)
{
  if (!s_court || s_bat.seven || s_bat.horizon < 60 || s_bat.horizon > 80) return;
  const uint8_t *keys = snesrecomp_sdl_get_keyboard_state();
  if (keys && keys[SDL_SCANCODE_G] && SDL_GetKeyboardFocus()) return;
  /* Keep even the closest post behind the furthest actor at row 84. */
  const float wall = BatDepth((float)s_bat.horizon), room = wall-BatDepth(84)-3;
  const float base = wall-1, depth = fminf(room*.70f,46);
  const float lip = base-depth;
  const int h = s_bat.horizon;
  /* Left snow rail, stepped shop fronts, and their vertical timbers. */
  BatPier(17,0,23,55,base,.70f*depth,1.10f);
  BatPier(28,55,61,68,base,.51f*depth,.86f);
  BatPanel(27,53,61,55,base,base,base-.51f*depth,base-.51f*depth,1.30f);
  BatPier(81,0,97,51,base,.19f*depth,.89f);
  BatPier(97,0,121,58,base,.47f*depth,1.10f);
  BatPier(121,0,145,65,base,.84f*depth,1.07f);
  /* Covered passage. Leave the snowy view through it at full distance. */
  BatPier(145,0,208,h,base,depth,.90f);
  BatPier(239,0,249,h,base,depth,1.15f);
  BatPanel(208,0,239,27,lip,lip,lip,lip,1.05f);
  BatPanel(208,27,239,30,lip,lip,base,base,.64f);
  BatPanel(208,60,239,h,base,base,lip,lip,.80f);
  /* Packing crates and the sill of the near shop project beyond the posts. */
  BatPier(157,56,176,h,lip-1,.24f*depth,1.24f);
  BatPanel(157,54,176,56,lip-1,lip-1,lip-1-.24f*depth,lip-1-.24f*depth,1.40f);
  BatPier(122,54,143,65,base-.85f*depth,.12f*depth,1.16f);
}
#endif

/* 0..1: how far a flash has whitened the figures themselves; their shadows go with them. */
static float BatPale(void)
{
  int n = 0, pale = 0;
  for (int k = 0; k < BAT_ACTORS; k++) {
    const BatPic *q = &s_cap.pic[k];
    for (int y = q->y0 < 0 ? 0 : q->y0; q->on && y <= q->y1 && y < BAT_ROWS; y += 3) for (int x = q->x0; x <= q->x1; x += 3) {
      const uint8_t *c = &s_cap.px[k][(y * BAT_W + x + BAT_X) * 4];
      if (x < -BAT_X || x >= BAT_W - BAT_X || c[3] < 230) continue;
      n++; pale += c[0] > 150 && c[1] > 150 && c[2] > 150;
    }
  }
  const float f = n ? ((float)pale / (float)n - .55f) / .3f : 0;
  return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* Past the old screen's sides a spell's drawing goes on: what it covers there
 * follows the outline it had on its way to the edge, and it is filled with a
 * piece of itself that joins well. Out: 64 columns more on either side. */
enum { SIDE_W = 384, SIDE_X = 64 };
static uint32_t s_side[320][SIDE_W];
/* An outline goes on as the circle through three of its points if it is closing,
 * else straight. shut: which way it closes, 1 down, -1 up. */
typedef struct { float at, slope, cx, cy, r; } BatLineOn;
static BatLineOn BatGoOn(const float *v, int seen, float at, float shut, int small)
{
  BatLineOn o = {.at = at};
  int free = 0;                                            /* up to where the screen itself cuts it */
  while (free < seen && (shut > 0 ? v[free] > 5 : v[free] < 145)) free++;
  if (free < 6) return o;
  const int w = free >= 48 ? 16 : free >= 24 ? 8 : (free - 1) / 2;
  float p[3];
  for (int i = 0; i < 3; i++) {                            /* a large one may be frayed: averaged */
    p[i] = v[i * w];
    if (!small) { p[i] = 0; for (int k = 0; k < w; k++) p[i] += v[(i * w + k < free ? i * w + k : free - 1)] / (float)w; }
  }
  const float a = p[1] - p[0], b = p[2] - p[1], f = (float)w;
  o.slope = -(a + b) / (2 * f);
  if (o.slope > 2.5f) o.slope = 2.5f;
  if (o.slope < -2.5f) o.slope = -2.5f;
  if (w < 8 || (b - a) * shut < (w == 16 ? .5f : 1)) return o;
  const float m1 = (p[0] + p[1]) * .5f, m2 = (p[1] + p[2]) * .5f;
  o.cy = (m1 * a - m2 * b - f * f) / (a - b);
  o.cx = (o.cy - m1) * a / f - f * .5f;
  const float r = sqrtf(o.cx * o.cx + (o.cy - p[0]) * (o.cy - p[0]));
  o.cy += at - p[0];
  if (r < 400) o.r = r;
  return o;
}
static float BatGone(const BatLineOn *o, float d, float shut)
{
  if (o->r <= 0) return o->at + o->slope * d;
  const float x = (d - o->cx) / o->r;
  return x < 1 ? o->cy - shut * o->r * sqrtf(1 - x * x) : shut * 1e4f;       /* closed */
}
static int BatEdge(int k, int dir, int whole, float *cap)
{
  static int kept[2][2];
  const int stripes = whole < 0, first = stripes ? 24 : 16, step = stripes ? 2 : 16;
  uint32_t (*o)[SIDE_W] = s_side + k * 160;
  const int edge = SIDE_X + (dir > 0 ? 247 : 8);
#define AT(y, d) o[y][edge - dir * (d)]                    /* d columns inwards */
  int runs = 0, rows = 0, top[72], end[72];
  for (int y = 4; y < 147; y++) {
    if (!AT(y, 0) && !AT(y, 1)) continue;
    top[runs] = y;
    while (y < 147 && (AT(y, 0) || AT(y, 1))) y++;
    end[runs] = y - 1;
    rows += y - top[runs];
    runs++;
  }
  if (!runs || g_ram[0x3410] == 0x54 || g_ram[0x3410] == 0x88) return 0;   /* lightning alone, a small disc: they just end */
  if (g_ram[0x3410] == 0x68 || g_ram[0x3410] == 0xE9) {    /* a slanted beam: along its slant */
    for (int y = 0; y < 160; y++) for (int d = 1; d <= 72; d++) {
      const int x = edge + dir * d, on = y + (int)((float)(dir * d) * 1.73f);
      if (x < 0 || x >= SIDE_W) break;
      const int from = on < 5 ? 5 : on > 145 ? 145 : on;
      o[y][x] = AT(from, 0) ? AT(from, 0) : AT(from, 1);
    }
    return 0;
  }
  /* Lines and drops over the whole height are just more of them; else many
   * runs are one thing with gaps in it. */
  const int rain = g_ram[0x3410] == 0xBE || g_ram[0x3410] == 0xA9 || g_ram[0x3410] == 0x39;
  const int many = rain || runs > 7 || rows < runs * 3, all_down = rain || (top[0] < 28 && end[runs - 1] > 118);
  if (many && !all_down && !whole) {
    int n = 0;
    for (int i = 1; i < runs; i++) {
      if (top[i] - end[n] <= 11) end[n] = end[i];
      else { n++; top[n] = top[i]; end[n] = end[i]; }
    }
    runs = n + 1;
  }
  /* How far back the piece is taken from. */
  int s = 0;
  float best = 1e9f, held = 1e9f;
  for (int from = many && all_down ? 48 : first; from <= 128; from += step) {
    int n = 0, off = 0;
    for (int y = 4; y < 147; y += 2) for (int d = 0; d < 8; d += 2) {
      const uint32_t p = AT(y, d), q = AT(y, d + from);
      if (!p && !q) continue;
      n++;
      if (!p || !q) { off += 160; continue; }
      off += abs((int)(p & 255) - (int)(q & 255)) + abs((int)(p >> 8 & 255) - (int)(q >> 8 & 255)) + abs((int)(p >> 16 & 255) - (int)(q >> 16 & 255));
    }
    const float bad = n ? (float)off / (float)n + (float)(128 - from) * (stripes ? .1f : .03125f) : 1e8f;
    if (bad < best) { best = bad; s = from; }
    if (from == kept[k][dir > 0]) held = bad;
  }
  if (held < best * 1.3f + 4) s = kept[k][dir > 0];        /* no jumping about */
  kept[k][dir > 0] = s;
#define PIECE(y, d) AT(y, s - 1 - ((d) - 1) % s)
  const int loose = whole != 1 && !cap && (stripes || (many && all_down));
  if (loose || whole == 1) {                                    /* lines, drops: just more of them; or no outline at all */
    for (int y = 0; y < 160; y++) for (int d = 1; d <= 72; d++) {
      const int x = edge + dir * d;
      if (x < 0 || x >= SIDE_W) break;
      /* Siren herself is drawn into her music: taken from beyond her */
      const uint32_t c = g_ram[0x3410] == 0x39 && dir < 0 ? AT(y, 128 - d) : PIECE(y, d);
      if (g_ram[0x3410] == 0xBE && ((c >> 8 & 255) > (c >> 16 & 255) || (c & 255) > 150)) continue;   /* its lightning strikes once */
      o[y][x] = c || loose ? c : AT(y, 0);
    }
    return loose;
  }
  for (int r = 0; r < runs; r++) {
    /* The outline on its way to the edge. */
    const float mid = (float)(top[r] + end[r]) * .5f, half = (float)(end[r] - top[r]) * .5f + .5f;
    float t[48], b[48];
    int seen = 0;
    for (int d = 0, lo = top[r], hi = end[r]; d < 48; d++) {
      int a = -1, e = -1;
      for (int y = lo - 5 < 4 ? 4 : lo - 5; y <= hi + 5 && y < 147; y++) if (AT(y, d) || (!d && AT(y, 1))) { if (a < 0) a = y; e = y; }
      if (a < 0) break;
      while (a > 4 && AT(a - 1, d)) a--;
      while (e < 146 && AT(e + 1, d)) e++;
      t[d] = (float)(lo = a); b[d] = (float)(hi = e);
      seen++;
    }
    BatLineOn o_top = {0}, o_end = {0};
    const int tiny = half < 30 && seen < 40;               /* a bubble, not a beam */
    if (seen > 8) {
      o_top = BatGoOn(t, seen, (float)top[r], 1, half < 30); o_end = BatGoOn(b, seen, (float)end[r], -1, half < 30);
      if (half < 30 && o_top.r == 0 && o_end.r == 0 && o_top.slope < o_end.slope) o_top.slope = o_end.slope = (o_top.slope + o_end.slope) * .5f;
    }
    /* closing too soon would look cut: rounded instead */
    const float soon = half * .3f;
    const int blunt = seen > 8 && half >= 6 && BatGone(&o_top, soon, 1) >= BatGone(&o_end, soon, -1), round = seen <= 8 || (many && !all_down && half < 30) || (tiny && (o_top.r == 0 || o_end.r == 0));
    const float deep = blunt && !round ? half * .7f : half;
    for (int d = 1; d <= 72; d++) {
      const int x = edge + dir * d;
      if (x < 0 || x >= SIDE_W) break;
      float a, e;
      if (cap) {
        const float w = (120 + (float)d) / cap[2], h = w < 1 ? cap[1] * sqrtf(1 - w * w) : -1;
        a = cap[0] - h; e = cap[0] + h;
      } else if (round || blunt) {                               /* a small thing, cut: round it off */
        const float h = (float)d < deep ? half * sqrtf(1 - (float)(d * d) / (deep * deep)) : -1;
        a = mid - h; e = mid + h;
      } else {
        a = top[r] <= 5 && o_top.slope <= .3f && o_top.r == 0 ? 0 : BatGone(&o_top, (float)d, 1);
        e = end[r] >= 145 && o_end.slope >= -.3f && o_end.r == 0 ? 159 : BatGone(&o_end, (float)d, -1);
        if (e == 159 && o_top.r > 0 && a < 159) {          /* a ball hidden below: it closes there too */
          const float in = (float)d / (o_top.r + o_top.cx), low = 2 * o_top.cy - a;
          if (low < 159) e += (low - 159) * in * in;
        }
      }
      if (e < a) break;
      for (int y = a < 0 ? 0 : (int)(a + .5f); y <= (int)(e + .5f) && y < 160; y++) {
        const int from = y < top[r] ? top[r] : y > end[r] ? end[r] : y;
        const uint32_t c = PIECE(y, d);
        o[y][x] = c ? c : AT(from, 0) ? AT(from, 0) : AT(from, 1);
      }
    }
  }
#undef PIECE
#undef AT
  return 0;
}
/* Whoever stands in such a spell is left out of it; for what goes on past the
 * sides those gaps are closed, or the figures would show again there. */
static int BatSides(int all, uint8_t body[160][256], float *cap)
{
  int loose = 0;
  uint8_t busy[162] = {0};                                 /* row y at y + 1 */
  for (int y = 0; y < 160; y++) busy[y + 1] = memchr(body[y], 1, 256) != NULL;
  for (int k = 0; k <= s_bat.dims; k++) {
    for (int y = 0; y < 160; y++) {
      const uint32_t *in = (k ? s_cap.dim : s_cap.fx)[y];
      uint32_t *o = s_side[k * 160 + y] + SIDE_X;
      memset(s_side[k * 160 + y], 0, sizeof s_side[0]);
      memcpy(o + 8, in + 8, 240 * 4);
      #define GAP(i) (NEAR(y, i) || (y > 0 && NEAR(y - 1, i)) || (y < 159 && NEAR(y + 1, i)) || (!in[i] && all == 1))
      #define NEAR(y, i) (body[y][i] | body[y][i - 1] | body[y][i + 1])
      if (all != 1 && !busy[y] && !busy[y + 1] && !busy[y + 2]) continue;      /* nobody near this row */
      for (int x = 8; x < 248; x++) if (GAP(x)) {
        int e = x;
        while (e < 248 && GAP(e)) e++;
        for (int i = x; i < e; i++) {                      /* from the side that has something to give */
          const int l = 2 * x - 2 - i, r = 2 * e + 1 - i;
          if (g_ram[0x3410] == 0x39) {                     /* thin lines of music: from the next bars, never drawn out */
            static const int8_t bars[] = {64, 96, 32, -64, -32, 48};
            o[i] = 0;
            for (int n = 0; n < 6; n++) {
              const int a = i + bars[n];
              if (a >= 84 && a < 247 && !(body[y][a - 1] | body[y][a] | body[y][a + 1])) { o[i] = in[a]; break; }   /* she stands before 84 */
            }
            continue;
          }
          if (g_ram[0x3410] == 0xA0 && y > 40 && (o - SIDE_W)[i]) { o[i] = (o - SIDE_W)[i]; continue; }  /* its bars stand upright */
          o[i] = l >= 8 && in[l] ? in[l] : r < 248 && in[r] ? in[r] : x > 9 ? in[x - 2] : e < 246 ? in[e + 1] : 0;
        }
        x = e;
      }
      #undef GAP
      #undef NEAR
    }
    if (s_bat.rays) {                                      /* rays from the middle have no piece that joins: drawn wider */
      for (int y = 0; y < 160; y++) {
        uint32_t row[256];
        memcpy(row, s_side[k * 160 + y] + SIDE_X, 1024);
        for (int x = 0; x < SIDE_W; x++) s_side[k * 160 + y][x] = row[8 + x * 240 / SIDE_W];
      }
      continue;
    }
    if (s_bat.seven) {
      for (int y = 0; y < 160; y++) {
        const int from = y < 8 ? 8 : y < BAT_ROWS ? y : BAT_ROWS - 1;
        memcpy(s_side[y], s_cap.far7[from], 72 * 4);
        memcpy(s_side[y] + 72, s_cap.fx[from] + 8, 240 * 4);
        memcpy(s_side[y] + 312, s_cap.far7[from] + 72, 72 * 4);
      }
      break;
    }
    loose |= BatEdge(k, -1, all, cap[3] > 0 ? cap : NULL);
    loose |= BatEdge(k, 1, all, cap[3] > 0 ? cap : NULL);
  }
  glBindTexture(GL_TEXTURE_2D, s_bat_side);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIDE_W, s_bat.dims ? 320 : 160, GL_RGBA, GL_UNSIGNED_BYTE, s_side);
  return loose;
}
/* A round window the screen cuts at both sides: {middle row, half height, half
 * width, 1} of the whole one. */
static void BatRound(float *cap)
{
  static const int at[3] = {8, 128, 247};
  int n[3] = {0}, top[3], end[3];
  for (int k = 0; k < 3; k++) {
    top[k] = 160; end[k] = 0;
    for (int y = 8; y < 146; y++) if (s_cap.fx[y][at[k]] | s_cap.dim[y][at[k]]) { n[k]++; if (y < top[k]) top[k] = y; end[k] = y + 1; }
  }
  if (n[0] < 12 || n[2] < 12 || abs(top[0] - top[2]) > 6 || abs(end[0] - end[2]) > 6) return;
  const float rows = (float)(end[0] - top[0] + end[2] - top[2]) * .25f, half = (float)(end[1] - top[1]) * .5f, r = rows / half;
  if (half < 20 || r > .97f) return;
  cap[0] = (float)(top[0] + end[0] + top[2] + end[2]) * .25f; cap[1] = half;
  cap[2] = 120 / sqrtf(1 - r * r); cap[3] = 1;
}

typedef struct { Mat vp; float wide, aside, cap[4], dome[4], down; int behind, loose; } BatSheets;
/* What the spells' layers show, and whether the figures stand before them: the
 * game leaves their shape out then, and drawn over figures that stand elsewhere
 * on the stage the gaps would show beside them. */
static void BatSheetPlan(BatSheets *b, float reach)
{
  static uint8_t body[160][256];
#define ON(y, x) ((s_cap.fx[y][x] | s_cap.dim[y][x]) != 0)
  int edge = 0, cut = 0, in = 0, clear = 0, any = 0;       /* does it fill the screen's sides? */
  for (int y = 8; y < 146; y++) edge += ON(y, 9) + ON(y, 246);
  b->wide = edge > 180 ? 2 : edge > 0 && !s_cap.veil ? 1 : 0;
  if (b->wide == 1 && edge > 60) BatRound(b->cap);
  for (int y = 0; s_cap.veil && y < 146; y++) cut += s_cap.fx[y][s_cap.veil > 0 ? 247 : 8] != 0;
  b->aside = cut >= 10 && !s_bat.seven ? s_cap.veil * reach : 0;
  if (b->wide == 0 && !s_bat.seven) return;
  memset(body, 0, sizeof body);
  for (int k = 0; k < BAT_LAYERS; k++) {
    const BatPic *q = &s_cap.pic[k];
    if (!q->on) continue;
    for (int y = q->y0 < 8 ? 8 : q->y0; y <= q->y1 && y < 146; y++) {
      const int l = q->x0 - 2, r = q->x1 + 2, all = k < BAT_ACTORS && l >= 8 && r < 248 && ON(y, l) && ON(y, r);
      for (int x = q->x0 < 8 ? 8 : q->x0; x <= q->x1 && x < 248; x++) {
        if (!s_cap.px[k][(y * BAT_W + x + BAT_X) * 4 + 3]) continue;
        body[y][x] = 1; any = 1;
        if (all) { in++; clear += !ON(y, x); }
      }
    }
  }
  int holes = 0;                                           /* it has gaps of its own */
  for (int y = 12; b->wide == 2 && y < 144; y += 2) for (int x = 10; x < 246; x += 2) holes += !ON(y, x) && !body[y][x] && !body[y][x - 2] && !body[y][x + 2];
#undef ON
  b->behind = edge > 60 && any && in > 60 && clear > in * 3 / 4;
  s_bat.rays = !s_bat.seven && b->wide == 2 && (g_ram[0x3410] == 0xD2 || g_ram[0x3410] == 0xBB);
  if (s_bat.seven || s_bat.rays) { b->wide = 2; b->behind = 1; }
  b->loose = BatSides(b->wide < 2 ? 0 : g_ram[0x3410] == 0x68 || g_ram[0x3410] == 0xE9 ? 0 : holes < 66 * 118 / 25 ? 1 : -1, body, b->cap);
}
/* The dome of Ultima as a ball: its middle, half width, and height over and under. */
static void BatDome(BatSheets *b)
{
  int top = 160, end = 0, row = 0, most = 0, mid = 128;
  for (int y = 8; y < 146; y++) {
    int l = 256, r = 0;
    for (int x = 8; x < 248; x++) if (s_cap.fx[y][x]) { if (x < l) l = x; r = x; }
    if (r <= l) continue;
    if (y < top) top = y;
    end = y;
    if (r - l > most) { most = r - l; row = y; mid = (l + r) / 2; }
  }
  if (most < 12 || most > 236 || end - top < 8) return;
  b->dome[0] = (float)mid; b->dome[1] = (float)row; b->dome[2] = most * .5f + 1; b->dome[3] = (float)(row - top) + 1;
  b->down = (float)(end - row) + 1;
}
static void BatSheet(BatSheets *b)
{
  if (s_sp.on && s_sp.beat && s_sp.id == 0x14) BatDome(b);
  glUseProgram(s_bat_prog[B_FLAT]);
  glUniform1i(BU(B_FLAT, "uT"), 0);
  glUniform1i(BU(B_FLAT, "uSide"), 1);
  glUniform1f(BU(B_FLAT, "uWide"), b->wide);
  glUniform1f(BU(B_FLAT, "uAll"), (float)b->behind);
  const float low = b->wide == 2 ? 236 : b->wide > 0 && !b->cap[3] && !b->loose ? 184 : 160;              /* down past the menus */
  glUniform1f(BU(B_FLAT, "uLow"), low);
  glUniform4fv(BU(B_FLAT, "uDome"), 1, b->dome);
  glUniform1f(BU(B_FLAT, "uDown"), b->down);
  Bind(1, s_bat_side);
  glUniformMatrix4fv(BU(B_FLAT, "uVP"), 1, GL_FALSE, b->vp.m);
  glUniform4f(BU(B_FLAT, "uBox"), b->aside - 212, BAT_ROW - 4, b->aside + 212, BAT_ROW - low);
  glUniform4f(BU(B_FLAT, "uUV"), -84, 4, 340, low);
  if (s_bat.dims) {
    glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
    glBlendFunc(GL_ONE, GL_ONE);
    glUniform1f(BU(B_FLAT, "uRow"), 160);
    Bind(0, s_bat_dim);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  }
  Bind(0, s_bat_fx);
  glUniform1f(BU(B_FLAT, "uRow"), 0);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
/* A few attacks redraw the scenery itself in their layer to bend or tint part
 * of it; what stays as it was is left to the stage. */
static void BatSame(void)
{
  if (s_bat.seven || g_ram[0x3410] < 0x36) return;
  for (int k = 0; k <= s_bat.dims; k++) {
    uint32_t (*in)[256] = k ? s_cap.dim : s_cap.fx;
    int n = 0;
    for (int y = 8; y < 146; y += 3) for (int x = 8; x < 248; x += 3) n += in[y][x] && !((in[y][x] ^ s_cap.bg[y][x]) & 0xFFFFFF);
    if (n < 46 * 80 / 4) continue;
    for (int y = 0; y < BAT_ROWS; y++) for (int x = 0; x < 256; x++) if (!((in[y][x] ^ s_cap.bg[y][x]) & 0xFFFFFF)) in[y][x] = 0;
  }
}

/* A drawing that waves from row to row starts some columns late on part of
 * them; the tube's edge hid that. */
static void BatNotches(void)
{
  if (s_bat.seven) return;
  for (int k = 0; k <= s_bat.dims; k++) for (int side = 0; side < 2; side++) {
    uint32_t (*in)[256] = k ? s_cap.dim : s_cap.fx;
#define COL(d) in[y][side ? 247 - (d) : 8 + (d)]
    int late[160], n = 0, full = 0;
    for (int y = 8; y < 146; y++) {
      int d = 0;
      while (d < 14 && !COL(d)) d++;
      late[y] = d < 14 ? d : 0;
      for (int i = 0; late[y] && i < 10; i++) if (!COL(d + i)) late[y] = 0;
      n += late[y] > 0; full += d < 14;
    }
    if (n < 30 || full < 110) continue;
    for (int y = 8; y < 146; y++) for (int d = 0; d < late[y]; d++) COL(d) = COL(2 * late[y] - 1 - d);
#undef COL
  }
}

static int BattleScene(int dw, int dh, int w, int h)
{
  if (!s_bat_ready) BatInit();
  if (s_failed) { s_bat_failed = 1; return 0; }
  const float lit = s_cap.lit / 15.0f;

  static uint8_t held[4][256 * 224 * 4], drawn[BAT_LAYERS][BAT_H * BAT_W * 4];      /* what the textures hold */
  Refresh(s_bat_bg, 256, 224, (const uint8_t *)s_cap.bg, held[0]);
  BatSame();
  BatNotches();
  for (int k = 0; k <= s_bat.dims; k++) for (int y = 0; y < BAT_ROWS; y++) {   /* the blank columns next to it would show as a seam */
    uint32_t *o = (k ? s_cap.dim : s_cap.fx)[y];
    o[7] = o[8]; o[248] = o[247];
  }
  Refresh(s_bat_fx, 256, 224, (const uint8_t *)s_cap.fx, held[1]);
  if (s_bat.dims) Refresh(s_bat_dim, 256, 224, (const uint8_t *)s_cap.dim, held[2]);
  Refresh(s_bat_ui, 256, 224, (const uint8_t *)s_cap.ui, held[3]);
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_bat_px);
  for (int k = 0; k < BAT_LAYERS; k++) {
    const BatPic *q = &s_cap.pic[k];
    if (!q->on) continue;
    const int y0 = q->y0 < 0 ? 0 : q->y0, y1 = q->y1 >= BAT_H ? BAT_H - 1 : q->y1;
    if (y1 < y0) continue;
    const size_t at = (size_t)y0 * BAT_W * 4, size = (size_t)(y1 - y0 + 1) * BAT_W * 4;
    if (!memcmp(drawn[k] + at, s_cap.px[k] + at, size)) continue;
    memcpy(drawn[k] + at, s_cap.px[k] + at, size);
    glBindTexture(GL_TEXTURE_2D_ARRAY, s_bat_px);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, y0, k, BAT_W, y1 - y0 + 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, s_cap.px[k] + at);
  }

  /* ── camera: near the painter's own point of view, never quite still ── */
  const float t = s_bat.shown / 60.0f, in = s_bat.shown < 110 ? 1 - s_bat.shown / 110.0f : 0, ease = in * in * in;
  /* With no floor the enemy may be part of the painting (the last battle):
   * then they share its plane, and the view hardly leaves the painter's. */
  const int flat = !s_bat.horizon;
  const float yaw = s_steady_camera ? 0 : flat ? .025f * sinf(t * .37f) - .12f * ease : -.045f + .06f * sinf(t * .37f) - .32f * ease;
  const float eye_h = (flat || s_steady_camera) ? BAT_EYE : BAT_EYE * (.80f + .035f * sinf(t * .23f + 1) + .25f * ease);
  const float dist = BAT_DIST * ((flat || s_steady_camera) ? 1 : .985f + .12f * ease);
  const float van = BAT_ROW - BAT_DIST * eye_h / dist, near = 60, far = 2600;
  const Mat proj = {{2 * BAT_DIST * (7 / 6.0f) * h / 224 / w, 0, 0, 0, 0, 2 * BAT_DIST / 224, 0, 0,
                     0, -(1 - 2 * van / 224), (far + near) / (near - far), -1, 0, 0, 2 * far * near / (near - far), 0}};
  const float c = cosf(yaw), s = sinf(yaw);
  const Mat view = {{c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0, s_sp.on && !s_steady_camera ? s_sp.dx : 0, (s_sp.on && !s_steady_camera ? s_sp.dy : 0) - eye_h, -dist, 1}};
  const Mat vp = Mul(proj, view);
  const float right[3] = {c, 0, -s}, across[3] = {1, 0, 0};
  const float wall = BatDepth(74);

  /* ── who stands where ── */
  BatSpot spot[BAT_ACTORS];
  int n = 0;
  /* Enemies that touch may be parts of one (a shell and its head): the game's
   * own order holds then, whoever has the lower feet. */
  float rows[BAT_ACTORS], ahead[BAT_ACTORS];
  for (int k = 0; k < BAT_ACTORS; k++) { rows[k] = (float)s_cap.pic[k].ground; ahead[k] = 0; }
  for (int pass = 0; pass < 6; pass++)
    for (int a = 4; a < BAT_ACTORS; a++) for (int b = 4; b < BAT_ACTORS; b++) {
      if (!(s_bat.touch[a - 4] >> (b - 4) & 1) || s_cap.pic[a].first > s_cap.pic[b].first) continue;
      if (rows[a] < rows[b]) rows[a] = rows[b];                    /* a is drawn over b */
      if (rows[a] == rows[b] && ahead[a] <= ahead[b]) ahead[a] = ahead[b] + 1;
    }
  for (int k = 0; k < BAT_ACTORS; k++) {
    const BatPic *q = &s_cap.pic[k];
    if (!q->on) continue;
    if (flat && k >= 4) {
      const float kw = (wall - 1) / BAT_DIST;
      spot[n++] = (BatSpot){{(q->cx - 128) * kw, BAT_EYE - (q->ground - BAT_VAN) * kw, BAT_DIST - wall + 1 + ahead[k] * .3f + (9 - k) * .05f}, kw, k};
      continue;
    }
    float row = rows[k];
    if (row < 84) row = 84;
    if (row > 156) row = 156;
    const float d = BatDepth(row), k1 = d / BAT_DIST;
    spot[n++] = (BatSpot){{(q->cx - 128) * k1, (row - q->ground) * k1, BAT_DIST - d - k * .05f + ahead[k] * .6f}, powf(k1, .55f), k};
  }
  for (int i = 0; i < n; i++) {
    const BatPic *q = &s_cap.pic[spot[i].body];
    const float k1 = (BAT_DIST - spot[i].pos[2]) / BAT_DIST, reach = (96.0f * w / h + 10) * k1, push = s_bat.push[spot[i].body];
    const float x = push > 0 ? reach - (q->x1 + 1 - q->cx) * spot[i].size : -reach + (q->cx - q->x0) * spot[i].size;
    if (push > 0 ? x > spot[i].pos[0] : push < 0 && x < spot[i].pos[0]) spot[i].pos[0] += (x - spot[i].pos[0]) * fabsf(push);
  }
  qsort(spot, (size_t)n, sizeof *spot, BatNear);
  if (s_sp.on) SpellStep(spot, n);
  SpellUpload();

  /* ── shadows ── */
  static const float zero[3] = {0, 0, 0};
  float sun[3] = {-.50f, .80f, .42f}, from[3], cast[3];
  static const float up[3] = {0, 1, 0};
  Norm(sun);
  for (int i = 0; i < 3; i++) from[i] = sun[i] * 700;
  Cross(cast, up, sun);
  Norm(cast);
  const float half = 330;
  const Mat lm = Mul((Mat){{1 / half, 0, 0, 0, 0, 1 / half, 0, 0, 0, 0, -2 / 1400.0f, 0, 0, 0, -1, 1}}, Look(from, zero));
  glEnable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDepthMask(GL_TRUE);
  glDepthFunc(GL_LEQUAL);
  glDisable(GL_BLEND);
  Bind(7, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, s_shadow_fbo);
  glViewport(0, 0, SM, SM);
  glClear(GL_DEPTH_BUFFER_BIT);
  glBindVertexArray(s_vao);
  glUseProgram(s_bat_prog[B_SPRITE]);
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_bat_px);
  glUniform1i(BU(B_SPRITE, "uA"), 2);
  glUniform1f(BU(B_SPRITE, "uLit"), lit);
  BatGlow(B_SPRITE);
  if (s_bat.horizon) for (int i = 0; i < n; i++) BatStand(spot[i].body, &spot[i], &lm, cast, 1);

  /* ── scenery, then the actors ── */
  glBindFramebuffer(GL_FRAMEBUFFER, s_f0);
  glViewport(0, 0, w, h);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glUseProgram(s_bat_prog[B_STAGE]);
  Bind(0, s_bat_bg); glUniform1i(BU(B_STAGE, "uT"), 0);
  Bind(7, s_shadow); glUniform1i(BU(B_STAGE, "uShadow"), 7);
  glUniformMatrix4fv(BU(B_STAGE, "uSM"), 1, GL_FALSE, lm.m);
  glUniform3f(BU(B_STAGE, "uRef"), BAT_DIST, BAT_EYE, BAT_VAN);
  glUniform1f(BU(B_STAGE, "uLit"), lit);
  glUniform1f(BU(B_STAGE, "uPale"), SpellsOn() ? BatPale() : 0);
  BatGlow(B_STAGE);
  if (s_bat.horizon) {
    const float back = BAT_DIST - BatDepth((float)s_bat.horizon);
    BatWall(&vp, -900, 0, back, 900, 700, back, 0, s_bat.horizon);
#ifdef _WIN32
    BatCourt();
#endif
    BatWall(&vp, -900, 0, back, 900, 0, 300, 1, s_bat.horizon);
  } else {
    const float back = BAT_DIST - wall;
    BatWall(&vp, -1000, -500, back, 1000, 700, back, 0, 147);
  }
  const Mat turn = {{c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1}};
  BatSheets sheet = {.vp = Mul(vp, turn)};
  BatSheetPlan(&sheet, 96.0f * w / h - 110);
  if (sheet.behind) {
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    BatSheet(&sheet);
    glEnable(GL_DEPTH_TEST);
  }
  glUseProgram(s_bat_prog[B_SPRITE]);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  for (int i = 0; i < n; i++) BatStand(spot[i].body, &spot[i], &vp, flat && spot[i].body >= 4 ? across : right, 0);
  glDisable(GL_BLEND);

  /* ── lens; then spells, cursors and numbers, in focus ── */
  glDisable(GL_DEPTH_TEST);
  const GLuint seen = s_light ? s_c0 : s_c1;               /* a small GPU goes without the lens */
  if (!s_light) {
  Pass(P_DOF, s_f1, w, h, s_c0, s_d0, "uD");
  glUniform2f(U(P_DOF, "uPx"), h / 900.0f / w, 1 / 900.0f);
  glUniform4f(U(P_DOF, "uL"), near, far, dist, s_depth_of_field ? (flat ? .4f : 1.05f) : 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  SpellSparks(&vp, proj.m[0], proj.m[5], lit, 1);
  glUseProgram(s_bat_prog[B_SPRITE]);
  for (int i = 0; i < n; i++) BatStand(10 + spot[i].body, &spot[i], &vp, flat && spot[i].body >= 4 ? across : right, 0);
  BatStand(20, NULL, &vp, right, 0);
  if (!sheet.behind) BatSheet(&sheet);
  glUseProgram(s_bat_prog[B_FLAT]);
  glUniformMatrix4fv(BU(B_FLAT, "uVP"), 1, GL_FALSE, sheet.vp.m);
  glUniform1i(BU(B_FLAT, "uT"), 0);
  SpellHalo(lit);
  SpellSparks(&vp, proj.m[0], proj.m[5], lit, 0);
  glDisable(GL_BLEND);

  Pass(P_BLOOM, s_fb[0], w / 4, h / 4, seen, 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 4.0f / w, 0);
  glUniform1f(U(P_BLOOM, "uCut"), .78f);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  Pass(P_BLOOM, s_fb[1], w / 4, h / 4, s_b[0], 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 0, 4.0f / h);
  glUniform1f(U(P_BLOOM, "uCut"), 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, dw, dh);
  glUseProgram(s_bat_prog[B_FINAL]);
  Bind(0, seen); glUniform1i(BU(B_FINAL, "uT"), 0);
  glUniform2f(BU(B_FINAL, "uHeat"), s_sp.on ? s_sp.heat : 0, (float)(s_bat.tick % 3600) / 60);
  Bind(1, s_b[1]); glUniform1i(BU(B_FINAL, "uB"), 1);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  /* ── the message box and the menus, flat, in the game's proportion ── */
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(s_bat_prog[B_FLAT]);
  Bind(0, s_bat_ui);
  glUniform1f(BU(B_FLAT, "uWide"), -1);
  glUniform1f(BU(B_FLAT, "uAll"), 0);
  const float kx = 256 * (7 / 6.0f) * dh / 224 / dw;
  static const Mat one = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
  glUniformMatrix4fv(BU(B_FLAT, "uVP"), 1, GL_FALSE, one.m);
  glUniform4f(BU(B_FLAT, "uBox"), -kx, 1, kx, -1);
  glUniform4f(BU(B_FLAT, "uUV"), 0, 0, 256, 224);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  return 1;
}

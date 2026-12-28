/* Final Fantasy VI — towns and dungeons with depth. Part of qol_voxel.c.
 *
 * The PPU draws the map as always; a hook takes each finished line apart: the
 * scenery without the people, whom each point of a person belongs to, and what
 * is not part of the world (windows with text). The scenery is laid over the
 * heights field_relief.c works out, the people stand upright on it, and the
 * camera looks from about the angle the painting was made from. Around the old
 * screen the map goes on, painted here from the game's own memory. */

#include "field_relief.h"

enum { FLD_W = 512, FLD_H = 384,                           /* the piece of map that is painted */
       FLD_X = 128, FLD_Y = 88,                            /* where the old screen lies in it */
       FLD_WHO = 64, NOBODY = 255, SOMEBODY = 254, UNPAINTED = 253,
       F_NMI = 0x0182, F_SCROLL = 0x5C, F_SCROLL2 = 0x64, F_MAP = 0x82, F_SET = 0x524, F_SIZE = 0x86, F_PROPS = 0x7600,
       F_LAYOUT = 0x10000, F_LAYOUT2 = 0x14000, F_TILES = 0x1C000, F_TILES2 = 0x1C800 };
/* Each worker owns its scanline. Save the live effect scroll before a
 * dialogue window can repurpose BG3, including any per-line motion. */
typedef struct { uint16_t x, y, chars, flags; } FieldFx;
static FieldFx s_fx[224];
static int s_straight, s_has_fx;
static float s_straight_lens = .52f;
static struct {
  uint32_t full[224][256];                                 /* the picture; top byte: whose, NOBODY, or 0 where it is no scenery */
  uint32_t bg[224][256];                                   /* what is behind people, where memory cannot tell (`redraw`) */
  uint32_t ui[224][256];
  struct { int16_t x, y, foot, x1, y1; } body[FLD_WHO];
  int bodies, seen, lit, on, redraw, thrift;                /* thrift: only lines with people or text are painted */
  uint16_t h1, v1, h2, v2;
  uint8_t flat[224], mode[224], any[224], own[256][256];
  uint8_t odd[14];                                         /* 16 lines each: shows what memory does not tell; for how many looks more */
  uint64_t mix[2];                                         /* how the layers are put together: in this picture, and when all was well */
} s_fc;
static struct { int valid, tick, last, x, y, x2, y2, map, frame, fresh, hide; float lit, conf, gain[3], h; uint32_t back; } s_fl;
/* Worked out on another core; until then the old one stays, and a new map waits in the dark. */
static Relief s_rel, s_rel_next;
static RelIn s_look, s_look_next;                          /* the map as it is now, and as it was given to work out */
static uint64_t s_rel_key;
static SDL_Thread *s_rel_thread;
static SDL_atomic_t s_rel_done;
static int s_rel_map = -1, s_rel_new;
static int s_fld_ready, s_fld_failed;
#if defined(_WIN32)
static int s_straight_default = 1;
static int s_fld_bevel = 0;
static const int s_fld_full_rows = 1;
static const float s_fld_backing = .78f;
static float s_fld_perspective = .30f;
#else
static int s_fld_bevel = 1;
static const int s_fld_full_rows = 0;
static const float s_fld_backing = .30f;
static float s_fld_perspective = 1.0f;
#endif
enum { F_GROUND, F_BODY, F_PAGE };
static GLuint s_fld_prog[3], s_fld_full, s_fld_bg, s_fld_fx, s_fld_ui, s_fld_vao, s_fld_vbo, s_fld_ebo,
              s_fld_dots, s_fld_word, s_fld_vram, s_fld_rgb, s_fld_room, s_fld_under, s_fld_page[2], s_fld_fb;

static int InField(void)
{
  return g_snes && g_ppu && Ram()[W_NMI_BANK] == 0xC0 && R16(W_NMI_BANK - 2) == F_NMI && (R16(F_MAP) & 0x1FF) >= 3;
}

/* ── per line, on the raster's thread ───────────────────────────────────── */
static void FieldBodies(const Ppu *p)
{
  static const uint8_t sizes[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
  struct { int16_t x, y, size, low, id; } o[128];
  int n = 0;
  memset(s_fc.own, 0, sizeof s_fc.own);
  s_fc.bodies = 0;
  for (int i = 0; i < 128; i++) {
    const int a = p->oam[i * 2], attr = p->oam[i * 2 + 1], hi = p->highOam[i >> 2] >> (i & 3) * 2;
    const int size = sizes[PPU_objSize(p)][hi >> 1 & 1], x = (a & 255) - (hi & 1 ? 256 : 0);
    const int y = (a >> 8) >= 0xE0 ? (a >> 8) - 256 : a >> 8;
    if (x <= -size || y <= -size || y >= 224) continue;
    const int base = (attr & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p);
    int low = -1;
    for (int j = 0; j < size; j++) for (int c = 0; c < size; c += 8) {
      const int sx = attr & 0x4000 ? size - 8 - c : c, sy = attr & 0x8000 ? size - 1 - j : j;
      const int tile = ((attr + (sx >> 3)) & 0x0F) | ((attr + (sy >> 3) * 16) & 0xF0);
      const uint16_t *v = &p->vram[(base + tile * 16 + (sy & 7)) & 0x7FFF];
      uint8_t bits = (uint8_t)(v[0] | v[0] >> 8 | v[8] | v[8] >> 8);
      if (!bits) continue;
      low = j;
      const int Y = y + j;
      if (Y < 0 || Y >= 224) continue;
      for (int k = 0; k < 8; k++) {
        const int X = x + c + k;
        if (X >= 0 && X < 256 && (bits >> (attr & 0x4000 ? k : 7 - k) & 1) && !s_fc.own[Y][X]) s_fc.own[Y][X] = (uint8_t)(n + 1);
      }
    }
    if (low < 0) continue;
    o[n].x = (int16_t)x; o[n].y = (int16_t)y; o[n].size = (int16_t)size; o[n].low = (int16_t)(y + low + 1); o[n].id = (int16_t)n;
    n++;
  }
  /* A person is an upper and a lower piece; bigger things are more of them. */
  for (int pass = 1; pass;) {
    pass = 0;
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) {
      if (o[i].id == o[j].id || abs(o[i].x - o[j].x) > 1 || abs(o[i].y + o[i].size - o[j].y) > 1) continue;
      const int to = o[i].id < o[j].id ? o[i].id : o[j].id, from = o[i].id + o[j].id - to;
      for (int k = 0; k < n; k++) if (o[k].id == from) o[k].id = (int16_t)to;
      pass = 1;
    }
  }
  uint8_t to[129] = {0};
  for (int g = 0; g < n; g++) {
    int k = -1;
    for (int i = 0; i < n; i++) if (o[i].id == g) {
      if (k < 0) {
        if (s_fc.bodies >= FLD_WHO - 1) break;
        k = s_fc.bodies++;
        s_fc.body[k].x = s_fc.body[k].y = 999; s_fc.body[k].x1 = s_fc.body[k].y1 = s_fc.body[k].foot = -999;
      }
      if (o[i].x < s_fc.body[k].x) s_fc.body[k].x = o[i].x;
      if (o[i].y < s_fc.body[k].y) s_fc.body[k].y = o[i].y;
      if (o[i].x + o[i].size > s_fc.body[k].x1) s_fc.body[k].x1 = (int16_t)(o[i].x + o[i].size);
      if (o[i].y + o[i].size > s_fc.body[k].y1) s_fc.body[k].y1 = (int16_t)(o[i].y + o[i].size);
      if (o[i].low > s_fc.body[k].foot) s_fc.body[k].foot = o[i].low;
      to[i + 1] = (uint8_t)(k + 1);
    }
  }
  for (int y = 0; y < 224; y++) for (int x = 0; x < 256; x++) s_fc.own[y][x] = to[s_fc.own[y][x]];
}
static uint64_t FieldMix(const Ppu *p)
{
  return (uint64_t)(p->fixedColor & 0x7FFF) | (uint64_t)p->cgwsel << 16 | (uint64_t)p->cgadsub << 24 | (uint64_t)p->mosaic << 32 |
         (uint64_t)p->screenEnabled[0] << 40 | (uint64_t)p->screenEnabled[1] << 48;
}
static void FieldMid(Ppu *p)
{
  s_fc.mix[0] = FieldMix(p);
  s_fc.on = p->screenEnabled[0] | p->screenEnabled[1];
  s_fc.h1 = p->hScroll[0]; s_fc.v1 = p->vScroll[0]; s_fc.h2 = p->hScroll[1]; s_fc.v2 = p->vScroll[1];
  s_fc.lit = PPU_forcedBlank(p) ? 0 : PPU_brightness(p); s_fc.seen = 1;
}
/* As on the world map, where nobody sees the game's own frame, it is not
 * painted: here but for the lines with people or text, and a few to compare. */
static bool FieldWants(Ppu *p, int line)
{
  const int y = line - 1;
  if (!s_fc.thrift || y < 0 || y >= 224 || y % 17 == 12 || s_fc.odd[y >> 4] || p->lineHasSprites || s_fc.flat[y] || PPU_brightness(p) != 15 || PPU_forcedBlank(p) || (p->bgmode & 7) != 1 || FieldMix(p) != s_fc.mix[1] ||
      (PPU_bgTilemapAdr(p, 0) & ~0x400) != 0x4800 || PPU_bgTilemapAdr(p, 2) != 0x5800) return true;
  if (y == 0) FieldBodies(p);
  s_fc.mode[y] = 1; s_fc.any[y] = 0;
  for (int x = 0; x < 256; x++) s_fc.full[y][x] = (uint32_t)UNPAINTED << 24;
  if (y == 112) FieldMid(p);
  return false;
}
static FieldFx FieldEffect(const Ppu *p, int window)
{
  FieldFx fx = {0};
  /* Only translucent Mode 1 map effects. Reject text, opaque layers and
   * unsupported tile shapes rather than carrying window graphics outside. */
  if (window || (p->bgmode & 7) != 1 || PPU_forcedBlank(p) || PPU_bigTiles(p, 2) ||
      !PPU_addSubscreen(p) || PPU_preventMathMode(p) == 3) return fx;
  const int main = p->screenEnabled[0], sub = p->screenEnabled[1], math = PPU_mathEnabled(p);
  const int front = (main & math & 4) && (sub & 3);
  const int behind = (sub & 4) && (main & math & 3);
  if (!front && !behind) return fx;
  fx.x = p->hScroll[2];
  fx.y = (uint16_t)(p->vScroll[2] + 1);  /* line one is pixel row zero */
  fx.chars = (uint16_t)PPU_bgTileAdr(p, 2);
  fx.flags = (uint16_t)(16 | (p->bgXsc[2] & 3) | (PPU_halfColor(p) ? 4 : 0) |
                        (PPU_subtractColor(p) ? 8 : 0) | (front ? 32 : 0));
  return fx;
}
static void FieldLine(Ppu *p, int line)
{
  const int y = line - 1;
  if (y < 0 || y >= 224) return;
  if (y == 0) FieldBodies(p);
  const uint32_t *src = (const uint32_t *)(p->renderBuffer + y * p->renderPitch);
  const PpuZbufType *main = p->bgBuffers[0].data + kPpuLineBorder, *sub = p->bgBuffers[1].data + kPpuLineBorder;
  uint32_t *out = s_fc.full[y], *ui = s_fc.ui[y];
  s_fc.mode[y] = p->bgmode & 7;
  /* Lines with a window: the game turns to other tile maps for them. The map
   * itself has two, by turns: a door that opens goes to the other. */
  const int paper = (PPU_bgTilemapAdr(p, 0) & ~0x400) != 0x4800, text = PPU_bgTilemapAdr(p, 2) != 0x5800, was = s_fc.flat[y];
  s_fc.flat[y] = (uint8_t)(paper || text);
  if (s_fld_full_rows) s_fx[y] = FieldEffect(p, paper || text);
  if (was || paper || text) memset(ui, 0, sizeof s_fc.ui[y]);
  int any = 0;
  if (paper) memset(out, 0, sizeof s_fc.full[y]);
  else {
    /* 4, or 6 (people whose colours are never mixed). Smoke and mist mixed over
     * the picture: who walks behind them is still seen. */
    const int mist = !text && PPU_addSubscreen(p) && (PPU_mathEnabled(p) & 4);
    for (int x = 0; x < 256; x++) {
      const uint32_t c = src[x], who = (main[x] >> 8 & 13) == 4;
      any |= (int)who;
      out[x] = (c & 0xFF00u) | (c >> 16 & 255) | (c & 255) << 16 | (0xFF000000u - (who << 24));
    }
    if (mist) for (int x = 0; x < 256; x++) if ((main[x] >> 8 & 15) == 2 && (sub[x] >> 8 & 13) == 4) { any = 1; out[x] = (out[x] & 0xFFFFFFu) | (uint32_t)SOMEBODY << 24; }
  }
  if (paper || text) for (int x = 8; x < 248; x++) if (paper || (main[x] >> 8 & 15) == 2) {
    ui[x] = BatRgb(src[x]) | 0xFF000000u;
    out[x] = 0;
  }
  s_fc.any[y] = (uint8_t)any;
  if ((s_fc.redraw || s_fld_full_rows) && !paper) {
    if (any) {
      uint32_t tmp[256];
      PpuRedrawLineLayers(p, line, p->screenEnabled[0] & ~0x10, p->screenEnabled[1] & ~0x10, true, tmp);
      for (int x = 0; x < 256; x++) s_fc.bg[y][x] = BatRgb(tmp[x]) | 0xFF000000u;
    } else memcpy(s_fc.bg[y], out, sizeof s_fc.bg[y]);
#ifdef _WIN32
    /* Keep the actual BG3 footprint from this scanline. If a sprite was
     * here the layer buffers now contain the scenery-only redraw. A VRAM
     * read later in the frame may already contain the next smoke tile. */
    if (s_fx[y].flags) {
      const int front = s_fx[y].flags & 32;
      const PpuZbufType *ink = front ? main : sub;
      for (int x = 0; x < 256; x++) {
        const int layer = (main[x] >> 8) & 15;
        if (((ink[x] >> 8) & 15) == 2 && (front || (PPU_mathEnabled(p) & (1 << layer))))
          s_fc.bg[y][x] &= 0x00FFFFFFu;
      }
      s_fx[y].flags |= 128;
    }
#endif
  }
  if (y == 112) FieldMid(p);
}

static int Empty(uint32_t c)
{
  int far = 0;
  for (int i = 0; i < 24; i += 8) far += abs((int)(c >> i & 255) - (int)(s_rel.nothing >> i & 255) * s_fc.lit / 15);
  return far <= 36;
}
/* Several cores draw the lines, in any order: only now is it known who is who. */
static void FieldOwn(void)
{
  for (int y = 0; y < 224; y++) if (s_fc.any[y]) for (int x = 0; x < 256; x++) if (s_fc.full[y][x] >> 24 == SOMEBODY)
    s_fc.full[y][x] = (s_fc.full[y][x] & 0xFFFFFFu) | (uint32_t)(s_fc.own[y][x] ? s_fc.own[y][x] : NOBODY) << 24;
  /* Whoever is in the middle, where the camera follows, and all but gone behind
   * a roof or a cliff: a shadow of them shows through. */
  for (int k = 0; k < s_fc.bodies; k++) {
    const int mid = s_fc.body[k].x + s_fc.body[k].x1, foot = s_fc.body[k].foot;
    if (mid < 244 || mid > 268 || foot < 108 || foot > 136) continue;
    int all = 0, seen = 0, light = 0;
    const int x0 = s_fc.body[k].x < 0 ? 0 : s_fc.body[k].x, y0 = s_fc.body[k].y < 0 ? 0 : s_fc.body[k].y;
    for (int y = y0; y < s_fc.body[k].y1 && y < 224; y++) for (int x = x0; x < s_fc.body[k].x1 && x < 256; x++)
      if (s_fc.own[y][x] == k + 1) {
        const uint32_t c = s_fc.full[y][x], w = c >> 24;
        all++; seen += w != 0 && w != NOBODY && w != UNPAINTED;
        if (!Empty(c)) light += (int)((c & 255) + (c >> 8 & 255) + (c >> 16 & 255)) / 3;
      }
    /* Nor in the dark beyond a door: nothing stands there to hide behind. */
    if (seen * 10 > all * 3 || light * 15 < all * 24 * (s_fc.lit ? s_fc.lit : 15)) continue;
    if (all * 20 > (s_fc.body[k].x1 - x0) * (s_fc.body[k].y1 - y0) * 17) continue;      /* a door, a crate: not a person */
    for (int y = y0; y < s_fc.body[k].y1 && y < 224; y++) for (int x = x0; x < s_fc.body[k].x1 && x < 256; x++) {
      static const uint32_t blue[3] = {60, 100, 190};
      const uint32_t c = s_fc.full[y][x];
      if (s_fc.own[y][x] != k + 1 || c >> 24 != NOBODY || s_fc.flat[y] || Empty(c)) continue;
      uint32_t o = (uint32_t)(k + 1) << 24;
      for (int i = 0; i < 24; i += 8) o |= ((c >> i & 255) * 50 + blue[i / 8] * (uint32_t)s_fc.lit / 15 * 50) / 100 << i;
      s_fc.full[y][x] = o;
    }
  }
}

/* ── the map, from the game's memory ────────────────────────────────────── */
/* What the map looks like now. Returns whether its make-up changed. */
static int FieldLook(void)
{
  const uint8_t *r = Ram();
  RelIn *L = &s_look;
  uint64_t k = 1469598103934665603u ^ (uint64_t)R16(F_MAP);
  L->map = s_fl.map; L->set = r[F_SET]; L->on = s_fc.on;
  L->w = r[F_SIZE] + 1; L->h = r[F_SIZE + 1] + 1 > REL_H ? REL_H : r[F_SIZE + 1] + 1; L->w2 = r[F_SIZE + 2] + 1; L->h2 = r[F_SIZE + 3] + 1;
  for (int l = 0; l < 2; l++) L->chars[l] = (g_ppu->bgTileAdr >> l * 4 & 15) << 12;
  for (int i = 0; i < 256; i++) {
    const uint32_t c = g_ppu->cgram[i], v = (c & 31) | (c >> 5 & 31) << 8 | (c >> 10 & 31) << 16;
    L->rgb[i] = 0xFF000000u | v << 3 | (v >> 2 & 0x070707u);     /* as the PPU does at full light */
  }
#define MIX(p, n) for (int i = 0; i < (n); i += 8) { uint64_t v; memcpy(&v, (p) + i, 8); k = (k ^ v) * 1099511628211u; k ^= k >> 29; }
  for (int y = 0; y < L->h; y++) MIX(r + F_LAYOUT + y * 256, L->w)
  for (int y = 0; y < REL_H && y < L->h2; y++) MIX(r + F_LAYOUT2 + y * 256, L->w2)
  MIX(r + F_PROPS, 256)
  MIX(r + F_TILES, 0x1000)
#undef MIX
  if (k == s_rel_key) return 0;
  s_rel_key = k;
  memcpy(L->lay[0], r + F_LAYOUT, sizeof L->lay[0]); memcpy(L->lay[1], r + F_LAYOUT2, sizeof L->lay[1]);
  memcpy(L->prop, r + F_PROPS, sizeof L->prop);
  /* the entrances: a pointer for each map, then six bytes each, place first */
  const uint8_t *to = SnesRomPtr(0xDFBB00);
  const int from = to[L->map * 2] | to[L->map * 2 + 1] << 8, end = to[L->map * 2 + 2] | to[L->map * 2 + 3] << 8;
  L->doors = 0;
  if (end < 0x2000) for (int i = from; i < end && L->doors < 64; i += 6, L->doors++) { L->door[L->doors][0] = to[i]; L->door[L->doors][1] = to[i + 1]; }
  memcpy(L->tile[0], r + F_TILES, sizeof L->tile[0]); memcpy(L->tile[1], r + F_TILES2, sizeof L->tile[1]);
  return 1;
}
static int LiveDot(int l, int x, int y, int *over)         /* the colour's number there, now; 0: none */
{
  const RelIn *L = &s_look;
  const int m = L->lay[l][(y >> 4) & ((l ? L->h2 : L->h) - 1) & (REL_H - 1)][(x >> 4) & ((l ? L->w2 : L->w) - 1)];
  const int e = L->tile[l][(y >> 3 & 1) << 9 | (x >> 3 & 1) << 8 | m];
  const uint16_t *v = &g_ppu->vram[(L->chars[l] + (e & 1023) * 16 + (e & 0x8000 ? 7 - (y & 7) : y & 7)) & 0x7FF7];
  const int b = e & 0x4000 ? x & 7 : 7 - (x & 7);
  const int c = (v[0] >> b & 1) | (v[0] >> (b + 8) & 1) << 1 | (v[8] >> b & 1) << 2 | (v[8] >> (b + 8) & 1) << 3;
  *over = e & 0x2000;
  return c ? (e >> 10 & 7) << 4 | c : 0;
}
static uint32_t FieldDot(int x, int y, int dx, int dy)     /* one point of the map; 0: no layer has any */
{
  int pa = 0, pb = 0;
  const int a = s_fc.on & 1 ? LiveDot(0, x, y, &pa) : 0, b = s_fc.on & 2 ? LiveDot(1, x + dx, y + dy, &pb) : 0;
  return a && (!b || pa || !pb) ? s_look.rgb[a] : b ? s_look.rgb[b] : 0;
}
/* What cannot be told from the data, said here: in map, tiles x0..x1, y0..y1
 * (only those with BG1 tile `tile`, unless -1) are of this kind. KEEP: the map
 * stays as the game draws it. */
enum { FIX_BUILT = 8, FIX_KEEP = 9 };
typedef struct { int16_t map; uint8_t kind, x0, y0, x1, y1; int16_t tile; } FieldFix;
static const FieldFix kFix[] = {
#include "qol_field_fixes.inc"
};
static const FieldFix *s_fix = kFix;
static int s_fixes = sizeof kFix / sizeof *kFix;
static void FieldFixes(Relief *r, int map)
{
#ifndef __SWITCH__
  static int asked;                                        /* FF6_FIX=file: others, while working them out */
  if (!asked++ && getenv("FF6_FIX")) {
    static FieldFix own[4096];
    FILE *f = fopen(getenv("FF6_FIX"), "r");
    char line[256];
    s_fix = own; s_fixes = 0;
    while (f && s_fixes < 4096 && fgets(line, sizeof line, f)) {
      int m, k, a, b, c, d, t;
      if (sscanf(line, " { %d , %d , %d , %d , %d , %d , %d }", &m, &k, &a, &b, &c, &d, &t) == 7)
        own[s_fixes++] = (FieldFix){(int16_t)m, (uint8_t)k, (uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d, (int16_t)t};
    }
    if (f) fclose(f);
  }
#endif
  r->keep = 0;
  for (int i = 0; i < s_fixes; i++) {
    const FieldFix *f = &s_fix[i];
    if (f->map != map) continue;
    if (f->kind == FIX_KEEP) { r->keep = 1; continue; }
    if (f->kind == FIX_BUILT) { r->rock = 0; continue; }
    for (int y = f->y0; y <= f->y1 && y < r->h; y++) for (int x = f->x0; x <= f->x1 && x < r->w; x++)
      if (f->tile < 0 || (r->look[y][x] & 255) == f->tile) r->kind[y][x] = f->kind;
  }
}
/* Caves and mountains, by the game's set of tiles: rock, not buildings. */
static int FieldRock(int set)
{
#ifndef __SWITCH__
  const char *e = getenv("FF6_ROCK");
  if (e) return strtoull(e, NULL, 0) >> set & 1;
#endif
  return 0x1081a019240ull >> set & 1;                      /* 6 9 12 15 16 25 27 28 35 40 */
}
/* Vector, its factories, Kefka's tower, the opera: floors level, everything else low and straight. */
static int FieldBuilt(int set) { return 0x3089204000ull >> set & 1; }   /* 14 21 24 27 31 36 37 */
/* Narshe exteriors. Positions are in map pixels, with H and Z scaled by
 * sqrt(2) at draw time. A point at height H and depth Z paints row Z-H in
 * the source view. The front, roof and returns share actual XYZ corners.
 * UVs address the live page, never an exported atlas. */
static int s_buildings;
#ifdef _WIN32
enum { N_LIMIT = 32766, N_COL = REL_W*2, N_ROW = REL_H*2 };
typedef struct {
  int count, gables, wings, arches, stacks, paved;
  int barrels, boilers, walks, grates, signs, flanks, steps, rocks;
  int snow;
  uint32_t paving[32][16]; /* road, then snow from this map */
  int cols, rows;
  int propsAt, stairsAt, cliffsAt, snowAt;
  uint8_t anchors[N_ROW][N_COL]; /* sub-tile tests cannot be derived from the full tile key */
  uint32_t pattern[N_ROW][N_COL];
  char mark[N_ROW][N_COL];  /* diagnostic grid, published with the mesh */
  uint8_t deck[N_ROW][N_COL];
  uint8_t crag[2*N_ROW+1][2*N_COL+1];
  RelV face[N_LIMIT][4];
} Narshe;
static Narshe s_town, s_town_next;
/* Lift feet and their contact shadows together on a raised deck.
 * Equal offsets in height and depth preserve the original screen row. */
static float NDeck(int x, int y)
{
  if (!s_buildings || (unsigned)x >= N_COL*8 || (unsigned)y >= N_ROW*8) return 0;
  const int height = s_town.deck[y/8][x/8];
  if (height >= 128) return (height-128)*((y&7)+1)/8.0f;
  if (height > 2 && (y&7) >= 5) return (float)(height - ((y&7)-4));
  if (!height && s_town.rocks) {
    /* Same diagonal as the two triangles in the terrain index buffer. */
    const int i = x/4, j = y/4;
    const float u = (x&3)*.25f, v = (y&3)*.25f;
    const uint8_t (*z)[2*N_COL+1] = s_town.crag;
    if (u+v <= 1) return (1-u-v)*z[j][i] + u*z[j][i+1] + v*z[j+1][i];
    return (u+v-1)*z[j+1][i+1] + (1-u)*z[j+1][i] + (1-v)*z[j][i+1];
  }
  return (float)height;
}
static int s_models_default = 1;
static GLuint s_fld_paving, s_fld_last_fx;

/* Use equality of adjacent pixels instead of palette indices or map tile
 * numbers. Palette swaps, relocated tiles and changes in brightness can
 * preserve these signatures. Two or more landmarks must agree. */
static uint32_t NPatternRect(const RelIn *in, int x, int y, int w, int h)
{
  uint32_t sig = 2166136261u, above[8] = {0}, left = 0;
  if (w < 1 || w > 8 || h < 1 || h > 8) return 0;
  for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
    int front;
    const uint32_t dot = ReliefDot(in, x+i, y+j, &front);
    const unsigned edge = (i && dot == left) | ((j && dot == above[i]) << 1);
    sig = (sig ^ edge) * 16777619u;
    above[i] = left = dot;
  }
  return sig;
}
static RelV NP(int x, int h, int z, int u, int v)
{
  return (RelV){{(int16_t)(8*x), (int16_t)(8*h), (int16_t)(8*z)},
                {(int16_t)(8*u), (int16_t)(8*v)}, 128, 0};
}
static RelV NF(int x, int y, int z) { return NP(x, z-y, z, x, y); }
static void NFace(Narshe *n, int light, RelV a, RelV b, RelV c, RelV d)
{
  if (n->count >= N_LIMIT) return;
  RelV *v = n->face[n->count++];
  v[0] = a; v[1] = b; v[2] = c; v[3] = d;
  for (int i = 0; i < 4; i++) v[i].light = (uint8_t)light;
}
static void NFront(Narshe *n, int a, int b, int top, int bottom, int z, int light)
{
  NFace(n, light, NF(a,top,z), NF(a,bottom,z), NF(b,top,z), NF(b,bottom,z));
}
/* Reuse the edge bays of the facade on the unpainted sides. Break at
 * masonry-sized intervals so a single column never stretches a whole wall. */
static void NWalls(Narshe *n, int a, int b, int e, int z, int back)
{
  NFront(n, a,b,e,e+3,z,96);
  NFront(n, a,b,e+3,z,z,124);
  for (int side = 0; side < 2; side++) {
    const int x = side ? b : a, dir = side ? -1 : 1;
    for (int f = z; f > back; f -= 16) {
      const int r = f-16 > back ? f-16 : back, u = x + dir*(f-r);
      NFace(n, side ? 77 : 99, NP(x,z-e,f,x,e), NP(x,0,f,x,z),
            NP(x,z-e,r,u,e), NP(x,0,r,u,z));
    }
  }
  NFace(n, 80, NP(a,z-e,back,a,e), NP(a,0,back,a,z),
        NP(b,z-e,back,b,e), NP(b,0,back,b,z));
}
/* Cover just the old painted footprint. The new solid can move against
 * this bed of local street tiles without uncovering a second ridge. */
static void NFootprint(Narshe *n, int a, int b, int left, int right, int z, int snow)
{
  if (n->count >= N_LIMIT || !(snow ? n->snow : n->paved)) return;
  NFace(n,snow ? 128 : 122, NF(a,left,left),NF(a,z,z),NF(b,right,right),NF(b,z,z));
  RelV *v = n->face[n->count-1];
  for (int i = 0; i < 4; i++) {
    v[i].id = snow ? 252 : 253;
    v[i].p[1]++; v[i].p[2]++;  /* avoid a coplanar depth tie */
  }
}
static void NBed(Narshe *n, int a, int b, int left, int right, int z)
{
  NFootprint(n,a,b,left,right,z,0);
}
/* Shallow falloff immediately below the foundation, following its base. */
static void NShadow(Narshe *n, int a, int b, int z)
{
  if (n->count >= N_LIMIT) return;
  NFace(n,83,NF(a,z,z),NF(a+3,z+5,z+5),NF(b,z,z),NF(b+3,z+5,z+5));
  RelV *v = n->face[n->count-1];
  for (int i = 0; i < 4; i++) {
    if (i & 1) v[i].light = 128;
    v[i].p[1]++; v[i].p[2]++;
  }
}
/* Cross gables have a north/south ridge. The end triangles sit in the
 * facade plane. Their two slopes share the ridge along its full length. */
static void NGable(Narshe *n, int mid, int e, int half, int height, int depth, int flank, int right)
{
  const int a = mid-half, b = mid+half, z = e+height, back = z-depth;
  const int peak = e-half;
  const int snow = flank && n->snow;
  if (flank) {
    /* The second ridge starts one tile behind the main roof. Follow its
     * stepped outline on the ground, including the outer two bays. */
    NFootprint(n,a-16,mid-8,e+7-depth,peak-depth-1,z,snow);
    NFootprint(n,mid-8,mid,peak-depth-1,peak-depth-1,z,snow);
  } else NBed(n,a,mid,e-depth-2,peak-depth-2,z);
  if (right) {
    NBed(n,mid,mid+8,peak-depth-1,peak-depth-1,z);
    NBed(n,mid+8,b+16,peak-depth-1,e+7-depth,z);
  } else NFootprint(n,mid,b,peak-depth-2,e-depth-2,z,snow);
  NShadow(n,a,b,z);
  NWalls(n,a,b,e,z,back);
  const RelV l = NF(a,e,z), r = NF(b,e,z), p = NF(mid,peak,z);
  const RelV lb = NF(a,e-depth,back), rb = NF(b,e-depth,back), pb = NF(mid,peak-depth,back);
  NFace(n,125, l,p,r,r);
  NFace(n,148, lb,l,pb,p);
  NFace(n,108, pb,p,rb,r);
  NFace(n,82, NP(a,height,back,a,e),NP(mid,height+half,back,mid,peak),
        NP(b,height,back,b,e),NP(b,height,back,b,e));
  /* The roof beside the east walkway continues down two more tiles on
   * the left. Share the original slope and close the triangular end. */
  if (flank) {
    const int x = a-16, y = e+16;
    NWalls(n,x,a,y,z,back);
    const RelV outer = NF(x,y,z), farEdge = NF(x,y-depth,back);
    NFace(n,148,farEdge,outer,lb,l);
    NFace(n,125,outer,l,NF(a,y,z),NF(a,y,z));
    NFace(n,82,farEdge,lb,NF(a,y-depth,back),NF(a,y-depth,back));
    n->flanks++;
  }
  if (right) {
    const int x = b+16, y = e+16;
    NWalls(n,b,x,y,z,back);
    const RelV outer = NF(x,y,z), farEdge = NF(x,y-depth,back);
    NFace(n,108,rb,r,farEdge,outer);
    NFace(n,125,r,outer,NF(b,y,z),NF(b,y,z));
    NFace(n,82,rb,farEdge,NF(b,y-depth,back),NF(b,y-depth,back));
    n->flanks++;
  }
  n->gables++;
}
/* East/west ridge. A second pitch closes the roof behind the ridge and
 * the triangular ends close the gap above the return walls. */
static void NRoof(Narshe *n, int a, int b, int e, int z, int span)
{
  const int rise = span/3, ridge = z-span+rise, back = z-span;
  NFace(n,140, NF(a,e-span,ridge), NF(a,e,z), NF(b,e-span,ridge), NF(b,e,z));
  NFace(n,94, NP(a,z-e,back,a,e), NF(a,e-span,ridge), NP(b,z-e,back,b,e), NF(b,e-span,ridge));
  for (int side = 0; side < 2; side++) {
    const int x = side ? b : a, u = x + (side ? -12 : 12);
    RelV peak = NP(x,z-e+rise,ridge,(x+u)/2,e);
    NFace(n,side ? 80 : 105, NP(x,z-e,back,u,e+8),peak,NP(x,z-e,z,x,e+8),peak);
  }
}
static void NWing(Narshe *n, int a, int b, int e, int span)
{
  const int z = e+32;
  NBed(n,a,b,e-span,e-span,z);
  NShadow(n,a,b,z);
  NWalls(n,a,b,e,z,z-span);
  NRoof(n,a,b,e,z,span);
  n->wings++;
}
/* The roof at the cliff ends partway through its last tile. Match the
 * taper up to the rock instead of pulling an entire cliff tile forward. */
static void NCliffEnd(Narshe *n, int x, int e, int broad)
{
  const int z = e+32, ridge = z-32+10;
  const int narrowY[] = {0,10,20,25}, narrowX[] = {7,4,1,0};
  const int broadY[] = {0,8,24,32}, broadX[] = {14,8,8,0};
  const int *span = broad ? broadY : narrowY, *width = broad ? broadX : narrowX;
  for (int i = 0; i < 3; i++) {
    const int top = e-32+span[i], bottom = e-32+span[i+1];
    const int back = ridge + span[i]*22/32, front = ridge + span[i+1]*22/32;
    const int a = x+width[i], b = x+width[i+1];
    if (n->paved && n->count < N_LIMIT) {
      NFace(n,99,NF(x,top,top),NF(x,bottom,bottom),NF(a,top,top),NF(b,bottom,bottom));
      RelV *v = n->face[n->count-1];
      for (int j = 0; j < 4; j++) {
        v[j].id = 253;
        v[j].p[1]++; v[j].p[2]++;
      }
    }
    NFace(n,140,NF(x,top,back),NF(x,bottom,front),NF(a,top,back),NF(b,bottom,front));
    NFace(n,81,NF(a,top,back),NF(b,bottom,front),
          NP(a,32,back,a-2,top+3),NP(b,32,front,b-2,bottom+3));
  }
}
/* The span between the two gatehouses has a real opening. The wall
 * follows a segmented arch with a vaulted underside and a clear floor. */
static void NArch(Narshe *n, int a, int e)
{
  const int z = e+48, rear = z-16;
  const int edge[7] = {0,4,12,24,36,44,48}, rise[7] = {0,9,15,17,15,9,0};
  NBed(n,a,a+48,e-32,e-32,e+31);
  NRoof(n,a,a+48,e+8,z,40);
  for (int i = 0; i < 6; i++) {
    const int l = a+edge[i], r = a+edge[i+1], h = rise[i], k = rise[i+1];
    NFace(n,123, NF(l,e+8,z), NF(l,z-h,z), NF(r,e+8,z), NF(r,z-k,z));
    NFace(n,72, NF(l,z-h,z), NP(l,h,rear,l,z-h-6), NF(r,z-k,z), NP(r,k,rear,r,z-k-6));
    NFace(n,80, NP(l,40,rear,l,e+8), NP(l,h,rear,l,z-h), NP(r,40,rear,r,e+8), NP(r,k,rear,r,z-k));
  }
  n->arches++;
}
/* A short, capped chimney, embedded in the slope. */
static void NStack(Narshe *n, int mid, int e)
{
  const int z = e+19, a = mid-5, b = mid+5, top = e-39, base = e-18;
  NFront(n,a,b,top+2,base,z,135);
  NFace(n,150, NP(a,z-top-2,z-3,a,top), NF(a,top+2,z), NP(b,z-top-2,z-3,b,top), NF(b,top+2,z));
  for (int i = 0; i < 2; i++) {
    const int x = i ? b : a, u = x + (i ? -4 : 4);
    NFace(n,i ? 78 : 109, NF(x,top+2,z),NF(x,base,z),
          NP(x,z-top-2,z-3,u,top+2),NP(x,z-base,z-3,u,base));
  }
  NFace(n,90, NP(a,z-top-2,z-3,a,top+2),NP(a,z-base,z-3,a,base),
        NP(b,z-top-2,z-3,b,top+2),NP(b,z-base,z-3,b,base));
  n->anchors[e/8-4][mid/8-1] |= 4;
  n->stacks++;
}
/* Props use the same oblique texture coordinates as the buildings. Each
 * circular top meets its staves along a shared twelve-sided rim. */
static const int8_t n_ring[12][2] = {
  {-12,0},{-10,-6},{-6,-10},{0,-12},{6,-10},{10,-6},
  {12,0},{10,6},{6,10},{0,12},{-6,10},{-10,6}
};
static int NRad(int i, int axis, int radius)
{
  const int v = n_ring[i%12][axis]*radius;
  return (v+(v<0 ? -6 : 6))/12;
}
static void NDrum(Narshe *n, int x, int z, int h, int bottom, int rx, int rz, int cap)
{
  RelV top[12], base[12];
  for (int i = 0; i < 12; i++) {
    const int u = x+NRad(i,0,rx), d = z+NRad(i,1,rz);
    top[i] = NF(u,d-h,d);
    base[i] = NF(u,d-bottom,d);
  }
  const RelV center = NF(x,z-h,z);
  for (int i = 0; i < 12; i++) {
    const int j = (i+1)%12;
    const int light = 110 - n_ring[i][0]*2 + n_ring[i][1];
    NFace(n,light,top[i],base[i],top[j],base[j]);
    NFace(n,cap,top[i],top[j],center,center);
  }
}
static void NBarrel(Narshe *n, int x, int y)
{
  const int z = y+15;
  NBed(n,x+1,x+15,y+2,y+2,y+20);
  NShadow(n,x+2,x+13,y+18);
  NDrum(n,x+8,z,8,0,7,5,146);
  n->barrels++;
}
/* Raised pressure vessel, neck and a forward-facing inspection port.
 * Some vessels only have a painted top behind a nearer row of roofs. */
static void NBoiler(Narshe *n, int x, int y, int whole)
{
  const int mid = x+15, height = whole ? 18 : 5, z = y+13+height;
  NBed(n,x+10,x+20,y+3,y+3,y+10);
  NBed(n,x+4,x+26,y+8,y+8,y+(whole ? 38 : 24));
  if (whole) NShadow(n,x+6,x+24,y+36);
  NDrum(n,mid,z,height,0,11,7,141);
  NDrum(n,mid,z,height+8,height-1,3,2,153);
  if (whole) {
    const int out = z+10;
    const RelV center = NF(mid,y+32,out);
    for (int i = 0; i < 12; i++) {
      const int a = mid+NRad(i,0,6), b = mid+NRad(i+1,0,6);
      const int v = y+32+NRad(i,1,5), w = y+32+NRad(i+1,1,5);
      const RelV l = NF(a,v,out), r = NF(b,w,out);
      NFace(n,132,l,r,center,center);
      NFace(n,108-n_ring[i][1]*3,l,NP(a,out-v,out-6,a,v-2),r,NP(b,out-w,out-6,b,w-2));
    }
  }
  n->boilers++;
}
/* Individual members on an open metal grate or a wooden deck. These
 * are low enough to keep the feet of a crossing actor on the path. */
static void NBoard(Narshe *n, int x, int y, int w, int length, int h, int light)
{
  const int right = x+w, back = y+h, front = y+length+h;
  NFace(n,light,NF(x,y,back),NF(x,y+length,front),NF(right,y,back),NF(right,y+length,front));
  NFace(n,68,NF(x,y+length,front),NP(x,0,front,x,y+length-1),
        NF(right,y+length,front),NP(right,0,front,right,y+length-1));
  for (int i = 0; i < 2; i++) {
    const int a = i ? right : x, b = i ? right-1 : x+1;
    NFace(n,i ? 72 : 94,NF(a,y,back),NP(a,0,back,b,y),NF(a,y+length,front),NP(a,0,front,b,y+length));
  }
}
static void NGrate(Narshe *n, int x, int y)
{
  /* A dark slit from the grate supplies the recessed backing. */
  RelV a = NF(x,y,y), b = NF(x,y+16,y+16), c = NF(x+16,y,y), d = NF(x+16,y+16,y+16);
  a.t[0] = b.t[0] = c.t[0] = d.t[0] = (int16_t)(8*x+12);
  a.t[1] = b.t[1] = c.t[1] = d.t[1] = (int16_t)(8*y+28);
  a.p[1] = b.p[1] = c.p[1] = d.p[1] = 1;
  a.p[2]++; b.p[2]++; c.p[2]++; d.p[2]++;
  NFace(n,84,a,b,c,d);
  for (int i = 0; i < 16; i += 2) NBoard(n,x+i,y+1,1,13,1,145);
  NBoard(n,x,y,16,1,1,144);
  NBoard(n,x,y+7,16,1,1,137);
  NBoard(n,x,y+14,16,2,1,132);
  for (int j = y/8; j < y/8+2; j++)
    n->deck[j][x/8] = n->deck[j][x/8+1] = 1;
  n->grates++;
}
static void NWalkway(Narshe *n, int x, int y)
{
  NShadow(n,x,x+16,y+48);
  for (int row = 0; row < 3; row++) {
    const int v = y+row*16;
    for (int i = 0; i < 4; i++) NBoard(n,x+4*i,v+1,4,15,2,i & 1 ? 130 : 143);
    NBoard(n,x,v,16,1,2,109);
  }
  for (int j = y/8; j < y/8+6; j++)
    n->deck[j][x/8] = n->deck[j][x/8+1] = 2;
  n->walks++;
}
/* One shelf over the inn's door. Its face uses the painted sign and
 * the ledge and end grain use the border of the same sign. */
static void NSign(Narshe *n, int x, int y, int wall)
{
  const int front = wall+3;
  NFront(n,x,x+16,y+1,y+13,front,143);
  NFace(n,158,NP(x,front-y-1,wall,x,y),NF(x,y+1,front),
        NP(x+16,front-y-1,wall,x+16,y),NF(x+16,y+1,front));
  for (int i = 0; i < 2; i++) {
    const int u = x+16*i, v = i ? u-2 : u+2;
    NFace(n,87,NF(u,y+1,front),NF(u,y+13,front),NP(u,front-y-1,wall,v,y+1),NP(u,front-y-13,wall,v,y+13));
  }
  n->signs++;
}
static void NStreet(Narshe *n, const RelIn *in, uint32_t tile[N_ROW][N_COL], int w, int h)
{
  for (int y = 0; y+1 < h; y++) for (int x = 0; x+1 < w; x++) {
    const int a = x*8, b = y*8;
    const uint32_t *r = tile[y]+x, *s = tile[y+1]+x;
    if (n->count+96 >= N_LIMIT) { n->count = N_LIMIT; return; }
    /* The outer corners of a barrel show whatever is behind it. Match
     * its interior instead, including the snow line and wooden staves. */
    if (y+2 < h && (s[0] == 0xe9c356b8u || s[0] == 0xe2890ec8u || r[0] == 0x7a152e3fu ||
                    r[1] == 0x3e825f3bu || r[0] == 0xbb102952u) &&
        NPatternRect(in,a+2,b+4,6,4) == 0x7c64c61bu && NPatternRect(in,a+8,b+4,6,4) == 0x414faaecu &&
        NPatternRect(in,a+2,b+8,6,8) == 0x860b5662u && NPatternRect(in,a+8,b+8,6,8) == 0xcfbc47feu) {
      n->anchors[y][x] |= 2;
      NBarrel(n,a,b);
    }
    if (r[0] == 0xe37832dfu && r[1] == 0x578a6a15u &&
        s[0] == 0xa500b2feu && s[1] == 0x693dd61au) NGrate(n,a,b);
    if (x+3 < w && y+4 < h && r[1] == 0x91a4ee55u && r[2] == 0x281ee798u &&
        s[1] == 0xf60e3f04u && s[2] == 0x4a579234u) {
      const int whole = tile[y+2][x+1] == 0x60001c9bu && tile[y+2][x+2] == 0x70327cbau;
      if (y > 0 && (whole || tile[y+2][x+1] == 0x0e1f4ab1u)) NBoiler(n,a,b-8,whole);
    }
    if (y+5 < h && r[0] == 0xa268a03bu && r[1] == 0xfc391e37u &&
        s[0] == 0x926acc95u && s[1] == 0x593f91b6u &&
        tile[y+4][x] == r[0] && tile[y+4][x+1] == r[1]) NWalkway(n,a,b);
  }
}

/* The Narshe steps are eight pixels apart. The first five are the tread,
 * the last three the vertical riser. Shaded steps use the same profile. */
static int NStepTile(uint32_t t)
{
  switch (t) {
    case 0x5bb58d42u: case 0x6aa495acu:
    case 0xa4e02e82u: case 0xcafeaab2u: return 1;
    case 0x557b3e1cu: case 0xbb00f303u: return 2;
    default: return 0;
  }
}
static int NPavement(uint32_t t)
{
  return t == 0xc9000ae9u || t == 0x15398eddu || t == 0xa2270322u || t == 0x13dd90f7u;
}
static void NSteps(Narshe *n, uint32_t tile[N_ROW][N_COL], int w, int h)
{
  static int16_t bottom[N_ROW][N_COL];
  memset(bottom,0,sizeof bottom);
  for (int y = h-1; y >= 0; y--) {
    for (int x = 0; x < w;) {
      if (!NStepTile(tile[y][x])) { x++; continue; }
      const int left = x;
      int end = y+1;
      while (x < w && NStepTile(tile[y][x])) {
        if (y+1 < h && bottom[y+1][x] > end) end = bottom[y+1][x];
        x++;
      }
      /* A boiler or a grate can hide part of a step. Accept a single
       * remaining tile only under a full tread, and a staggered end
       * pair only when it touches the corner of the same flight. */
      const int above = y && (NStepTile(tile[y-1][left]) || NStepTile(tile[y-1][x-1]));
      const int corner = y && x-left >= 2 &&
        ((left >= 2 && NStepTile(tile[y-1][left-1]) && NStepTile(tile[y-1][left-2])) ||
         (x+1 < w && NStepTile(tile[y-1][x]) && NStepTile(tile[y-1][x+1])));
      if (x-left == 1 && !(above && ((left && NStepTile(tile[y-1][left-1])) ||
                                     (x < w && NStepTile(tile[y-1][x]))))) continue;
      if (end == y+1 && !above && !corner) continue;
      if (end-y > 8) end = y+8;
      for (int k = left; k < x; k++) bottom[y][k] = (int16_t)end;
    }
  }
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    if (!bottom[y][x]) continue;
    const int a = 8*x, b = a+8, row = y*8, rise = 3*(bottom[y][x]-y);
    const int z = row+rise, front = z+5;
    n->deck[y][x] = (uint8_t)rise;
    NFace(n,148,NF(a,row,z),NF(a,row+5,front),NF(b,row,z),NF(b,row+5,front));
    NFront(n,a,b,row+5,row+8,front,99);
    for (int side = 0; side < 2; side++) {
      const int k = x+(side ? 1 : -1), edge = side ? b : a, u = edge+(side ? -3 : 3);
      if (k >= 0 && k < w && bottom[y][k] == bottom[y][x]) continue;
      NFace(n,side ? 83 : 105,NF(edge,row,z),NP(edge,0,z,edge,row+8),
            NF(edge,row+5,front),NP(edge,0,front,u,row+8));
    }
    if (!y || !bottom[y-1][x]) {
      /* Join the high end to a free landing, without bending the
       * neighboring buildings, gratings or another flight of steps. */
      if (y && NPavement(tile[y-1][x]) && !n->deck[y-1][x]) {
        n->deck[y-1][x] = (uint8_t)(128+rise);
        NFace(n,127,NF(a,row-8,row-8),NF(a,row,z),NF(b,row-8,row-8),NF(b,row,z));
      } else {
        NFace(n,97,NF(a,row,z),NP(a,0,z,a,row+3),NF(b,row,z),NP(b,0,z,b,row+3));
      }
    }
    n->steps++;
  }
}

/* Signatures of exposed rock, the snowy lip and the foot of the cliff.
 * Only contiguous groups count. Keep snowfields and paths at floor level. */
static int NRock(uint32_t t)
{
  switch (t) {
    case 0x4ff4b880u: case 0x800d6821u: case 0x740a4555u:
    case 0x1b3cb3a1u: case 0x57ecc2feu: case 0x21ded498u:
    case 0xb2c27cdau: case 0x9ba3e69fu: case 0x0d59212du:
    case 0x1cf26d33u: case 0x9ed37bfdu: case 0x78b79280u: case 0x3d5486a9u:
    case 0xe9d01e07u: case 0x5c46d2bdu: case 0x72bf7e29u: case 0x1b984d92u:
    case 0x9be11671u: case 0x9b40648du: case 0x600c2110u:
    case 0x88f22fbbu: case 0x646932d5u: case 0x32156a51u:
    case 0x28c79b47u: case 0x855d71b3u: case 0x29534adcu: case 0x5cfd84ccu:
    case 0x66e4e791u: case 0x387aa0dbu: case 0xa9031faau: return 16;
    case 0xb1031d09u: case 0x707dee3cu: case 0x73d0783fu: case 0xb6b918a3u:
    case 0x85576f01u: case 0xffee4cc8u: case 0xba42d78du: case 0xa403f2f0u:
    case 0xf7455132u: case 0xe5eed8afu: case 0x15b830f1u: case 0x708e1584u:
    case 0x16bd54bcu: case 0x53ea7455u: case 0x5cf7db03u: case 0xd184a6a4u:
    case 0xe312d33au: case 0x36c59256u: case 0x7b8b5038u:
    case 0xc71ed91bu: case 0x1f27b990u: case 0x13815b51u:
    case 0x04cda7deu: case 0xe86810b2u: case 0x18f3e0e0u:
    case 0xc6556c9bu: case 0xc1a4114au: case 0xe5f70adfu: return 11;
    case 0x62102a07u: case 0x1ad009b1u: case 0xf89b95fbu: case 0xd7e4b0a5u:
    case 0x77d0e5c6u: case 0xb18334aau: case 0x14de7d28u: case 0x95af9ecdu:
    case 0x8d385c35u: case 0xbb5632d9u: case 0x0a4d0318u: case 0x00fb2c25u:
    case 0xbf37dd48u: case 0xcf60bd3bu: case 0xad0277b7u: case 0x8c5dd72au:
    case 0x902e8c69u: case 0x909d7326u: case 0x9992ae54u: case 0x087146c4u: return 6;
    default: return 0;
  }
}
static int NSnow(uint32_t t)
{
  return t == 0x3bb8b24au || t == 0x5f185e53u || t == 0x6f117a22u || t == 0xa27e7c46u;
}
static void NCliffs(Narshe *n, uint32_t tile[N_ROW][N_COL], int w, int h)
{
  /* Shared edge samples close each solid to the original floor. At the
   * rock face a drop of eight over eight has constant Z, a vertical wall.
   * Midpoints let a one-cell-wide ridge keep its volume at a bend. */
  static uint8_t rock[N_ROW+2][N_COL+2];
  uint8_t (*ht)[2*N_COL+1] = n->crag;
  memset(rock,0,sizeof rock);
  memset(ht,0,sizeof n->crag);
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
    if (!n->deck[y][x]) rock[y+1][x+1] = (uint8_t)NRock(tile[y][x]);
  /* Carry the upper shelf onto its snow cap, at most two tiles from
   * a known lip. Never spread the height across a bridge or town. */
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    const uint32_t t = tile[y][x];
    if (!NSnow(t) || n->deck[y][x]) continue;
    for (int i = 1; i <= 2; i++) {
      if ((x >= i && rock[y+1][x+1-i] == 16) || (x+i < w && rock[y+1][x+1+i] == 16) ||
          (y >= i && rock[y+1-i][x+1] == 16) || (y+i < h && rock[y+1+i][x+1] == 16)) {
        rock[y+1][x+1] = 15;
        break;
      }
    }
  }
  int cells = 0;
  for (int y = 1; y <= h; y++) for (int x = 1; x <= w; x++) {
    const int a = rock[y][x], b = rock[y][x+1], c = rock[y+1][x], d = rock[y+1][x+1];
    if (!a || !(b || c || rock[y-1][x] || rock[y][x-1])) continue;
    int i = 2*x-1, j = 2*y-1;
    ht[j][i] = (uint8_t)a;
    if (b) ht[j][i+1] = (uint8_t)((a+b)/2);
    if (c) ht[j+1][i] = (uint8_t)((a+c)/2);
    if (b && c && d) ht[j+1][i+1] = (uint8_t)((a+b+c+d)/4);
    cells++;
  }
  /* Prefer the complete architecture to a truncated ring of cliffs. */
  if (n->count + 4*cells >= N_LIMIT) return;
  /* Never fold a face back through its neighbor. Four pixels down
   * the map give us up to four pixels of vertical rock at fixed Z. */
  for (int y = 2*h-1; y >= 0; y--) for (int x = 0; x <= 2*w; x++)
    if (ht[y][x] > ht[y+1][x]+4) ht[y][x] = (uint8_t)(ht[y+1][x]+4);
  /* Ease the back of each shelf into the ground. Limit the sideways
   * stretch of a single texel while preserving a sharp, solid lip. */
  for (int y = 1; y <= 2*h; y++) {
    for (int x = 1; x <= 2*w; x++) {
      if (ht[y][x] > ht[y-1][x]+3) ht[y][x] = (uint8_t)(ht[y-1][x]+3);
      if (ht[y][x] > ht[y][x-1]+7) ht[y][x] = (uint8_t)(ht[y][x-1]+7);
    }
    for (int x = 2*w-1; x >= 0; x--)
      if (ht[y][x] > ht[y][x+1]+7) ht[y][x] = (uint8_t)(ht[y][x+1]+7);
  }
  for (int y = 0; y < 2*h; y++) for (int x = 0; x < 2*w; x++) {
    if (!ht[y|1][x|1]) continue;
    const int a = ht[y][x], b = ht[y][x+1], c = ht[y+1][x], d = ht[y+1][x+1];
    const int u = x*4, v = y*4;
    /* A snow cap has a painted light of its own. The short return to
     * ground level must not turn into a dark triangular patch of snow. */
    int light = 128;
    if (!NSnow(tile[y/2][x/2])) light += (b+d-a-c) + (c+d-a-b)*2;
    NFace(n,light,NF(u,v,v+a),NF(u,v+4,v+4+c),NF(u+4,v,v+b),NF(u+4,v+4,v+4+d));
  }
  /* Adjacent level snow shares the cap's light. The original solver's
   * contact shade otherwise draws a dark rectangle at the shelf limit. */
  n->snowAt = n->count;
  /* One quad per run of coplanar snow. Test the actual emitted shelf,
   * since an isolated cap can be discarded after the first pass. */
  for (int y = 0; y < h && n->count+1 < N_LIMIT; y++) for (int x = 0; x < w && n->count+1 < N_LIMIT;) {
    const int first = x;
    while (x < w && !ht[2*y+1][2*x+1] && n->mark[y][x] == 's' && !n->deck[y][x]) x++;
    if (first == x) { x++; continue; }
    const int a = first*8, b = y*8;
    NFace(n,128,NF(a,b,b),NF(a,b+8,b+8),NF(8*x,b,b),NF(8*x,b+8,b+8));
  }
  n->rocks = cells;
}

/* The outer pixels of an apex belong to the street, fence or house
 * behind it. Match the two inner slopes independently of that backdrop. */
static int NTip(const RelIn *in, int x, int y)
{
  return NPatternRect(in,8*x-4,8*y+3,4,5) == 0x222de000u &&
         NPatternRect(in,8*x,8*y+3,4,5) == 0x800f2526u;
}
static int NCross(uint32_t a, uint32_t b)
{
  return a == 0xa87ad2e4u && b == 0xf1329868u;
}
static int NRidge(const Narshe *n, int x, int y, int half)
{
  const int peak = y-half;
  int span = 0;
  for (int j = peak-1; j >= 0 && peak-j <= 20; j--) {
    const uint32_t a = n->pattern[j][x-1], b = n->pattern[j][x];
    if (n->mark[j][x] == '?' || (a == 0x25263b2cu && b == 0xa06b1b15u) ||
        (a == 0x2d3365c1u && b == 0x6d781c49u)) return (peak-j)*8;
    if (a != 0x08ad8b49u && a != 0x1d6a0fc2u && a != 0xcd0ab713u &&
        b != 0x2d218000u && b != 0x2cc128a1u && b != 0x81360d88u) {
      /* A cap inset into a cross wing belongs to this ridge. A visible
       * apex behind it takes precedence on a continuous slope. */
      const int cap = NCross(a,b);
      /* A pipe or an intersecting roof can interrupt the spine. Only
       * bridge a short gap if a confirmed apex ends this same run. */
      if (half == 3 && span >= 16)
        for (int k = 1; k <= 3 && j >= k; k++)
          if (n->mark[j-k][x] == '?') return (peak-j+k)*8;
      if (cap) return (peak-j)*8;
      break;
    }
    span += 8;
  }
  return span;
}
static void NMark(Narshe *n, int a, int b, int top, int end, char code)
{
  for (int y = top < 0 ? 0 : top; y < end && y < n->rows; y++)
    for (int x = a < 0 ? 0 : a; x < b && x < n->cols; x++)
      if (n->mark[y][x] != '?') n->mark[y][x] = code;
}

static int NStackBase(const uint32_t *a, const uint32_t *b)
{
  return a[0] == 0x4294a6d1u && a[1] == 0x8f9d58edu &&
         b[0] == 0xa5b6b1e5u && b[1] == 0x3f907dadu;
}
static int NTrimColumn(uint32_t tile[N_ROW][N_COL], int x, int y, int w)
{
  const uint32_t *a = tile[y], *b = tile[y+1];
  if (a[x] == 0x0e1f4ab1u && (b[x] == 0xdbe1c3bau || b[x] == 0x62f98832u)) return 1;
  for (int k = x-1; k <= x; k++) if (k >= 0 && k+1 < w) {
    if (NStackBase(a+k,b+k)) return 1;
    if (NCross(a[k],a[k+1]) && b[k] == 0xcd0ab713u && b[k+1] == 0x81360d88u) return 1;
  }
  return 0;
}
/* Six-row pitches have a repeated inset interrupting the usual eave
 * pair. Follow the unbroken back trim through gables and chimney bases.
 * Build it once, before fitting the short wings along the same street. */
static void NLongWings(Narshe *n, uint32_t tile[N_ROW][N_COL], int w, int h)
{
  for (int y = 0; y+10 <= h; y++) for (int x = 0; x < w;) {
    const int a = x;
    while (x < w && NTrimColumn(tile,x,y,w)) x++;
    if (a == x) { x++; continue; }
    if (x-a < 6) continue;
    int inset = 0;
    for (int i = a; i+1 < x; i++)
      if (tile[y+3][i] == 0x3f21bdfau && tile[y+3][i+1] == 0x93b7a947u &&
          tile[y+4][i] == 0xc83528e7u && tile[y+4][i+1] == 0x40017448u &&
          tile[y+5][i] == 0xa60b0a74u && tile[y+5][i+1] == 0xbff112f4u) inset++;
    if (!inset) continue;
    const int end = x < w && tile[y][x] == 0x1e4b26c4u && tile[y+5][x] == 0xa46c938eu ? x+1 : x;
    NMark(n,a,end,y,y+6,'w');
    NMark(n,a,end,y+6,y+10,'b');
    NWing(n,a*8,end*8,(y+6)*8,48);
    /* The stack follows the trim, not the low edge of this longer roof. */
    for (int k = a; k+1 < x; k++)
      if (NStackBase(tile[y]+k,tile[y+1]+k)) NStack(n,k*8+8,(y+4)*8);
  }
}
/* A rear pitch meets a cross wing at its raised back edge. The inner
 * ridge and the two eaves terminate against the same plane as the wing.
 * Verify every center pair so a free-standing tip cannot grow a roof. */
static void NRearSpans(Narshe *n, uint32_t tile[N_ROW][N_COL], int w, int h)
{
  for (int y = 3; y < h; y++) for (int x = 3; x+3 <= w; x++) {
    if (tile[y-1][x-1] != 0xcd0ab713u || tile[y-1][x] != 0x81360d88u) continue;
    int top = y-1;
    while (top > 0 && y-top < 16 && tile[top-1][x-1] == 0xcd0ab713u &&
           tile[top-1][x] == 0x81360d88u) top--;
    const int apex = top && n->mark[top-1][x] == '?';
    if (apex) top--;
    const int shortEnd = apex && y-top == 3 && n->mark[y][x] == 'w' &&
      tile[y][x-1] == 0x0e1f4ab1u && tile[y][x] == 0x0e1f4ab1u;
    const int longEnd = !apex && y+4 <= h && y-top >= 6 && n->mark[y][x] == 'R' &&
      NCross(tile[y][x-1],tile[y][x]) && tile[y][x-2] == 0x0e1f4ab1u &&
      tile[y][x+1] == 0x0e1f4ab1u && n->mark[top][x] == '.';
    if (!shortEnd && !longEnd) continue;
    /* The long ridge joins a 40-pixel facade. The short pitch ends
     * at the 32-pixel eaves of a six-row wing. Match their XYZ seams. */
    const int wall = longEnd ? 40 : 32;
    const int mid = x*8, b = top*8, e = y*8, z = e+wall;
    const int rise = shortEnd ? 16 : 24;
    for (int side = -1; side <= 1; side += 2) {
      const int edge = mid+side*24;
      NBed(n,side<0?edge:mid,side<0?mid:edge,side<0?b+24:b,side<0?b:b+24,e);
      NFace(n,side<0?148:108,NF(mid,b,b+wall+rise),NF(mid,e,z+rise),
            NF(edge,b+24,b+24+wall),NF(edge,e,z));
      if (longEnd) {
        NFace(n,side<0?99:77,NF(edge,b+24,b+24+wall),NF(edge,e,z),
              NP(edge,0,b+24+wall,edge-side*6,b+32),NP(edge,0,z,edge-side*6,e+8));
        /* The cross strip narrows to a point at the front gable. */
        const int l = side < 0 ? edge : mid, r = side < 0 ? mid : edge;
        NBed(n,l,r,e,e,e+24);
        const RelV end = NF(mid,e,z+rise);
        NFace(n,140,NF(edge,e,z),NF(edge,e+24,z+24),end,end);
        NMark(n,l/8,r/8,y,y+3,'w');
      }
    }
    for (int i = 0; i < 3; i++) NMark(n,x-i-1,x+i+1,top+i,y,'r');
    if (apex) { n->mark[top][x] = 'R'; n->gables++; }
    if (longEnd) {
      /* At the far end, a half-width pitch can emerge from behind
       * another facade. Only the two exposed columns carry shingles. */
      if (top >= 4 && tile[top-2][x-3] == 0x0e1f4ab1u && tile[top-2][x-2] == 0x0e1f4ab1u &&
          tile[top-1][x-3] == 0xdbe1c3bau && tile[top-1][x-2] == 0x62f98832u &&
          tile[top][x-3] == 0xdbe1c3bau && tile[top+1][x-2] == 0x08ad8b49u) {
        NBed(n,mid-24,mid-8,b-16,b-16,b+16);
        NRoof(n,mid-24,mid-8,b+16,b+48,32);
        NMark(n,x-3,x-1,top-2,top+2,'w');
        if (tile[top-4][x-2] == 0x2d3365c1u && tile[top-3][x-2] == 0x08ad8b49u) {
          const RelV peak = NF(mid-8,b-32,b+24);
          NFace(n,148,peak,NF(mid-8,b-16,b+32),NF(mid-24,b-16,b+16),NF(mid-24,b-16,b+16));
          NMark(n,x-2,x-1,top-4,top-2,'r');
        }
      }
      for (int i = 0; i < 3; i++) NMark(n,x-i-1,x+i+1,y+i,y+3,'r');
      n->mark[y][x] = 'R';
    }
  }
}

static void BuildNarshe(Narshe *n, const RelIn *in)
{
  uint32_t (*tile)[N_COL] = n->pattern;
  static uint8_t peak[N_ROW][N_COL], gate[N_ROW][N_COL];
  const int w = in->w*2, h = in->h*2;
  n->cols = n->rows = 0;
  n->snow = n->steps = n->rocks = 0;
  n->barrels = n->boilers = n->walks = n->grates = n->signs = n->flanks = 0;
  n->count = n->gables = n->wings = n->arches = n->stacks = n->paved = 0;
  if ((in->map != 0x13 && in->map != 0x14 && in->map != 0x20) ||
      w < 8 || h < 12 || w > N_COL || h > N_ROW) return;
  n->cols = w; n->rows = h;
  memset(n->mark,'.',sizeof n->mark);
  memset(n->anchors,0,sizeof n->anchors);
  memset(n->deck,0,sizeof n->deck);
  memset(peak,0,sizeof peak);
  memset(gate,0,sizeof gate);
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) tile[y][x] = NPatternRect(in,8*x,8*y,8,8);
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    uint32_t t = tile[y][x];
    if (NSnow(t)) n->mark[y][x] = 's';
    else if (NRock(t)) n->mark[y][x] = 'c';
    else if (NStepTile(t)) n->mark[y][x] = 't';
    else if (NPavement(t)) n->mark[y][x] = 'p';
    if (x && NTip(in,x,y)) {
      n->anchors[y][x] |= 1;
      n->mark[y][x] = '?';
    }
  }
  /* The east building is on snow. Sample both materials before placing
   * any roofs. Each patch is a full 16-pixel repeat in world phase. */
  /* The same street pattern has a shadow palette under bridges.
   * Prefer the exposed version for gaps uncovered by parallax. */
  int brightest = -1, samples = 0;
  for (int y = 0; y+1 < h && !(samples >= 32 && n->snow); y++) for (int x = 0; x+1 < w; x++) {
    const uint32_t *r = tile[y]+x, *t = tile[y+1]+x;
    const int street = samples < 32 && r[0] == 0xc9000ae9u && r[1] == 0x15398eddu &&
                       t[0] == 0xa2270322u && t[1] == 0x13dd90f7u;
    const int snow = !n->snow && r[0] == 0xa27e7c46u && r[1] == 0x6f117a22u &&
                     t[0] == 0x3bb8b24au && t[1] == 0x5f185e53u;
    if (!street && !snow) continue;
    if (street) {
      int brightness = 0;
      samples++;
      for (int j = 1; j < 16; j += 4) for (int i = 1; i < 16; i += 4) {
        int front;
        const uint32_t color = ReliefDot(in,x*8+i,y*8+j,&front);
        brightness += (int)((color&255)+((color>>8)&255)+((color>>16)&255));
      }
      if (brightness <= brightest) continue;
      brightest = brightness;
    }
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) {
      int front;
      n->paving[16*snow+((8*y+j)&15)][(8*x+i)&15] = ReliefDot(in,8*x+i,8*y+j,&front);
    }
    if (snow) n->snow = 1;
    else n->paved = 1;
  }
  NLongWings(n,tile,w,h);
  /* Each key is a ridge or trim at a known offset from the eaves. */
  for (int y = 5; y+6 <= h; y++) for (int x = 2; x+2 <= w; x++) {
    const uint32_t *u = tile[y-2]+x, *v = tile[y-1]+x;
    if (u[-1] == 0x79e46f2au && u[0] == 0x1b1ed4a7u &&
        v[-1] == 0x01a59d07u && v[0] == 0xc151934fu) peak[y][x] = 2;
    if (x >= 3 && x+3 <= w && u[-1] == 0x4b0c8702u && u[0] == 0x21c262f2u &&
        ((u[-2] == 0x79e46f2au && u[1] == 0x1b1ed4a7u &&
          tile[y-3][x-1] == 0xd0bd1a43u && tile[y-3][x] == 0xb20ed5d5u) ||
         (v[-2] == 0x01a59d07u && (v[1] == 0xc151934fu ||
          (x >= 5 && v[-1] == 0x5ad9d6d1u && tile[y+1][x-5] == 0x6fa36347u))))) peak[y][x] = 3;
  }
  for (int y = 5; y+6 <= h; y++) {
    for (int x = 2; x+12 <= w; x++)
      if (peak[y][x] == 2 && peak[y][x+10] == 2 &&
          tile[y][x+3] == 0xa4fd9c4bu && tile[y][x+6] == 0xa4fd9c4bu) {
        gate[y][x] = gate[y][x+10] = 1;
        NMark(n,x+2,x+8,y-4,y+1,'w');
        NMark(n,x+2,x+8,y+1,y+6,'a');
        NArch(n,(x+2)*8,y*8);
      }
    for (int x = 2; x+2 <= w; x++) if (peak[y][x]) {
      const int half = peak[y][x];
      int span = NRidge(n,x,y,half);
      /* The matched gate towers share a 48-pixel ridge even when a
       * chimney effect masks the upper half of one in the field page. */
      if (gate[y][x] && span < 48) span = 48;
      if (span < 16) span = 16;
      if (span > (y-half)*8) span = (y-half)*8;
      const int flank = half == 3 && x >= 5 &&
        tile[y+1][x-5] == 0x6fa36347u && tile[y+1][x-4] == 0x01a59d07u;
      const int right = half == 3 && x+5 <= w &&
        tile[y+1][x+4] == 0x1b1ed4a7u && tile[y+1][x+3] == 0xc151934fu;
      const int inn = half == 3 && y+8 <= h &&
        tile[y+4][x-3] == 0x5341e66fu && tile[y+4][x-2] == 0x40b41697u;
      const int height = inn ? 64 : gate[y][x] ? 48 : 40;
      const int top = y-half-span/8;
      NMark(n,x-half-2*flank,x+half+2*right,y,y+height/8,'b');
      /* Continue the roof across both outer bays, even where its point
       * meets another house. Keep the sloping silhouette in the report. */
      for (int side = -1; side <= 1; side += 2) if (side < 0 ? flank : right) {
        for (int k = 0; k < 2; k++) {
          const int a = side < 0 ? x-half-1-k : x+half+k;
          NMark(n,a,a+1,top+half+k,y+k+1,'r');
        }
      }
      for (int i = -half; i < half; i++) {
        const int rise = i < 0 ? -i-1 : i;
        NMark(n,x+i,x+i+1,top+rise,y,'r');
      }
      n->mark[top][x] = 'R';
      NGable(n,x*8,y*8,half*8,height,span,flank,right);
      if (inn) NSign(n,x*8-24,y*8+32,y*8+height);
    }
    /* Merge continuous eaves into one wing, independent of tile seams. */
    for (int x = 0; x+1 < w;) {
      int begin = x;
      while (x+1 < w && tile[y-1][x] == 0xa46c938eu && tile[y-1][x+1] == 0xd59386d9u &&
             tile[y-2][x] == 0xdbe1c3bau && tile[y-2][x+1] == 0x62f98832u) x += 2;
      if (begin == x) { x++; continue; }
      /* A strip of ordinary shingles is also used above the arch. It
       * belongs to the connecting roof, never a wall across the street. */
      int bridge = 0;
      for (int k = begin-7; k <= begin-2; k++)
        if (k >= 0 && k+10 < w && gate[y][k] && gate[y][k+10]) bridge = 1;
      if (bridge || n->mark[y-1][begin] == 'w') continue;
      if (begin >= 2 && tile[y-1][begin-2] == 0x0b61dc45u && tile[y-1][begin-1] == 0xd6ba034fu) begin -= 2;
      int span = 32;
      for (int k = begin; k < x; k++) {
        if (tile[y-3][k] == 0x0e1f4ab1u) { span = 24; break; }
        if (tile[y-4][k] == 0x0e1f4ab1u) break;
        if (tile[y-5][k] == 0x0e1f4ab1u) { span = 40; break; }
      }
      /* A cropped half bay at a cliff still belongs to the same roof. */
      const int end = x < w && (tile[y-1][x] == 0xaa9cc483u || tile[y-1][x] == 0x77309929u ||
                       tile[y-1][x] == 0xa46c938eu) ? x+1 : x;
      const int seam = y-span/8;
      NMark(n,begin,end,seam,y,'w');
      NMark(n,begin,end,y,y+4,'b');
      NWing(n,begin*8,end*8,y*8,span);
      if (span == 32 && end < w && tile[y-4][end] == 0x03cc0a24u &&
          tile[y-3][end] == 0xa23a5ebfu) NCliffEnd(n,end*8,y*8,0);
      if (span == 32 && end+1 < w && tile[y-4][end] == 0x0e1f4ab1u &&
          tile[y-4][end+1] == 0x1e4b26c4u && tile[y-3][end] == 0x62f98832u &&
          tile[y-2][end] == 0x62f98832u && tile[y-1][end-1] == 0x77309929u) {
        NCliffEnd(n,end*8,y*8,1);
        NMark(n,end,end+1,y-4,y,'w');
      }
      /* Fill the triangular valley between the trim and a neighboring
       * gable. Continue the wing plane underneath the diagonal seam. */
      if (span == 32 && end+3 < w && tile[y-4][end] == 0x0e1f4ab1u &&
          tile[y-4][end+1] == 0x0e1f4ab1u && tile[y-3][end] == 0xdbe1c3bau &&
          NCross(tile[y-4][end+2],tile[y-4][end+3])) {
        const int u = end*8, v = (y-4)*8, ridge = v+42;
        const RelV corner = NF(u+16,v,ridge);
        NBed(n,u,u+16,v,v,v+16);
        NFace(n,140,NF(u,v,ridge),NF(u,v+16,ridge+11),corner,corner);
        NMark(n,end,end+1,y-4,y-3,'w');
      }
      if (span == 32 && begin+1 < w && tile[y-5][begin] == 0xdbe1c3bau &&
          tile[y-5][begin+1] == 0x72ed4e87u && tile[y-4][begin] == 0xdbe1c3bau) {
        const int a = begin*8, v = (y-4)*8;
        NBed(n,a,a+16,v-8,v,v);
        const RelV corner = NF(a+16,v,v+42);
        NFace(n,134,NF(a,v-8,v+37),NF(a,v,v+42),corner,corner);
        NMark(n,begin,begin+1,y-5,y-4,'w');
      }
      for (int k = begin; k+1 < x; k++)
        if (NStackBase(tile[y-4]+k,tile[y-3]+k)) NStack(n,k*8+8,y*8);
    }
  }
  NRearSpans(n,tile,w,h);
  /* A cropped gable along the north boundary still has a complete
   * fascia. Clip the slopes at row zero. Never sample the opposite rim. */
  if (h >= 6) for (int x = 3; x+3 <= w; x++) {
    if (tile[0][x-1] != 0x4b0c8702u || tile[0][x] != 0x21c262f2u ||
        tile[1][x-2] != 0x01a59d07u || tile[1][x+1] != 0xc151934fu ||
        tile[2][x-2] != 0xa811f72cu || tile[2][x] != 0xa811f72cu) continue;
    const int mid=x*8, a=mid-24, b=mid+24;
    NBed(n,a,b,0,0,48);
    NWalls(n,a,b,16,48,32);
    NFace(n,125,NF(a,16,48),NF(mid-8,0,48),NF(b,16,48),NF(mid+8,0,48));
    for (int side = -1; side <= 1; side += 2) {
      const int edge=mid+24*side;
      const RelV front=NF(edge,16,48);
      NFace(n,side<0?148:108,NF(edge,0,32),front,NF(mid+8*side,0,48),front);
    }
    NMark(n,x-3,x+3,0,2,'r');
    NMark(n,x-3,x+3,2,6,'b');
  }
  /* Six-bay connector with a narrow fascia and a recessed opening.
   * Leave the original passage below the two courses of masonry open. */
  for (int y = 5; y+2 <= h; y++) for (int x = 0; x+6 <= w; x++) {
    if (tile[y-1][x] != 0x435a3c07u || tile[y-1][x+5] != 0x435a3c07u) continue;
    int bands = 0;
    for (int k = x+1; k < x+5; k++)
      bands += tile[y-1][k] == 0xa4fd9c4bu && tile[y-5][k] == 0x0e1f4ab1u;
    if (bands != 4) continue;
    const int a = 8*x, e = 8*y, z = e+24;
    NMark(n,x,x+6,y-5,y,'w');
    NMark(n,x,x+6,y,y+2,'b');
    NBed(n,a,a+48,e-40,e-40,e+16);
    NRoof(n,a,a+48,e,z,40);
    NFront(n,a,a+48,e,e+16,z,124);
    n->wings++;
  }
  /* Some north-facing ridges disappear into the back of a lower
   * cross wing. Their front gable is hidden. Stop at the joining roof
   * and leave the existing wall, chimney and road below it alone. */
  for (int y = 0; y+4 < h; y++) for (int x = 3; x+3 <= w; x++) {
    if (n->mark[y][x] != '?') continue;
    for (int j = y+4; j < h && j <= y+10; j++) {
      if (tile[j][x-1] != 0xcd0ab713u || tile[j][x] != 0x81360d88u ||
          j+1 >= h || n->mark[j+1][x] != 'w') continue;
      const int mid = x*8, e = (j+1)*8, back = y*8, z = e+32+32/3;
      /* On the standard four-row wing, meet the raised trim at all
       * three corners. A peaked edge here exposes a wedge of ground
       * between the two roofs as the camera pans. */
      for (int side = -1; side <= 1; side += 2) {
        int edge = mid+side*24;
        NBed(n,side<0?edge:mid,side<0?mid:edge,side<0?back+22:back-2,side<0?back-2:back+22,e);
        NFace(n,side<0?148:108,NF(mid,back,back+56),NF(mid,e,z),
              NF(edge,back+24,back+56),NF(edge,e,z));
      }
      for (int k = 0; k < 3; k++) NMark(n,x-1-k,x+1+k,y+k,j+1,'r');
      n->mark[y][x] = 'R';
      n->gables++;
      break;
    }
  }
  n->propsAt = n->count;
  NStreet(n,in,tile,w,h);
  n->stairsAt = n->count;
  NSteps(n,tile,w,h);
  n->cliffsAt = n->snowAt = n->count;
  NCliffs(n,tile,w,h);
  /* Fall back to the uninterrupted page instead of a partial solid. */
  if (n->count == N_LIMIT) n->count = 0;
}
/* Optional map survey. No ROM bytes, texture pixels or actor data. */
static int NReport(FILE *out, const Narshe *n, int map, int geometry)
{
  if (!n->cols || !n->rows) return 0;
  fprintf(out,"{\"format\":\"narshe-1\",\"map\":%d,\"width\":%d,\"height\":%d,\n",map,n->cols,n->rows);
  fprintf(out,"\"gables\":%d,\"wings\":%d,\"arches\":%d,\"stacks\":%d,\"steps\":%d,\"rocks\":%d,\"faces\":%d,\n",
          n->gables,n->wings,n->arches,n->stacks,n->steps,n->rocks,n->count);
  fputs("\"marks\":[\n",out);
  for (int y = 0; y < n->rows; y++)
    fprintf(out,"\"%.*s\"%s\n",n->cols,n->mark[y],y+1<n->rows ? "," : "");
  fputs("],\"tiles\":[\n",out);
  for (int y = 0; y < n->rows; y++) {
    fputc('"',out);
    for (int x = 0; x < n->cols; x++) fprintf(out,"%08x",(unsigned)n->pattern[y][x]);
    fprintf(out,"\"%s\n",y+1<n->rows ? "," : "");
  }
  fputs("],\n\"anchors\":[",out);
  int comma = 0;
  for (int y = 0; y < n->rows; y++) for (int x = 0; x < n->cols; x++) {
    if (!n->anchors[y][x]) continue;
    fprintf(out,"%s[%d,%d,%d]",comma ? "," : "",x,y,(int)n->anchors[y][x]);
    comma = 1;
  }
  fputs("]",out);
  /* Optional survey of the actual mesh. Export only the surface category,
   * light and four XYZ corners in eighth-pixels. Never emit UVs or colors. */
  if (geometry && n->count) {
    fputs(",\n\"mesh\":[",out);
    for (int i = 0; i < n->count; i++) {
      int kind = i < n->propsAt ? 0 : i < n->stairsAt ? 1 :
                 i < n->cliffsAt ? 2 : i < n->snowAt ? 3 : 4;
      const RelV *v = n->face[i];
      if (v->id == 252 || v->id == 253) kind = 5;
      fprintf(out,"%s[%d,%d",i ? ",\n" : "",kind,(int)v->light);
      for (int k = 0; k < 4; k++)
        fprintf(out,",%d,%d,%d",(int)v[k].p[0],(int)v[k].p[1],(int)v[k].p[2]);
      fputc(']',out);
    }
    fputc(']',out);
  }
  fputs("}\n",out);
  return !ferror(out);
}
#endif

static int SDLCALL ReliefWork(void *p)
{
#ifdef __SWITCH__
  svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);     /* as for the world map's model */
  svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
#endif
  const Uint32 t0 = SDL_GetTicks();
  Relief *r = p;
  ReliefKinds(r, &s_look_next);
  r->rock = FieldRock(s_look_next.set);
  r->level = FieldBuilt(s_look_next.set);
  if (r->level) r->rock = 0;
  FieldFixes(r, s_look_next.map);
  ReliefMouths(r, &s_look_next);
  ReliefLook(r, &s_look_next);
  ReliefSolve(r);
  ReliefObjects(r, &s_look_next);
#ifdef _WIN32
  BuildNarshe(&s_town_next, &s_look_next);
#endif
  fprintf(stderr, "[voxel] field %d ready in %u ms: %d quads%s\n", s_look_next.map, (unsigned)(SDL_GetTicks() - t0), r->quads, r->lost ? ", some lost" : "");
  SDL_AtomicSet(&s_rel_done, 1);
  return 0;
}
static void ReliefTake(void)
{
  if (s_rel_thread) SDL_WaitThread(s_rel_thread, NULL);
  s_rel_thread = NULL;
  RelV *old = s_rel.v;                                     /* the graphics card has its own copy */
  s_rel = s_rel_next;
  s_rel_next.v = old;
  s_rel_map = s_look_next.map;
#ifdef _WIN32
  /* Publish the model with the map that supplied its UVs. */
  s_town = s_town_next;
  if (s_rel_map == 0x13 || s_rel_map == 0x14 || s_rel_map == 0x20)
    fprintf(stderr, "[narshe] map %d: %d gables, %d wings, %d arches, %d chimneys, %d extended roofs, %d signs, %d barrels, %d boilers, %d grates, %d walkways, %d stair tiles, %d cliff tiles, %d faces\n",
            s_rel_map, s_town.gables, s_town.wings, s_town.arches, s_town.stacks, s_town.flanks, s_town.signs,
            s_town.barrels, s_town.boilers, s_town.grates, s_town.walks, s_town.steps, s_town.rocks, s_town.count);
#endif
  s_rel_new = 1;
}
static void FieldRelief(void)
{
  static int waiting;                                      /* changed again while the last was being worked out */
  if (s_rel_thread) { if (SDL_AtomicGet(&s_rel_done)) ReliefTake(); }
  if (FieldLook()) waiting = 1;
  if (!waiting || s_rel_thread || s_look.w > REL_W || (s_rel_new && s_rel_map == s_fl.map && !s_rel.keep)) return;
  waiting = 0;
  memcpy(&s_look_next, &s_look, sizeof s_look);
  memcpy(s_look_next.vram, g_ppu->vram, 0x10000);
  memcpy(s_look_next.vram + 0x8000, g_ppu->vram, 32);
  SDL_AtomicSet(&s_rel_done, 0);
#if SNESRECOMP_SDL3
  if (!s_wait) s_rel_thread = SDL_CreateThread(ReliefWork, "relief", &s_rel_next);
#else
  if (!s_wait) s_rel_thread = SDL_CreateThreadWithStackSize(ReliefWork, "relief", 1 << 18, &s_rel_next);
#endif
  if (!s_rel_thread) { ReliefWork(&s_rel_next); ReliefTake(); }
}
#ifdef _WIN32
/* A single sheet for all painted scenery. The relief solver still supplies
 * elevations, but a roof no longer splits into independently projected strips.
 * Only heights are filtered. The pixels come from the intact field page. */
enum { SURF_W = REL_W * 2, SURF_H = REL_H * 2, SURF_ID = 254 };
static int s_surface_default = 1, s_surface_on;
static struct {
  float height[SURF_H][SURF_W];
  RelV mesh[SURF_H * SURF_W][4];
  int start[REL_CW * REL_CH + 1], count;
} s_surface;

/* A bounded grade keeps the projected surface from folding at a tall edge.
 * Sweep twice in each direction so the bound also holds across a map wrap. */
static void SurfaceSlope(float *line, int n)
{
  for (int i = 0; i < 2 * n; i++) {
    const int j = i % n;
    line[j] = fminf(line[j], line[(j + n - 1) % n] + 5);
  }
  for (int i = 2 * n - 1; i >= 0; i--) {
    const int j = i % n;
    line[j] = fminf(line[j], line[(j + 1) % n] + 5);
  }
}
static void BuildSurface(const Relief *r)
{
  static float cell[SURF_H][SURF_W], rise[SURF_H][SURF_W];
  static uint8_t light[SURF_H][SURF_W];
  const int w = 2 * r->w, h = 2 * r->h;
  float (*z)[SURF_W] = s_surface.height;
  s_surface.count = 0;
  if (w <= 0 || h <= 0 || w > SURF_W || h > SURF_H) return;
  memset(rise, 0, sizeof rise);
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    const float top = r->hi[y/2][x/2], bottom = r->lo[y/2][x/2];
    cell[y][x] = r->rock ? ReliefSkin(r, x * 8.f + 4, y * 8.f + 4)
                         : top + (bottom - top) * (y & 1 ? .75f : .25f);
  }
  /* Average elevations only where a front actually covers the painting.
   * Exclude artificial sides, door interiors and hidden replacement floors. */
  for (int i = 0; i < r->quads; i++) {
    const RelV *v = r->v + 4 * i;
    if (!v->id || v->id >= 253) continue;
    const int x0 = v[0].t[0] / 8, x1 = v[3].t[0] / 8;
    const int y0 = v[0].t[1] / 8, y1 = v[3].t[1] / 8;
    if (x0 < 0 || y0 < 0 || x1 > 8*w || y1 > 8*h || y1 <= y0) continue;
    for (int y = y0 | 1; y < y1; y += 2) {
      const float t = (y + .5f - y0) / (y1 - y0);
      const float up = (v[0].p[1] + t * (v[1].p[1] - v[0].p[1])) / 8;
      for (int x = x0 | 1; x < x1; x += 2) {
        if (g_relief_dots[y][x][0] != v->id) continue;
        rise[y/8][x/8] += fminf(48, fmaxf(0, up - cell[y/8][x/8])) / 16;
      }
    }
  }
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
    cell[y][x] = fminf(72, fmaxf(-72, cell[y][x] + .75f * rise[y][x]));
  /* Average the four cells that share a vertex, then smooth the slope. */
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    const int a = (x+w-1)%w, b = (y+h-1)%h;
    z[y][x] = .25f * (cell[y][x] + cell[y][a] + cell[b][x] + cell[b][a]);
  }
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
    cell[y][x] = .5f*z[y][x] + .25f*(z[y][(x+w-1)%w] + z[y][(x+1)%w]);
  for (int x = 0; x < w; x++) {
    float col[SURF_H];
    for (int y = 0; y < h; y++)
      col[y] = .5f*cell[y][x] + .25f*(cell[(y+h-1)%h][x] + cell[(y+1)%h][x]);
    SurfaceSlope(col, h);
    /* Use the same tie direction above and below zero to keep the bound. */
    for (int y = 0; y < h; y++) z[y][x] = floorf(col[y]*8 + .5f) / 8;
  }
  for (int y = 0; y < h; y++) SurfaceSlope(z[y], w);
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
    const float dx = z[y][(x+1)%w] - z[y][(x+w-1)%w];
    const float dy = z[(y+1)%h][x] - z[(y+h-1)%h][x];
    light[y][x] = (uint8_t)lrintf(128 + dx * 1.25f + dy * .65f);
  }
  /* Retain the existing draw order by chunk. Wrapped copies share exactly
   * the same heights and lighting at their common boundary. */
  const int step = REL_CHUNK * 2;
  for (int cy = 0; cy < REL_CH; cy++) for (int cx = 0; cx < REL_CW; cx++) {
    s_surface.start[cy*REL_CW+cx] = s_surface.count;
    for (int y = cy*step; y < (cy+1)*step && y < h; y++)
      for (int x = cx*step; x < (cx+1)*step && x < w; x++) {
        RelV *quad = s_surface.mesh[s_surface.count++];
        for (int k = 0; k < 4; k++) {
          const int a = x + (k >> 1), b = y + (k & 1);
          const int16_t up = (int16_t)(z[b%h][a%w] * 8);
          const int16_t u = (int16_t)(a*64), v = (int16_t)(b*64);
          quad[k] = (RelV){{u, up, (int16_t)(v + up)}, {u,v}, light[b%h][a%w], SURF_ID};
        }
      }
  }
  s_surface.start[REL_CW*REL_CH] = s_surface.count;
}
/* Match the two triangles in the index buffer, including the diagonal. */
static float SurfaceHeight(float x, float y)
{
  const int w = 2*s_rel.w, h = 2*s_rel.h;
  const float u = x/8, v = y/8;
  const int i = (int)floorf(u), j = (int)floorf(v);
  const int a = (i%w+w)%w, b = (j%h+h)%h, c = (a+1)%w, d = (b+1)%h;
  const float fx = u - i, fy = v - j;
  const float (*z)[SURF_W] = s_surface.height;
  if (fx + fy <= 1) return (1-fx-fy)*z[b][a] + fx*z[b][c] + fy*z[d][a];
  return (fx+fy-1)*z[d][c] + (1-fy)*z[b][c] + (1-fx)*z[d][a];
}
#endif
static float FieldHeight(float x, float y)                 /* of the ground drawn there */
{
#ifdef _WIN32
  if (s_surface_on) return SurfaceHeight(x, y);
#endif
  if (s_rel.rock) return ReliefSkin(&s_rel, x - floorf(x / (float)(s_rel.w * 16)) * (float)(s_rel.w * 16), y - floorf(y / (float)(s_rel.h * 16)) * (float)(s_rel.h * 16));
  const int tx = (int)floorf(x / 16) & (s_rel.w - 1), ty = (int)floorf(y / 16) & (s_rel.h - 1);
  for (int d = 0; d < 5; d++) for (int s = 1; s >= -1; s -= 2) {       /* a foot behind a wall: the floor near it */
    const int Y = ty + d * s;
    if (Y >= 0 && Y < s_rel.h && s_rel.kind[Y][tx] == REL_FLOOR) return s_rel.lo[Y][tx];
  }
  return s_rel.lo[ty][tx];
}

/* After each game frame. Returns 1 while on such a map. */
#ifdef _WIN32
static int s_reentry;
static unsigned s_reentry_start;
static int FieldCurtain(void)
{
  /* Bail out quickly on a skipped capture or unsupported transition. */
  if (!s_reentry || s_frame-s_reentry_start > 5 || !s_in_field) {
    s_reentry = 0;
    return 0;
  }
  s_fl.hide = 1;
  return 1;
}
#endif
static int FieldFrame(void)
{
  const int in = s_fld_on && !s_fld_failed && SnesOpenGLScene && QolVoxelAvailable() && !QolWidescreenEnabled() && InField();
  if (!in) { s_fc.thrift = s_fc.redraw = s_fc.seen = s_fl.valid = s_fl.tick = 0; return 0; }
#ifdef _WIN32
  if (s_stage_return) {
    s_stage_return = 0;
    s_reentry = s_frame-s_stage_last <= 120 && s_rel_map == (R16(F_MAP)&0x1ff) &&
                s_town.count && s_models_default && s_surface_default && s_straight_default;
    s_reentry_start = s_frame;
    s_fc.seen = s_fl.valid = 0;
    s_fl.tick = 0;
  }
#endif
  PpuLineLayersHook = FieldLine;
  PpuLineWantedHook = FieldWants;
  s_fl.tick++;
  return 1;
}
/* How the picture's colours compare with the map's own: fades, mist, night. */
static uint8_t s_dim[REL_H][REL_W];                        /* 255: a tile of a room the old screen shows nothing of */
static int s_dim_new;
static void FieldPage(void)
{
  const int dx = s_fl.x2 - s_fl.x, dy = s_fl.y2 - s_fl.y;
  float mine[3] = {1, 1, 1}, theirs[3] = {1, 1, 1}, off = 0, all = 1;
  static uint8_t c0[200][3], c1[200][3];
  int n = 0, bare = 0, apart = 0;
  for (int y = 12; y < 216; y += 17) for (int x = 13; x < 246; x += 19) {
    if (n >= 200 || s_fc.flat[y] || s_fc.full[y][x] >> 24 != NOBODY) continue;
    /* A bright, animated plume is not a change in the town's lighting. */
#ifdef _WIN32
    if ((s_fl.map == 0x13 || s_fl.map == 0x14 || s_fl.map == 0x20) &&
        (s_fx[y].flags & 128) && !(s_fc.bg[y][x] >> 24)) continue;
#endif
    const uint32_t a = FieldDot(s_fl.x + x, s_fl.y + y, dx, dy), b = s_fc.full[y][x];
    if (!a) { bare++; continue; }
    for (int k = 0; k < 3; k++) { c0[n][k] = (uint8_t)(a >> k * 8); c1[n][k] = (uint8_t)(b >> k * 8); mine[k] += c0[n][k]; theirs[k] += c1[n][k]; }
    if (s_fc.lit == 15 && (a ^ b) & 0xFFFFFF && !s_fc.odd[y >> 4]) { s_fc.odd[y >> 4] = 8; apart++; }
    n++;
  }
  /* Behind the layers there is one plain colour. Where the game lets it be seen
   * (a sky), it goes on; else it was never meant to be. */
  s_fl.back = bare > 6 ? s_look.rgb[0] : s_rel.nothing;
  float g[3];
  for (int k = 0; k < 3; k++) { g[k] = theirs[k] / mine[k]; if (g[k] > 2) g[k] = 2; }
  for (int i = 0; i < n; i++) for (int k = 0; k < 3; k++) { off += fabsf(c0[i][k] * g[k] - c1[i][k]); all += c1[i][k]; }
  const float bad = off / all, conf = bad < .18f ? 1 : bad > .5f ? 0 : (.5f - bad) / .32f;
  for (int k = 0; k < 3; k++) s_fl.gain[k] = g[k];
  static int settled;                                      /* the first picture with light in it decides */
  if (s_fl.fresh) settled = 0;
  if (all > n * 3 * 4) { s_fl.conf = settled ? s_fl.conf + (conf - s_fl.conf) * .15f : conf; settled = 1; }
  else if (!settled) s_fl.conf = 0;
  s_fc.redraw = settled && s_fl.conf < .9f;                /* mist: what is behind people has to be drawn */
  /* Where memory gives the very same colours, most lines need no painting. All
   * of them are, now and then, to see whether that still holds everywhere. */
  static int left;
  const int whole = !s_fc.thrift;
  /* Full rows keep the original PPU colours on adjacent lines during scroll. */
  int same = !s_fld_full_rows && s_fc.lit == 15 && !s_fc.redraw && !s_fl.fresh && n + bare > 60 && !apart && SnesOpenGLSceneShown;
  if (s_fl.fresh) memset(s_fc.odd, 0, sizeof s_fc.odd);
  if (same && whole) {
    uint8_t odd[14] = {0};
    for (int y = s_fl.frame % 3; y < 224; y += 3) for (int x = 8 + s_fl.frame / 3 % 3; x < 248 && !odd[y >> 4]; x += 3) {
      if (s_fc.full[y][x] >> 24 != NOBODY || s_fc.flat[y]) continue;
      const uint32_t a = FieldDot(s_fl.x + x, s_fl.y + y, dx, dy);
      odd[y >> 4] = ((a ? a : s_look.rgb[0]) ^ s_fc.full[y][x]) & 0xFFFFFF ? 8 : 0;
    }
    int some = 0;
    for (int i = 0; i < 14; i++) { if (odd[i]) s_fc.odd[i] = 8; else if (s_fc.odd[i]) s_fc.odd[i]--; some += s_fc.odd[i] > 0; }
    same = some < 12;
  }
  /* Saved games' little pictures come from the game's own: whole once the map stops. */
  static int px, py, moved;
  const int go = px != s_fl.x || py != s_fl.y;
  px = s_fl.x; py = s_fl.y;
  if (moved && !go) same = 0;
  moved = go;
  if (!same) s_fc.thrift = 0;
  else if (whole) { s_fc.thrift = 1; left = 30; s_fc.mix[1] = s_fc.mix[0]; }
  else if (--left <= 0) s_fc.thrift = 0;
  static uint8_t near[REL_W * REL_H + 1];                  /* rooms the old screen shows */
  uint8_t now[sizeof near] = {0};
  for (int y = 24; y < 208; y += 8) for (int x = 24; x < 240; x += 8)
    now[s_rel.room[(s_fl.y + y) >> 4 & (s_rel.h - 1)][(s_fl.x + x) >> 4 & (s_rel.w - 1)]] = 1;
  now[0] = 1;
  if (!s_rel_new && !memcmp(now, near, sizeof near)) return;
  memcpy(near, now, sizeof near);
  for (int y = 0; y < s_rel.h; y++) for (int x = 0; x < s_rel.w; x++) s_dim[y][x] = near[s_rel.room[y][x]] ? 0 : 255;
  s_dim_new = 1;
}
static int FieldScroll(int a, int reg)                     /* the game's own number, with what shakes the screen */
{
  const int v = (int16_t)R16(a);
  return v + (int8_t)(reg - v);
}
/* Before showing. */
#ifdef _WIN32
static void FieldReport(const uint8_t *keys)
{
  static int held;
  int down = keys && keys[SDL_SCANCODE_M] && (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL]) && SDL_GetKeyboardFocus();
  if (!down) { held = 0; return; }
  if (held || !s_town.cols || s_rel_map != s_fl.map || !s_fc.lit || s_rel_thread) return;
  held = 1;
  char path[1100];
  QolIniPath(path,1024);
  char *leaf = strrchr(path,'\\');
  leaf = leaf ? leaf+1 : path;
  snprintf(leaf,64,"Narshe-Map-%03d.json",s_rel_map);
  FILE *out = fopen(path,"wb");
  const int geometry = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
  int ok = out && NReport(out,&s_town,s_rel_map,geometry);
  if (out && fclose(out)) ok = 0;
  fprintf(stderr,"[narshe] %s %s\n",ok ? "Wrote" : "Could not write",path);
}
/* The paper layer includes overscan below a bottom dialogue box.
 * Rows 215 and 216 can carry stale map/animation pixels. Only remove
 * that tail when an actual lower panel spans the onscreen area. */
static void FieldTrimPanel(void)
{
  if (!s_fc.flat[212] || !s_fc.flat[200] || !s_fc.flat[184]) return;
  int opaque = 0;
  for (int x = 12; x < 244; x++)
    opaque += (s_fc.ui[212][x] >> 24) != 0 && (s_fc.ui[200][x] >> 24) != 0;
  if (opaque >= 212) memset(s_fc.ui[215],0,9*sizeof s_fc.ui[0]);
}
#endif
static int FieldReady(void)
{
#ifdef _WIN32
  /* Windows already keeps all PPU rows. Hold End for a direct comparison
   * with the source frame, without touching settings or restarting the map. */
  const uint8_t *keys = snesrecomp_sdl_get_keyboard_state();
  if (keys && keys[SDL_SCANCODE_END] && SDL_GetKeyboardFocus()) return 0;
#endif
#ifdef _WIN32
  if (s_bat.tick) return 0;  /* do not replay the last field inside the battle */
  if (s_reentry && (!s_fc.seen || !s_fl.tick || !s_fc.lit ||
      !Ram()[F_SIZE] || !Ram()[F_SIZE+1])) return FieldCurtain();
#endif
  if (!s_fl.tick || !s_fc.seen) return s_fl.valid && s_fl.tick - s_fl.last < 8;
  s_fl.last = s_fl.tick;
  s_fc.seen = 0;
  FieldOwn();
  s_fl.valid = 0;
  if (!Ram()[F_SIZE] || !Ram()[F_SIZE + 1]) return 0;
  int plain = 0;
  for (int y = 0; y < 224; y += 8) plain += s_fc.mode[y] == 1;
#ifdef _WIN32
  if (s_reentry && plain < 20) return FieldCurtain();
  s_reentry = 0;
#endif
  if (plain < 20) return 0;
  s_fl.map = R16(F_MAP) & 0x1FF;
  s_fl.lit = s_fc.lit / 15.0f;
  s_fl.x = FieldScroll(F_SCROLL, s_fc.h1); s_fl.y = FieldScroll(F_SCROLL + 4, s_fc.v1) + 1;
  s_fl.x2 = FieldScroll(F_SCROLL2, s_fc.h2); s_fl.y2 = FieldScroll(F_SCROLL2 + 4, s_fc.v2) + 1;
  /* A map is loaded in the dark, in no order: look at it again once it is lit. */
  static int map = -1, dark = 1;
  s_fl.fresh = map != s_fl.map || (dark && s_fc.lit);
  if (s_fl.fresh) s_rel_key = 0;
  map = s_fl.map; dark = !s_fc.lit;
  if (s_fc.lit) FieldRelief();
  if (s_fl.hide && s_rel_map == s_fl.map) s_fl.fresh = 1;                /* its first picture */
  s_fl.hide = s_rel_map != s_fl.map;
  if (s_fc.lit && !s_fl.hide) FieldPage();
  else if (!s_fc.lit) s_fl.gain[0] = s_fl.gain[1] = s_fl.gain[2] = 0;       /* dark in the old screen: dark around it */
  if (s_rel.keep) return 0;
#ifdef _WIN32
  s_narshe_origin = s_fl.map == 0x13 || s_fl.map == 0x14 || s_fl.map == 0x20;
  FieldTrimPanel();
  FieldReport(keys);
#endif
  s_fl.valid = 1;
  s_fl.frame++;
  return 1;
}

/* ── drawing ────────────────────────────────────────────────────────────── */
#define FLD_S 1.41421356f                                  /* seen from 45 degrees, ground and fronts keep their size */
#define GLSL_FLD(...) "#version 330 core\n" #__VA_ARGS__
/* The piece of map around the old screen, flat: the game's picture where there
 * is one, else painted from its memory (tile map, drawings, colours). Beside it
 * the same without what stands: the ground a thing hides. */
static const char kPageV[] = GLSL(void main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4. - 1., 0., 1.); });
static const char kPageF[] = GLSL_FLD(
  layout(location = 0) out vec4 o; layout(location = 1) out vec4 u;
  uniform float uBacking;
  uniform sampler2D uFull; uniform sampler2D uBg; uniform usampler2D uWord; uniform usampler2D uVram; uniform sampler2D uRgb;
  uniform sampler2D uDots; uniform sampler2D uRoom; uniform usampler2D uUnder;
  uniform usampler2D uFx; uniform float uFxLight; uniform int uBuildings;
  uniform ivec2 uOrg; uniform ivec2 uWin; uniform ivec2 uFar; uniform ivec4 uSize; uniform ivec4 uChars; uniform vec4 uGain; uniform vec3 uBack; uniform int uRedraw;
  int dot4(int e, int chars, ivec2 p) {
    if ((e & 0x4000) != 0) p.x = 7 - p.x;
    if ((e & 0x8000) != 0) p.y = 7 - p.y;
    int a = (chars + (e & 1023) * 16 + p.y) & 0x7FFF; int b = 7 - p.x;
    int v = int(texelFetch(uVram, ivec2(a & 127, a >> 7), 0).r) >> b; a += 8;
    int w = int(texelFetch(uVram, ivec2(a & 127, a >> 7), 0).r) >> b;
    int c = (v & 1) | (v >> 7 & 2) | (w & 1) << 2 | (w >> 5 & 8);
    return c == 0 ? 0 : (e >> 10 & 7) << 4 | c;
  }
  vec3 rgb(int c) { return texelFetch(uRgb, ivec2(c, 0), 0).rgb; }
  int wordAt(int a) { return int(texelFetch(uVram, ivec2(a & 127, (a >> 7) & 255), 0).r); }
  /* The terrain lookup covers BG1 and BG2 only. Continue the active BG3
   * scroll into the extra border, respecting screen blocks and tile flips. */
  vec3 effect(ivec2 s, int row, ivec2 cfg, vec3 ground) {
    ivec2 p = s + ivec2(texelFetch(uFx, ivec2(0, row), 0).rg);
    int flags = cfg.y;
    int block = ((flags & 1) != 0 ? (p.x >> 8) & 1 : 0);
    if ((flags & 2) != 0 && (p.y & 256) != 0) block += 1 + (flags & 1);
    int e = wordAt(0x5800 + 1024 * block + ((p.y >> 3) & 31) * 32 + ((p.x >> 3) & 31));
    int y = (p.y & 7) ^ ((e & 0x8000) != 0 ? 7 : 0);
    int x = (p.x & 7) ^ ((e & 0x4000) != 0 ? 0 : 7);
    int bits = wordAt(cfg.x + (e & 1023) * 8 + y) >> x;
    int index = (bits & 1) | ((bits >> 7) & 2);
    if (index == 0) return ground;
    vec3 ink = rgb(((e >> 10) & 7) * 4 + index) * uFxLight;
    vec3 result = ink + ground;
    if ((flags & 8) != 0) result = (flags & 32) != 0 ? ink - ground : ground - ink;
    if ((flags & 4) != 0) result *= .5;
    return clamp(result, vec3(0.), vec3(uFxLight));
  }
  int look(ivec2 m, out int low) {
    ivec2 p = m & (uSize.xy - 1); ivec2 q = (m + uFar) & (uSize.zw - 1);
    int ea = int(texelFetch(uWord, p >> 3, 0).r); int eb = int(texelFetch(uWord, q >> 3, 0).g);
    int a = uChars.z != 0 ? dot4(ea, uChars.x, p & 7) : 0; int b = uChars.w != 0 ? dot4(eb, uChars.y, q & 7) : 0;
    bool near = a != 0 && (b == 0 || (ea & 0x2000) != 0 || (eb & 0x2000) == 0);
    low = near ? b : a; return near ? a : b;
  }
  void main() {
    ivec2 m = ivec2(gl_FragCoord.xy) + uOrg; ivec2 p = m & (uSize.xy - 1); int low; int top = look(m, low);
    bool stands = texelFetch(uDots, p, 0).r > 0.;
    vec3 c = top != 0 ? rgb(top) : uBack; vec3 g = c;
    if (stands) {
      ivec2 at = ivec2(texelFetch(uUnder, p >> 4, 0).rg); g = c * uBacking;
      if (at.x == 254) { if (low != 0) g = rgb(low); }
      else if (at.y != 255) { int o; int v = look((m & ~15) + (at - (p >> 4)) * 16 + (m & 15), o); if (v != 0) g = rgb(v); }
    }
    if (texelFetch(uRoom, p >> 4, 0).r > .5) c = g = uBack;
    vec2 f = vec2(m - uWin) + .5; vec2 e = min(f - vec2(8., 9.), vec2(248., 214.) - f); float inside = min(e.x, e.y);
    float far = clamp(-inside / 100., 0., 1.);
    vec3 k = uGain.rgb * mix(1. - smoothstep(0., .16, far), 1., uGain.a);
    c *= k; g *= k;
    vec3 stone = c;
    ivec2 s = m - uWin;
    int row = int(gl_FragCoord.y);
    ivec2 cfg = ivec2(0);
    if (uFxLight > 0.) cfg = ivec2(texelFetch(uFx, ivec2(1, row), 0).rg);
    /* Use a single composite at each pixel. Blend to the native image over
     * a short overlap, and fade before offscreen tile data can wrap around. */
    bool window = (cfg.y & 64) != 0;
    bool live = uBuildings != 0 && (cfg.y & 128) != 0 && inside > 0. && !window;
    float overlap = max(cfg.y != 0 ? 8. : 1., 1. + 22. * (1. - uGain.a));
    if (!live && cfg.y != 0 && (inside < overlap || window) && inside > -32.) {
      c = mix(c, effect(s, row, cfg, c), 1. - smoothstep(12., 32., -inside));
      if (!stands) g = c;
    }
    if (inside > 0.) {
      vec4 v = texelFetch(uFull, s, 0); int who = int(v.a * 255. + .5);
      float soft = live ? 1. : smoothstep(0., overlap, inside);
      if (who != 255 && who != 0 && uRedraw != 0) { v = texelFetch(uBg, s, 0); who = 255; }
      if (who == 253) { v = vec4(top != 0 ? rgb(top) : rgb(0), 1.); who = 255; }
      if (who == 255) { c = mix(c, window ? effect(s, row, cfg, v.rgb) : v.rgb, soft); if (!stands) g = c; }
    }
    /* On the solid map the second attachment is free. Carry the native
     * signed colour change on a shared plane across roof/sky boundaries.
     * This also prevents the side-wall UVs from repeating the smoke. */
    if (uBuildings != 0) {
      bool steam = !live && cfg.y != 0 && inside > -32. && any(notEqual(effect(s, row, cfg, stone), stone));
      /* Trust the same frame that supplied the colour. Reserve the
       * tile decoder for the outer margin and areas behind text. */
      if (live)
        steam = texelFetch(uBg, s, 0).a < .5;
      u = vec4(steam ? (128. + 127. * (c - stone)) / 255. : vec3(128./255.), steam ? 1. : 0.);
      if (steam) c = stone;
    } else u = vec4(g, 1.);
    o = vec4(c, 1.);
  });
static const char kGroundV[] = GLSL(
  layout(location = 0) in vec3 aP; layout(location = 1) in vec2 aT; layout(location = 2) in vec2 aL; uniform mat4 uVP; uniform vec4 uOff; out vec2 t; out float l; flat out float id;
  uniform int uStraight;
  void main() {
    t = aT / 8. + uOff.zw; l = aL.x / 128.; id = aL.y;
    vec3 p = aP * vec3(.125, .17677670, .17677670) + vec3(uOff.x, 0., uOff.y);
    /* One perspective plane preserves every straight line in the artwork.
     * The inferred relief still controls light and contact shadows. */
    if (uStraight != 0 && id == 254.) p = vec3(t.x, 0., t.y * 1.41421356);
    gl_Position = uVP * vec4(p, 1.);
  });
static const char kGroundF[] = GLSL_FLD(
  in vec2 t; in float l; flat in float id; out vec4 o; uniform sampler2D uTop; uniform sampler2D uLow; uniform sampler2D uDots; uniform vec2 uOrg; uniform vec3 uSize;
  uniform float uBevel; uniform int uStraight; uniform vec4 uFieldView;
  uniform sampler2D uPaving; uniform vec3 uTint; uniform sampler2D uLastFx;
  uniform ivec2 uHistoryShift;
  vec3 plume(ivec2 at) {
    vec4 ink = texelFetch(uLow, at, 0);
    vec4 above = texelFetch(uLow, at - ivec2(0,1), 0);
    vec4 below = texelFetch(uLow, at + ivec2(0,1), 0);
    /* Restrict filtering to the bottom contour. A single, unfiltered
     * history frame damps a flashing row without leaving a long trail. */
    vec3 value = ink.rgb;
    bool rim = below.a < .5 && (ink.a > .5 || above.a > .5);
    ivec2 prior = at + uHistoryShift;
    if (uFieldView.w > 1. && all(greaterThanEqual(prior,ivec2(0))) &&
        all(lessThan(prior,textureSize(uLastFx,0)))) {
      vec4 old = texelFetch(uLastFx, prior, 0);
      if (rim || (ink.a < .5 && below.a < .5 && old.a > .5))
        value = mix(value,old.rgb,.38);
    }
    if (rim) value = .65 * value + .175 * (above.rgb + below.rgb);
    return (value * 255. - 128.) / 127.;
  }
  float contact(ivec2 p) {
    vec2 mark = texelFetch(uDots, p & (ivec2(uSize.xy) - 1), 0).rg;
    return mark.r == 0. ? mark.g : 1.;
  }
  void main() {
    vec2 w = fwidth(t); float shade = l; vec3 c;
    ivec2 tilePixel = ivec2(floor(t)) & (ivec2(uSize.xy) - 1);
    vec2 i = floor(t - .5) + .5; vec2 f = t - i; vec2 q = (i + clamp((f - .5) / max(w, vec2(1e-3)) + .5, 0., 1.) - uOrg) / vec2(512., 384.);
    /* 254 is the continuous surface. The top page already includes both
     * original background layers, regardless of the inferred object mask. */
    if (id == 254.) {
      c = texture(uTop, q).rgb;
      if (uStraight != 0) {
        /* Filter the solver's cast shadow, leaving the actual pixels sharp. */
        float shadeAt = .4 * contact(tilePixel) + .15 * (
          contact(tilePixel + ivec2(2,0)) + contact(tilePixel - ivec2(2,0)) +
          contact(tilePixel + ivec2(0,2)) + contact(tilePixel - ivec2(0,2)));
        shade = (1. + (l - 1.) * .80) * mix(1., shadeAt, .72);
      }
    }
    else if (uStraight == 2 && (id == 253. || id == 252.)) {
      ivec2 patchAt = (tilePixel & 15) + ivec2(0, id == 252. ? 16 : 0);
      c = texelFetch(uPaving, patchAt, 0).rgb * uTint;
    }
    else if (uStraight == 2 && id == 0.) {
      if (any(lessThan(q, vec2(0.))) || any(greaterThan(q, vec2(1.)))) discard;
      c = texture(uTop, q).rgb;
    }
    else if (id > .5 && id < 254.5) {
      if (abs(texelFetch(uDots, tilePixel, 0).r * 255. - id) > .5) discard;
      c = texture(uTop, q).rgb;
    } else if (id < .5) c = texture(uTop, (floor(t) + .5 - uOrg) / vec2(512., 384.)).rgb;
    /* Ground and objects must wrap at the same map edge, even on small maps. */
    else { vec2 d = texelFetch(uDots, tilePixel, 0).rg; if (d.r > .99) discard; c = texture(uLow, q).rgb; shade *= d.g; }
    if (uSize.z < .5) { vec2 d = min(t, uSize.xy - t); shade *= clamp(min(d.x, d.y) / 26., 0., 1.); }
    if (uBevel > .5 && id > .5) {
      vec2 h = fract(t);
      float b1 = clamp((.2 - h.y) / max(w.y, .05) + .5, 0., 1.) - clamp((h.y - .8) / max(w.y, .05) + .5, 0., 1.);
      float b2 = clamp((.2 - h.x) / max(w.x, .05) + .5, 0., 1.) - clamp((h.x - .8) / max(w.x, .05) + .5, 0., 1.);
      c *= 1. + (b1 * .10 + b2 * .05) * clamp(1.6 - 2. * max(w.x, w.y), 0., 1.);
    }
    c *= shade;
    if (uStraight == 2 && uFieldView.w > 0.) {
      /* Invert the fixed 45-degree lens on the chimney-cap plane. */
      vec2 screen = (gl_FragCoord.xy - .5 * uFieldView.xy) * vec2(192.,-224.) / uFieldView.y;
      vec2 pos = screen * ((560. - 112. * uFieldView.z) / (560. + screen.y * uFieldView.z));
      ivec2 at = ivec2(floor(vec2(256.,200.) + pos));
      if (all(greaterThanEqual(at, ivec2(0,1))) && all(lessThan(at, ivec2(512,383))))
        c += plume(at);
    }
    o = vec4(clamp(c, 0., 1.), 1.); });
static const char kBodyV[] = GLSL(
  uniform mat4 uVP; uniform vec4 uBox; uniform vec3 uFoot; uniform float uWho; out vec2 t;
  void main() { vec2 q = vec2(gl_VertexID & 1, gl_VertexID >> 1); t = mix(uBox.xy, uBox.zw, q);
    if (uWho < 0.) {
      gl_Position = uVP * vec4(t.x + uFoot.x, uFoot.y, uFoot.z + t.y * 1.41421356, 1.);
      t = q * 2. - 1.; return;
    }
    gl_Position = uVP * vec4(t.x + uFoot.x, uFoot.y - t.y * 1.41421356, uFoot.z, 1.); });
static const char kBodyF[] = GLSL_FLD(
  in vec2 t; out vec4 o; uniform sampler2D uT; uniform float uWho;
  void main() {
    if (uWho < 0.) {
      o = vec4(0., 0., 0., .36 * (1. - smoothstep(.04, 1., dot(t, t)))); return;
    }
    vec2 i = floor(t); vec4 c = texelFetch(uT, ivec2(i), 0);
    if (abs(c.a * 255. - uWho) > .5) discard;
    o = vec4(c.rgb, 1.); });
static GLint FU(int p, const char *n) { return glGetUniformLocation(s_fld_prog[p], n); }
enum { FLD_QUADS = 16383 };                                /* in one go: what 16 bits can count */
static GLuint Table(GLenum kind, int w, int h, GLenum fmt, GLenum type)      /* read dot by dot, not as a picture */
{
  GLuint t;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexImage2D(GL_TEXTURE_2D, 0, (GLint)kind, w, h, 0, fmt, type, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  return t;
}
static void FieldInit(void)
{
  char setting[32], *end;
#ifdef _WIN32
  if (QolIniGet("FieldSurface", setting, sizeof setting))
    s_surface_default = SDL_strcasecmp(setting, "off") && SDL_strcasecmp(setting, "false") && strcmp(setting, "0");
  if (QolIniGet("NarsheBuildings", setting, sizeof setting))
    s_models_default = SDL_strcasecmp(setting, "off") && SDL_strcasecmp(setting, "false") && strcmp(setting, "0");
  if (QolIniGet("FieldStraight", setting, sizeof setting))
    s_straight_default = SDL_strcasecmp(setting, "off") && SDL_strcasecmp(setting, "false") && strcmp(setting, "0");
  fprintf(stderr, "[field] connected scenery %s, straight lines %s, hold G to compare, End for 2D\n",
          s_surface_default ? "on" : "off", s_surface_default && s_straight_default ? "on" : "off");
#endif
  if (QolIniGet("FieldPixelBevel", setting, sizeof setting))
    s_fld_bevel = !SDL_strcasecmp(setting, "on") || !strcmp(setting, "1") || !SDL_strcasecmp(setting, "true");
  if (QolIniGet("FieldPerspective", setting, sizeof setting)) {
    long n = strtol(setting, &end, 10);
    if (end != setting && !*end && n >= 0 && n <= 100) s_straight_lens = s_fld_perspective = (float)n / 100;
  }
#if defined(_WIN32) && SNESRECOMP_SDL3
  int interval = 0;
  if (SDL_GL_GetSwapInterval(&interval))
    fprintf(stderr, "[field] OpenGL swap interval %d, perspective %.0f%%, pixel bevel %s\n",
            interval, 100 * (s_surface_default && s_straight_default ? s_straight_lens : s_fld_perspective), s_fld_bevel ? "on" : "off");
#endif
  s_fld_prog[F_GROUND] = Program(kGroundV, kGroundF, "field ground");
  s_fld_prog[F_BODY] = Program(kBodyV, kBodyF, "field body");
  s_fld_prog[F_PAGE] = Program(kPageV, kPageF, "field page");
#ifdef _WIN32
  s_fld_paving = Blank(16, 32, GL_NEAREST);
  s_fld_last_fx = Blank(FLD_W, FLD_H, GL_LINEAR);
#endif
  s_fld_full = Blank(256, 224, GL_NEAREST);
  s_fld_bg = Blank(256, 224, GL_NEAREST);
  if (s_fld_full_rows) s_fld_fx = Table(GL_RG16UI, 2, FLD_H, GL_RG_INTEGER, GL_UNSIGNED_SHORT);
  s_fld_ui = Blank(256, 224, GL_LINEAR);
  s_fld_dots = Table(GL_RG8, REL_PW, REL_PH, GL_RG, GL_UNSIGNED_BYTE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  s_fld_word = Table(GL_RG16UI, 512, REL_H * 2, GL_RG_INTEGER, GL_UNSIGNED_SHORT);
  s_fld_vram = Table(GL_R16UI, 128, 256, GL_RED_INTEGER, GL_UNSIGNED_SHORT);
  s_fld_rgb = Table(GL_RGBA8, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE);
  s_fld_room = Table(GL_R8, REL_W, REL_H, GL_RED, GL_UNSIGNED_BYTE);
  s_fld_under = Table(GL_RG8UI, REL_W, REL_H, GL_RG_INTEGER, GL_UNSIGNED_BYTE);
  glGenFramebuffers(1, &s_fld_fb);
  glBindFramebuffer(GL_FRAMEBUFFER, s_fld_fb);
  for (int i = 0; i < 2; i++) {
    s_fld_page[i] = Blank(FLD_W, FLD_H, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, (GLenum)(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, s_fld_page[i], 0);
  }
  static const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
  glDrawBuffers(2, both);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) s_fld_failed = 1;
  glGenVertexArrays(1, &s_fld_vao); glGenBuffers(1, &s_fld_vbo); glGenBuffers(1, &s_fld_ebo);
  glBindVertexArray(s_fld_vao);
  uint16_t *ix = malloc(FLD_QUADS * 6 * 2);
  if (!ix) { s_fld_failed = 1; return; }
  for (int i = 0; i < FLD_QUADS; i++) for (int k = 0; k < 6; k++) ix[i * 6 + k] = (uint16_t)(i * 4 + "\0\1\2\2\1\3"[k]);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_fld_ebo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, FLD_QUADS * 12, ix, GL_STATIC_DRAW);
  free(ix);
  glBindBuffer(GL_ARRAY_BUFFER, s_fld_vbo);
  glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_SHORT, GL_FALSE, sizeof(RelV), (void *)0);
  glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_SHORT, GL_FALSE, sizeof(RelV), (void *)6);
  glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(RelV), (void *)10);
  if (s_failed) { s_failed = 0; s_fld_failed = 1; }
  s_fld_ready = 1;
}
/* Outside the original picture or behind a window, borrow the closest
 * valid map row's registers. Never use the window's own scroll or tiles.
 * Leave ordinary disabled gameplay rows alone. */
static int FieldEffectRows(FieldFx rows[FLD_H])
{
  int prev = -1, next = 9, active = 0;
  for (int i = 0; i < FLD_H; i++) {
    const int y = i - FLD_Y;
    while (next <= 213 && (next < y || !s_fx[next].flags)) {
      if (s_fx[next].flags) prev = next;
      next++;
    }
    const int inside = y >= 9 && y <= 213;
    int pick = next <= 213 && (prev < 0 || next - y < y - prev) ? next : prev;
    if (inside && !s_fc.flat[y]) pick = y;
    rows[i] = pick >= 0 ? s_fx[pick] : (FieldFx){0};
    if (rows[i].flags) {
      if (inside && s_fc.flat[y]) rows[i].flags |= 64;
      active = 1;
    }
  }
  return active;
}
/* To the graphics card, only what is not there yet. */
static void FieldUpload(void)
{
  static uint64_t key;
  static uint32_t rgb[256], held[2][224][256];
  static uint16_t vram[0x8000];
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  int upload = s_rel_new;
  const RelV *mesh = s_rel.v;
  int quads = s_rel.quads;
#ifdef _WIN32
  if (s_rel_new) {
    BuildSurface(&s_rel);
    if (s_town.paved || s_town.snow) Upload(s_fld_paving, 16, 32, (const uint8_t *)s_town.paving);
  }
  const uint8_t *keys = snesrecomp_sdl_get_keyboard_state();
  const int compare = keys && keys[SDL_SCANCODE_G] && SDL_GetKeyboardFocus();
  const int model = s_surface_default && s_straight_default && s_town.count && s_surface.count;
  const int surface = s_surface.count && (s_surface_default || compare);
  s_straight = surface && (s_surface_default ? s_straight_default != compare : s_straight_default);
  /* In town G compares the solids to Update 4 with an identical camera.
   * Outside town keep the previous surface and comparison preferences. */
  if (model) s_straight = 1;
  s_buildings = model && (s_models_default != compare);
  if (surface != s_surface_on) { s_surface_on = surface; upload = 1; }
  if (surface) { mesh = s_surface.mesh[0]; quads = s_surface.count; }
#endif
  if (upload) {
    glBindBuffer(GL_ARRAY_BUFFER, s_fld_vbo);
    const GLsizeiptr bytes = (GLsizeiptr)((size_t)quads * 4 * sizeof(RelV));
#ifdef _WIN32
    if (surface && s_town.count) {
      const GLsizeiptr extra = (GLsizeiptr)((size_t)s_town.count * sizeof s_town.face[0]);
      glBufferData(GL_ARRAY_BUFFER, bytes + extra, NULL, GL_STATIC_DRAW);
      glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, mesh);
      glBufferSubData(GL_ARRAY_BUFFER, bytes, extra, s_town.face);
    } else
#endif
      glBufferData(GL_ARRAY_BUFFER, bytes, mesh, GL_STATIC_DRAW);
  }
  if (s_rel_new) {
    glBindTexture(GL_TEXTURE_2D, s_fld_dots);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, REL_PW);
    static uint32_t rows[REL_H];
    static int wide;                                       /* a door opens: only its rows are new */
    for (int y = 0; y < s_rel.h; y++) {
      int n = 0;
      while (y + n < s_rel.h && (wide != s_rel.w || rows[y + n] != g_relief_rows[y + n])) { rows[y + n] = g_relief_rows[y + n]; n++; }
      if (n) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y * 16, s_rel.w * 16, n * 16, GL_RG, GL_UNSIGNED_BYTE, g_relief_dots[y * 16]);
      y += n;
    }
    if (wide != s_rel.w) memset(rows + s_rel.h, 0, sizeof(uint32_t) * (size_t)(REL_H - s_rel.h));
    wide = s_rel.w;
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glBindTexture(GL_TEXTURE_2D, s_fld_under);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, REL_W, REL_H, GL_RG_INTEGER, GL_UNSIGNED_BYTE, s_rel.under);
    s_rel_new = 0;
  }
  if (s_dim_new) {
    glBindTexture(GL_TEXTURE_2D, s_fld_room);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, REL_W, REL_H, GL_RED, GL_UNSIGNED_BYTE, s_dim);
    s_dim_new = 0;
  }
  if (key != s_rel_key) {
    static uint16_t word[REL_H * 2][512][2];
    key = s_rel_key;
    for (int l = 0; l < 2; l++) for (int y = 0; y < REL_H * 2; y++) for (int x = 0; x < 512; x++)
      word[y][x][l] = s_look.tile[l][(y & 1) << 9 | (x & 1) << 8 | s_look.lay[l][y >> 1][x >> 1]];
    glBindTexture(GL_TEXTURE_2D, s_fld_word);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, REL_H * 2, GL_RG_INTEGER, GL_UNSIGNED_SHORT, word);
  }
  if (memcmp(rgb, s_look.rgb, sizeof rgb)) {
    memcpy(rgb, s_look.rgb, sizeof rgb);
    glBindTexture(GL_TEXTURE_2D, s_fld_rgb);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
  }
  /* Drawings the game moves: water, fire. In one piece, from the first changed row to the last. */
  int a = 256, b = -1;
  FieldFx rows[FLD_H];
  s_has_fx = s_straight && s_fl.lit > 0 && FieldEffectRows(rows);
  if (s_has_fx) {
    glBindTexture(GL_TEXTURE_2D, s_fld_fx);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, FLD_H, GL_RG_INTEGER, GL_UNSIGNED_SHORT, rows);
    /* BG3 can reference any character bank, including tiles outside the
     * usual BG1/BG2 update ranges. Refresh all 64 KiB on these frames. */
    a = 0; b = 255;
  }
  for (int l = 0; l < 2; l++) for (int y = s_look.chars[l] >> 7, end = y + 128; y < end; y++)
    if (memcmp(vram + (y & 255) * 128, g_ppu->vram + (y & 255) * 128, 256)) { if ((y & 255) < a) a = y & 255; if ((y & 255) > b) b = y & 255; }
  if (b >= a) {
    memcpy(vram + a * 128, g_ppu->vram + a * 128, (size_t)(b - a + 1) * 256);
    glBindTexture(GL_TEXTURE_2D, s_fld_vram);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, a, 128, b - a + 1, GL_RED_INTEGER, GL_UNSIGNED_SHORT, vram + a * 128);
  }
  Refresh(s_fld_full, 256, 224, (const uint8_t *)s_fc.full, (uint8_t *)held[0]);
  if (s_fc.redraw || s_straight) Upload(s_fld_bg, 256, 224, (const uint8_t *)s_fc.bg);
  Refresh(s_fld_ui, 256, 224, (const uint8_t *)s_fc.ui, (uint8_t *)held[1]);
}
/* Where the game itself shows the map coming round again, so does this;
 * elsewhere its rim fades out. */
static void FieldLand(int wrap)
{
  static GLsizei count[REL_CW * REL_CH];
  static GLint base[REL_CW * REL_CH];
  static const void *first[REL_CW * REL_CH];               /* all zero: the shared index list */
  const int *start = s_rel.start;
#ifdef _WIN32
  if (s_surface_on) start = s_surface.start;
#endif
  const int W = s_rel.w * 16, H = s_rel.h * 16, x0 = s_fl.x - FLD_X + 8, y0 = s_fl.y - FLD_Y + 4, x1 = x0 + FLD_W - 16, y1 = y0 + FLD_H - 8;
  for (int oy = wrap ? -1 : 0; oy <= wrap; oy++) for (int ox = wrap ? -1 : 0; ox <= wrap; ox++) {
    int n = 0;
    for (int cy = 0; cy < (H + 127) / 128; cy++) for (int cx = 0; cx < (W + 127) / 128; cx++) {
      const int X = cx * 128 + ox * W, Y = cy * 128 + oy * H, c = cy * REL_CW + cx, q = start[c + 1] - start[c];
      if (!q || X + 160 < x0 || X - 32 > x1 || Y + 160 < y0 || Y - 32 > y1) continue;
      count[n] = (q > FLD_QUADS ? FLD_QUADS : q) * 6; base[n++] = start[c] * 4; s_quads += q;
    }
    if (!n) continue;
    glUniform4f(FU(F_GROUND, "uOff"), (float)(ox * W), (float)(oy * H) * FLD_S, (float)(ox * W), (float)(oy * H));
    s_multi(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, first, n, base);
#ifdef _WIN32
    if (s_buildings) {
      /* Each batch reuses the same 16-bit element buffer. */
      for (int i = 0; i < s_town.count; i += FLD_QUADS) {
        const int left = s_town.count-i;
        const GLsizei indices = (left > FLD_QUADS ? FLD_QUADS : left) * 6;
        const GLint vertex = (s_surface.count+i) * 4;
        s_multi(GL_TRIANGLES, &indices, GL_UNSIGNED_SHORT, first, 1, &vertex);
      }
      s_quads += s_town.count;
    }
#endif
  }
}
#ifndef __SWITCH__
/* FF6_SHOT=dir: one picture of every place the game goes to, once it has settled. */
static void FieldShot(int dw, int dh)
{
  static const char *dir;
  static int asked, map = -1, n;
  if (!asked) { asked = 1; dir = getenv("FF6_SHOT"); }
  if (!dir) return;
  const int now = s_fl.map << 16 | Ram()[0x1FC0] << 8 | Ram()[0x1FC1];
  if (now != map) { map = now; n = s_fl.tick; }
  if (n < 0 || s_fl.tick - n < 110 || s_fl.hide) return;
  n = -1;
  char name[512];
  snprintf(name, sizeof name, "%s/m%03d_%d_%d.ppm", dir, s_fl.map, now >> 8 & 255, now & 255);
  uint8_t *px = malloc((size_t)dw * (size_t)dh * 3);
  FILE *f = px ? fopen(name, "wb") : NULL;
  if (f) {
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, dw, dh, GL_RGB, GL_UNSIGNED_BYTE, px);
    fprintf(f, "P6 %d %d 255\n", dw, dh);
    for (int y = dh - 1; y >= 0; y--) fwrite(px + y * dw * 3, 3, (size_t)dw, f);
    fclose(f);
  }
  free(px);
  snprintf(name, sizeof name, "%s/../flat/m%03d_%d_%d.ppm", dir, s_fl.map, now >> 8 & 255, now & 255);
  if ((f = fopen(name, "wb"))) {                           /* and the game's own, without people */
    fprintf(f, "P6 256 224 255\n");
    for (int y = 0; y < 224; y++) for (int x = 0; x < 256; x++) fwrite(&s_fc.full[y][x], 3, 1, f);
    fclose(f);
  }
  int kinds[4] = {0};
  float top = 0;
  for (int y = 0; y < s_rel.h; y++) for (int x = 0; x < s_rel.w; x++) { kinds[s_rel.kind[y][x]]++; if (s_rel.hi[y][x] > top) top = s_rel.hi[y][x]; }
  fprintf(stderr, "[shot] floor %d solid %d void %d flat %d top %.0f ", kinds[0], kinds[1], kinds[2], kinds[3], top);
  fprintf(stderr, "[shot] %d %d %d conf=%.2f gain=%.2f %.2f %.2f lit=%.2f bodies=%d quads=%d h=%.0f\n", s_fl.map, now >> 8 & 255, now & 255,
          s_fl.conf, s_fl.gain[0], s_fl.gain[1], s_fl.gain[2], s_fl.lit, s_fc.bodies, s_quads, s_fl.h);
}
#endif
static int FieldScene(int dw, int dh, int w, int h)
{
  if (!s_fld_ready) FieldInit();
  if (!s_bat_ready) BatInit();
  if (s_fld_failed) return 0;
  if (s_fl.hide) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
#ifndef __SWITCH__
    FieldShot(dw, dh);
#endif
    return 1;
  }
  FieldUpload();
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glBindFramebuffer(GL_FRAMEBUFFER, s_fld_fb);
  int history = 0, shift_x = 0, shift_y = 0;
#ifdef _WIN32
  /* Swap only the effect attachment. Never accumulate the filtered
   * output. Reproject the previous sample by the map scroll, but
   * reset it on large jumps, fades, mode switches and field re-entry. */
  static int last_map = -1, last_x, last_y, last_frame, last_lit;
  static unsigned last_tick;
  if (s_buildings && s_has_fx && s_town.stacks && s_fc.lit > 0) {
    shift_x = s_fl.x-last_x; shift_y = s_fl.y-last_y;
    history = !s_fl.fresh && s_frame-last_tick == 1 && last_map == s_fl.map && last_frame+1 == s_fl.frame &&
              abs(shift_x) <= 4 && abs(shift_y) <= 4 && last_lit == s_fc.lit;
    GLuint old = s_fld_page[1];
    s_fld_page[1] = s_fld_last_fx;
    s_fld_last_fx = old;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, s_fld_page[1], 0);
    last_map = s_fl.map; last_frame = s_fl.frame; last_tick = s_frame;
    last_x = s_fl.x; last_y = s_fl.y; last_lit = s_fc.lit;
  } else last_map = -1;
#endif
  glViewport(0, 0, FLD_W, FLD_H);
  glUseProgram(s_fld_prog[F_PAGE]);
  const GLuint use[8] = {s_fld_full, s_fld_bg, s_fld_word, s_fld_vram, s_fld_rgb, s_fld_dots, s_fld_room, s_fld_under};
  static const char *const name[8] = {"uFull", "uBg", "uWord", "uVram", "uRgb", "uDots", "uRoom", "uUnder"};
  for (int i = 0; i < 8; i++) { Bind(i, use[i]); glUniform1i(FU(F_PAGE, name[i]), i); }
  if (s_has_fx) Bind(8, s_fld_fx);
  glUniform1i(FU(F_PAGE, "uFx"), s_has_fx ? 8 : 3);
  glUniform1f(FU(F_PAGE, "uFxLight"), s_has_fx ? s_fl.lit : 0);
  const uint32_t nothing = s_fl.back;
  glUniform2i(FU(F_PAGE, "uOrg"), s_fl.x - FLD_X, s_fl.y - FLD_Y);
  glUniform2i(FU(F_PAGE, "uWin"), s_fl.x, s_fl.y);
  glUniform2i(FU(F_PAGE, "uFar"), s_fl.x2 - s_fl.x, s_fl.y2 - s_fl.y);
  glUniform4i(FU(F_PAGE, "uSize"), s_look.w * 16, s_look.h * 16, s_look.w2 * 16, (s_look.h2 > REL_H ? REL_H : s_look.h2) * 16);
  glUniform4i(FU(F_PAGE, "uChars"), s_look.chars[0], s_look.chars[1], s_fc.on & 1, s_fc.on & 2);
  glUniform4f(FU(F_PAGE, "uGain"), s_fl.gain[0], s_fl.gain[1], s_fl.gain[2], s_fl.conf);
  glUniform3f(FU(F_PAGE, "uBack"), (nothing & 255) / 255.0f, (nothing >> 8 & 255) / 255.0f, (nothing >> 16 & 255) / 255.0f);
  glUniform1i(FU(F_PAGE, "uRedraw"), s_fc.redraw || s_straight);
  glUniform1i(FU(F_PAGE, "uBuildings"), s_buildings);
  /* Where the layers provide no floor, the fallback is shaded again by the
   * ground pass. Avoid making this exposed strip almost black. */
  glUniform1f(FU(F_PAGE, "uBacking"), s_fld_backing);
  glBindVertexArray(s_vao);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  /* ── camera: the middle of the old screen stays where it was ── */
  const float cx = s_fl.x + 128.0f, cy = s_fl.y + 112.0f, want = FieldHeight(cx, cy);
  static int map = -1, frame;
  /* Anchor to the entry height while still following the original scroll. */
  if (map != s_fl.map || s_fl.frame > frame + 8 || s_fl.frame < frame)
    s_fl.h = want;
  else if (!s_steady_camera)
    s_fl.h += (want - s_fl.h) * .12f;
  map = s_fl.map; frame = s_fl.frame;
  /* At 45 degrees the height term cancels out of each projected map row.
   * Blend from orthographic to the old lens with the same scale at the
   * target and matching clip planes. People and scenery share this matrix. */
  const float lens = s_straight ? s_straight_lens : s_fld_perspective;
  const float pitch = .7853981634f + (s_straight ? 0 : lens * (.72f - .7853981634f));
  const float dist = 560, near = 120, far = 1800, flat = (1 - lens) * dist;
  const float anchor = s_straight ? 0 : s_fl.h;
  const float tgt[3] = {cx, anchor * FLD_S, (cy + anchor) * FLD_S};
  const float eye[3] = {tgt[0], tgt[1] + sinf(pitch) * dist, tgt[2] + cosf(pitch) * dist};
  const Mat proj = {{2 * dist * (7 / 6.0f) * h / 224 / w, 0, 0, 0, 0, 2 * dist / 224, 0, 0,
                     0, 0, (lens * (far + near) + 2 * flat) / (near - far), -lens,
                     0, 0, (lens * 2 * far * near + flat * (far + near)) / (near - far), flat}};
  const Mat vp = Mul(proj, Look(eye, tgt));

  const int wrap = s_fl.x + 8 < -8 || s_fl.y + 9 < -8 || s_fl.x + 248 > s_rel.w * 16 + 8 || s_fl.y + 214 > s_rel.h * 16 + 8;
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glDepthFunc(GL_LEQUAL);
  glBindFramebuffer(GL_FRAMEBUFFER, s_f0);
  glViewport(0, 0, w, h);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glUseProgram(s_fld_prog[F_GROUND]);
  glUniform1i(FU(F_GROUND, "uStraight"), s_buildings ? 2 : s_straight);
  glUniform4f(FU(F_GROUND, "uFieldView"), (float)w, (float)h, lens, (float)(s_has_fx + history));
  glUniform2i(FU(F_GROUND, "uHistoryShift"), shift_x, shift_y);
  glUniform1f(FU(F_GROUND, "uBevel"), (float)s_fld_bevel);
  glUniformMatrix4fv(FU(F_GROUND, "uVP"), 1, GL_FALSE, vp.m);
  Bind(0, s_fld_page[0]); glUniform1i(FU(F_GROUND, "uTop"), 0);
  Bind(1, s_fld_page[1]); glUniform1i(FU(F_GROUND, "uLow"), 1);
  Bind(2, s_fld_dots); glUniform1i(FU(F_GROUND, "uDots"), 2);
  glUniform2f(FU(F_GROUND, "uOrg"), (float)(s_fl.x - FLD_X), (float)(s_fl.y - FLD_Y));
  glUniform3f(FU(F_GROUND, "uSize"), s_rel.w * 16.0f, s_rel.h * 16.0f, (float)wrap);
#ifdef _WIN32
  if (s_buildings) {
    Bind(4, s_fld_last_fx); glUniform1i(FU(F_GROUND, "uLastFx"), 4);
    Bind(3, s_fld_paving); glUniform1i(FU(F_GROUND, "uPaving"), 3);
    glUniform3f(FU(F_GROUND, "uTint"), s_fl.gain[0], s_fl.gain[1], s_fl.gain[2]);
  }
#endif
  glBindVertexArray(s_fld_vao);
  FieldLand(wrap);

  /* ── people, from the back to the front ── */
  int order[FLD_WHO], n = 0;
  for (int i = 0; i < s_fc.bodies; i++) {
    int k = n++;
    for (; k > 0 && s_fc.body[order[k - 1]].foot > s_fc.body[i].foot; k--) order[k] = order[k - 1];
    order[k] = i;
  }
  /* The arch and solid returns may hide actors. Test the upright quads
   * against those faces without letting their transparent texels write Z. */
  if (!s_buildings) glDisable(GL_DEPTH_TEST);
  else glDepthMask(GL_FALSE);
  glBindVertexArray(s_vao);
  glUseProgram(s_fld_prog[F_BODY]);
  glUniformMatrix4fv(FU(F_BODY, "uVP"), 1, GL_FALSE, vp.m);
  Bind(0, s_fld_full); glUniform1i(FU(F_BODY, "uT"), 0);
  const GLint foot_at = FU(F_BODY, "uFoot"), box_at = FU(F_BODY, "uBox"), who_at = FU(F_BODY, "uWho");
  if (s_straight) {
    /* Ground the upright sprites. Skip small particles and actors whose
     * feet are hidden behind a structure, the frame or a text window. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUniform1f(who_at, -1);
    for (int k = 0; k < n; k++) {
      const int x0 = s_fc.body[k].x, x1 = s_fc.body[k].x1, foot = s_fc.body[k].foot;
      if (x1-x0 < 12 || x1-x0 > 32 || foot-s_fc.body[k].y < 19 || foot < 12 || foot > 214) continue;
      int feet = 0;
      for (int y = foot-3; y < foot; y++) for (int x = x0; x < x1; x++)
        if (x >= 8 && x < 248 && (s_fc.full[y][x] >> 24) == (uint32_t)(k+1)) feet++;
      if (feet < 4) continue;
      const float center = .5f * (x0 + x1), radius = .59f * (x1 - x0);
      float lift = 0;
#ifdef _WIN32
      lift = NDeck(s_fl.x + (x0+x1)/2, s_fl.y + foot-1);
#endif
      glUniform3f(foot_at, (float)s_fl.x, lift * FLD_S + (s_buildings ? .125f : 0), (s_fl.y + lift) * FLD_S);
      glUniform4f(box_at, center-radius, foot-4.5f, center+radius, foot+2.5f);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glDisable(GL_BLEND);
  }
  for (int i = 0; i < n; i++) {
    const int k = order[i], foot = s_fc.body[k].foot;
    float row = s_fl.y + foot - 4.0f;
#ifdef _WIN32
    if (s_surface_on) row = (float)(s_fl.y + foot);
#endif
    float g = s_straight ? 0 : FieldHeight(s_fl.x + (s_fc.body[k].x + s_fc.body[k].x1) / 2.0f, row);
#ifdef _WIN32
    if (s_buildings) g = NDeck(s_fl.x + (s_fc.body[k].x + s_fc.body[k].x1)/2, s_fl.y + foot-1);
#endif
    glUniform3f(foot_at, (float)s_fl.x, (g + foot) * FLD_S, (s_fl.y + foot + g) * FLD_S);
    glUniform4f(box_at, s_fc.body[k].x, s_fc.body[k].y, s_fc.body[k].x1, s_fc.body[k].y1);
    glUniform1f(who_at, (float)(k + 1));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  if (s_buildings) { glDepthMask(GL_TRUE); glDisable(GL_DEPTH_TEST); }

  /* ── the lens, and the windows with text over it ── */
  Pass(P_BLOOM, s_fb[0], w / 4, h / 4, s_c0, 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 4.0f / w, 0);
  glUniform1f(U(P_BLOOM, "uCut"), .82f);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  Pass(P_BLOOM, s_fb[1], w / 4, h / 4, s_b[0], 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 0, 4.0f / h);
  glUniform1f(U(P_BLOOM, "uCut"), 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, dw, dh);
  glUseProgram(s_bat_prog[B_FINAL]);
  glUniform2f(BU(B_FINAL, "uHeat"), 0, 0);  /* do not inherit a battle's distortion */
  Bind(0, s_c0); glUniform1i(BU(B_FINAL, "uT"), 0);
  Bind(1, s_b[1]); glUniform1i(BU(B_FINAL, "uB"), 1);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(s_bat_prog[B_FLAT]);
  Bind(0, s_fld_ui); glUniform1i(BU(B_FLAT, "uT"), 0);
  glUniform1f(BU(B_FLAT, "uWide"), -1);
  glUniform1f(BU(B_FLAT, "uAll"), 0);
  const float kx = 256 * (7 / 6.0f) * dh / 224 / dw;
  static const Mat one = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
  glUniformMatrix4fv(BU(B_FLAT, "uVP"), 1, GL_FALSE, one.m);
  glUniform4f(BU(B_FLAT, "uBox"), -kx, 1, kx, -1);
  glUniform4f(BU(B_FLAT, "uUV"), 0, 0, 256, 224);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#ifndef __SWITCH__
  FieldShot(dw, dh);
#endif
  return 1;
}

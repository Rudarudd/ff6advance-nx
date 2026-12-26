/* Final Fantasy VI — spells that light the stage. Part of qol_voxel.c.
 *
 * The game's own drawings stay, at its own pace. From where they shine come a
 * halo, light on the floor and on whoever stands near, and small things that
 * fly off: embers, ice, sparks. What is being cast, and at whom, is read from
 * the animation the game runs: 85 threads of 64 bytes, four fields of 16. */

/* The halo's cells, 4 dots each, reach SP_PAD cells past both sides. */
enum { SP_PAD = 10, SP_CW = 64 + 2 * SP_PAD, SP_CH = 40, SP_LW = 32, SP_LH = 20, SP_PARTS = 320, SP_SEEDS = 512,
       SP_MAGIC = 0x3410, SP_THREAD = 0x6A2E, SP_OTHER = 0, SP_FIRE, SP_ICE, SP_BOLT,
       SP_CURE, SP_BIO, SP_PEARL, SP_FLARE, SP_METEOR, SP_ULTIMA, SP_MERTON,
       SP_WIND, SP_EARTH, SP_WATER, SP_BLOW, SP_KINDS };
enum { SP_SOFT, SP_STREAK, SP_STAR, SP_SMOKE, SP_RING, SP_BUBBLE, SP_SHAFT };
/* hot: 1 an ember, 2 bounces, 3 stays where it is, 4 circles ring[] {x, z, radius, angle} */
typedef struct { float at[3], go[3], age, life, size, rgb[3], fall, drag, ring[4]; uint8_t shape, hot, on; } SpPart;
static struct {
  int on, active, charge, kind, tier, targets, from, last, seeds, many, lit, ready;
  uint32_t rnd;
  float env, dark, flash, shake, mean, power, dx, dy, heat, pale;
  int id, drawn, wait, guest;      /* seeds last time; ticks to the next blow; who was called is here */
  int beat, sheet;                 /* ticks of the spell itself; dots its layers cover */
  struct { int16_t x, y; uint8_t rgb[3]; } seed[SP_SEEDS];
  int box[4];
  float held[2][SP_LH][SP_LW][3];
  uint8_t halo[SP_CH][SP_CW][4], light[SP_LH * 2][SP_LW][4];
  SpPart part[SP_PARTS];
  int next;
} s_sp = {.on = 1, .rnd = 2463534242u};
static uint32_t s_sp_obj[BAT_H][256];                      /* what sprites bring to a spell */
static int s_sp_any;
static GLuint s_sp_halo, s_sp_light, s_sp_vao, s_sp_vbo, s_sp_prog;

static float SpRnd(void)                                   /* 0..1 */
{
  s_sp.rnd ^= s_sp.rnd << 13; s_sp.rnd ^= s_sp.rnd >> 17; s_sp.rnd ^= s_sp.rnd << 5;
  return (float)(s_sp.rnd >> 8) / 16777216.0f;
}
static float SpAny(float a, float b) { return a + (b - a) * SpRnd(); }

/* On the raster's thread, with the sprites: 0x40-0xBF are a spell's drawings;
 * numbers and cursors lie elsewhere. */
static void SpellObject(const Ppu *p, int x, int y, int attr, int size)
{
  const int tile = attr & 0x1FF;
  if (tile < 0x40 || tile >= 0xC0) return;
  if (!s_sp_any) memset(s_sp_obj, 0, sizeof s_sp_obj);
  s_sp_any = 1;
  ObjectFrom(p, (uint8_t *)s_sp_obj, 256, BAT_H, x, y, attr, size, 255);
}

/* The rest, summons, techniques and what enemies do, by what the game itself
 * knows of each attack: its element, whether it heals, how strong it is. */
static void SpellData(int id)
{
  static const struct { uint8_t id, kind; } own[] = {
    {0x43, SP_ULTIMA}, {0x45, SP_MERTON}, {0x50, SP_FIRE}, {0x41, SP_BLOW}, {0x42, SP_BLOW}, {0x46, SP_OTHER}, {0x47, SP_CURE}, {0x4D, SP_CURE},
    {0x7E, SP_FIRE}, {0x80, SP_FIRE}, {0x8A, SP_FIRE}, {0x95, SP_FLARE}, {0xA2, SP_FIRE}, {0xCD, SP_FIRE},
    {0xD7, SP_FIRE}, {0xDD, SP_FIRE}, {0xDF, SP_FIRE}, {0xFB, SP_FIRE}, {0x6D, SP_EARTH}, {0x72, SP_EARTH}, {0x73, SP_ICE},
    {0xE8, SP_EARTH}, {0xEE, SP_OTHER}, {0xEF, SP_OTHER}};
  static const uint8_t element[8] = {SP_FIRE, SP_ICE, SP_BOLT, SP_BIO, SP_WIND, SP_PEARL, SP_EARTH, SP_WATER};
  const uint8_t *d = SnesRomPtr(0xC46AC0 + (uint32_t)id * 14);
  int n = 0, which[8];
  for (int i = 0; i < 8; i++) if (d[1] >> i & 1) which[n++] = i;
  s_sp.kind = n ? element[which[n > 1 ? s_bat.tick / 5 % n : 0]] : d[4] & 1 ? SP_CURE : id > 0x50 && d[6] ? SP_BLOW : SP_OTHER;
  for (size_t i = 0; i < sizeof own / sizeof *own; i++) if (own[i].id == id) s_sp.kind = own[i].kind;
  s_sp.tier = id <= 0x50 ? 3 : d[6] < 45 ? 1 : d[6] < 95 ? 2 : 3;
}
static void SpellKind(void)
{
  static const uint8_t kinds[0x36] = {SP_FIRE, SP_ICE, SP_BOLT, SP_BIO, 0, SP_FIRE, SP_ICE, SP_BOLT, SP_BIO, SP_FIRE, SP_ICE, SP_BOLT,
    [0x0E] = SP_PEARL, [0x0F] = SP_FLARE, [0x13] = SP_METEOR, [0x14] = SP_ULTIMA, [0x17] = SP_MERTON,
    [0x2D] = SP_CURE, SP_CURE, SP_CURE, SP_CURE, SP_CURE, [0x34] = SP_CURE, SP_CURE};
  const uint8_t *r = Ram();
  int n = 0, first = -1;
  s_sp.targets = 0;
  for (int j = 0; j < 82; j++) {
    const uint8_t *t = r + SP_THREAD + j * 16;
    if (!t[0] || (t[11] & 0x7F) >= BAT_ACTORS) continue;
    if (first < 0) { first = j; s_sp.from = t[10] & 0x7F; }
    s_sp.targets |= 1 << (t[11] & 0x7F);
    n++;
  }
  const int id = s_sp.id = r[SP_MAGIC];
  s_sp.active = n > 0 && id != 0xFF;
  if (!s_sp.active) return;
  const uint8_t *t = r + SP_THREAD + 80 * 16;
  s_sp.charge = first == 80 && t[5] == 0xD0 && t[4] >= 0x6A && t[4] < 0x6D;
  if (id >= 0x36) { SpellData(id); return; }
  s_sp.kind = kinds[id];
  s_sp.tier = id < 12 ? (id < 5 ? 1 : id < 9 ? 2 : 3) : id == 0x2D || id == 0x34 ? 1 : id == 0x2F || id == 0x31 ? 3 : 2;
}

static void SpBlur(float *v, int w, int h, int step)       /* 1 2 1 both ways */
{
  static float t[SP_CW * SP_CH * 3];
  for (int pass = 0; pass < 2; pass++) {
    memcpy(t, v, sizeof(float) * (size_t)(w * h * 3));
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
      const int a = pass ? (y >= step ? y - step : 0) * w + x : y * w + (x >= step ? x - step : 0);
      const int b = pass ? (y + step < h ? y + step : h - 1) * w + x : y * w + (x + step < w ? x + step : w - 1);
      for (int k = 0; k < 3; k++) v[(y * w + x) * 3 + k] = t[(y * w + x) * 3 + k] * .5f + (t[a * 3 + k] + t[b * 3 + k]) * .25f;
    }
  }
}
static uint8_t SpByte(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (uint8_t)(v * 255); }

/* Once per game frame, when the picture has been taken apart. */
static void SpellReady(void)
{
  static float cell[SP_CH][SP_CW][3], small[2][SP_LH][SP_LW][3];
  if (s_bat.tick < s_sp.last || !s_sp.on) {                /* a new battle, or none of this */
    memset(s_sp.part, 0, sizeof s_sp.part);
    memset(s_sp.held, 0, sizeof s_sp.held);
    s_sp.env = s_sp.dark = s_sp.flash = s_sp.shake = s_sp.mean = s_sp.heat = 0;
    s_sp.many = s_sp.lit = s_sp.seeds = 0;
    s_sp.last = s_bat.tick;
  }
  if (!s_sp.on) return;
  SpellKind();
  const int see = s_sp.active;
  float full = 0, power = 0;
  const int rocks = s_sp.id == 0x13 && !s_sp.charge;          /* the stars around them give no light */
  s_sp.sheet = 0;
  s_sp.seeds = 0;
  memset(cell, 0, sizeof cell);
  if (see) for (int y = 0; y < SP_CH * 4 && y < BAT_ROWS; y++) for (int x = 0; x < 256; x++) {
    uint32_t c = s_cap.fx[y][x];
    s_sp.sheet += (c | s_cap.dim[y][x]) != 0;
    if (s_sp_any && s_sp_obj[y][x] >> 24) c = rocks ? 0x3070FF : s_sp_obj[y][x];
    else if (rocks) continue;
    if (!(c & 0xFFFFFF)) continue;
    const float r = (float)(c & 255), g = (float)(c >> 8 & 255), b = (float)(c >> 16 & 255), l = r * .3f + g * .55f + b * .15f;
    /* Bright points give more than their share. */
    const float k = (.25f + l / 200) / (255 * 16);
    float *q = cell[y >> 2][(x >> 2) + SP_PAD];
    q[0] += r * k; q[1] += g * k; q[2] += b * k;
    power += l; full++;
    if (l > 70) {                                          /* a fair choice among all */
      s_sp.many++;
      const int at = s_sp.seeds < SP_SEEDS ? s_sp.seeds++ : (int)(SpRnd() * (float)s_sp.many);
      if (at < SP_SEEDS) {
        s_sp.seed[at].x = (int16_t)x; s_sp.seed[at].y = (int16_t)y;
        for (int i = 0; i < 3; i++) s_sp.seed[at].rgb[i] = (uint8_t)(c >> i * 8);
      }
    }
  }
  s_sp.many = 0;
  s_sp_any = 0;
  full /= 256 * 146;
  power /= 255 * 1500;                                     /* 1: a good blaze */
  /* One that fills the screen is light enough by itself; more would hide what it shows. */
  float pale = 0;                                          /* and a scenery gone white takes little */
  for (int y = 12; see && y < 146; y += 8) for (int x = 12; x < 248; x += 8) {
    const uint32_t c = s_cap.bg[y][x];
    pale += (float)((c & 255) + (c >> 8 & 255) + (c >> 16 & 255)) / (765.0f * 17 * 30);
  }
  pale = pale < .60f ? 1 : pale > .85f ? .12f : 1 - (pale - .60f) / .25f * .88f;
  s_sp.pale = pale;
  const float wide = pale * (full > .60f ? .03f : full > .30f ? .22f - (full - .30f) / .30f * .19f : full > .12f ? .22f + (.30f - full) / .18f * .78f : 1);
  /* A sudden rise is a blow. */
  const float rise = power * wide - s_sp.mean;
  s_sp.mean += rise * (rise > 0 ? .35f : .12f);
  s_sp.power = power;
  if (!s_sp.charge && see && rise > .10f && s_sp.flash < .35f) {
    static const float shake[SP_KINDS] = {.5f, 1, .7f, 1.5f, 0, 0, .5f, 1.3f, .6f, 1.2f, .8f, .5f, 1.3f, .6f, .9f};
    s_sp.flash = 1;
    s_sp.shake = shake[s_sp.kind] * (.5f + .5f * (float)s_sp.tier);
  }
  static const float dark[SP_KINDS] = {.10f, .30f, .24f, .46f, .16f, .30f, .10f, .22f, .12f, .10f, .05f, .12f, .16f, .18f, .12f};
  const float env = see && !s_sp.charge ? 1.0f : 0.0f;
  s_sp.env += (env - s_sp.env) * (env > s_sp.env ? .12f : .06f);
  if (env > 0) s_sp.dark = dark[s_sp.kind] * (full > .30f ? .3f : 1);

  s_sp.beat = env > 0 && (s_sp.seeds > 5 || s_sp.sheet > 400) ? s_sp.beat + 1 : 0;
  const float heat = !s_sp.beat ? 0 : s_sp.kind == SP_MERTON ? 1 : s_sp.kind == SP_FLARE ? .5f : 0;
  s_sp.heat += (heat - s_sp.heat) * .08f;
  if (s_sp.heat < .004f) s_sp.heat = 0;

  /* ── the halo, and what falls on the floor and on people ── */
  memset(small, 0, sizeof small);
  for (int y = 0; see && y < SP_CH; y++) for (int x = 0; x < 64; x++) for (int k = 0; k < 3; k++) small[0][y / 2][x / 2][k] += cell[y][x + SP_PAD][k] * wide;
  if (s_sp.beat && s_sp.kind == SP_MERTON) {               /* the ground itself burns */
    static const float fire[3] = {.42f, .15f, .03f};
    const float beat = .8f + .2f * sinf((float)s_bat.tick * .23f) * sinf((float)s_bat.tick * .11f);
    for (int y = 0; y < SP_LH; y++) for (int x = 0; x < SP_LW; x++) for (int k = 0; k < 3; k++)
      small[0][y][x][k] += fire[k] * beat * (.55f + .45f * sinf((float)x * .7f + (float)s_bat.tick * .09f)) * (float)y / SP_LH;
  }
  for (int x = 0; see && x < SP_LW; x++) {
    float sum[3] = {0};
    for (int y = 0; y < SP_LH; y++) for (int k = 0; k < 3; k++) small[1][y][x][k] = sum[k] = sum[k] * .80f + small[0][y][x][k] * .55f;
  }
  if (see) {
    for (int i = 0; i < 2; i++) for (int s = 1; s < 5 + i; s++) SpBlur(small[i][0][0], SP_LW, SP_LH, s);
    SpBlur(cell[0][0], SP_CW, SP_CH, 1); SpBlur(cell[0][0], SP_CW, SP_CH, 2); SpBlur(cell[0][0], SP_CW, SP_CH, 3);
  }
  const float keep = s_sp.kind == SP_ICE || s_sp.kind == SP_CURE || s_sp.kind == SP_BIO ? .93f : s_sp.kind == SP_BOLT ? .80f : .88f;
  float most = 0;
  static const float tint[SP_KINDS][3] = {{1, 1, 1}, {1, .92f, .85f}, {.72f, .90f, 1.12f}, {.90f, .94f, 1.08f},
    {.95f, 1.08f, .85f}, {.70f, 1.1f, .45f}, {.95f, 1, 1.08f}, {1.1f, .85f, .60f}, {1.1f, .75f, .50f}, {.60f, .85f, 1.2f}, {1.1f, .80f, .55f},
    {.95f, 1.05f, .92f}, {1.1f, .95f, .70f}, {.65f, .90f, 1.15f}, {1, .97f, .90f}};
  for (int i = 0; i < 2; i++) for (int y = 0; y < SP_LH; y++) for (int x = 0; x < SP_LW; x++) {
    float *h = s_sp.held[i][y][x];
    for (int k = 0; k < 3; k++) {
      h[k] *= keep;
      if (small[i][y][x][k] > h[k]) h[k] += (small[i][y][x][k] - h[k]) * .6f;
      if (h[k] > most) most = h[k];
      s_sp.light[i * SP_LH + y][x][k] = SpByte(h[k] * 1.5f / (1 + h[k] * 1.7f) * tint[s_sp.active && !s_sp.charge ? s_sp.kind : SP_OTHER][k]);
    }
  }
  s_sp.lit = most > .008f;
  int *b = s_sp.box;
  b[0] = SP_CW; b[1] = SP_CH; b[2] = b[3] = -1;
  for (int y = 0; see && y < SP_CH; y++) for (int x = 0; x < SP_CW; x++) {
    int any = 0;
    for (int k = 0; k < 3; k++) any |= s_sp.halo[y][x][k] = SpByte(cell[y][x][k] * wide * 1.1f / (1 + cell[y][x][k] * wide * .55f));
    if (!any) continue;
    if (x < b[0]) b[0] = x;
    if (x > b[2]) b[2] = x;
    if (y < b[1]) b[1] = y;
    b[3] = y;
  }
}

/* ── what flies off ─────────────────────────────────────────────────────── */
static void SpSpawn(int shape, const float *at, float vx, float vy, float vz, float size, float life, float r, float g, float b, float fall, float drag, int hot)
{
  SpPart *p = &s_sp.part[s_sp.next++ % SP_PARTS];
  *p = (SpPart){{at[0], at[1], at[2]}, {vx, vy, vz}, 0, life, size, {r, g, b}, fall, drag, {0}, (uint8_t)shape, (uint8_t)hot, 1};
}
/* Where a point of the old screen lies in the scene: beside whoever it touches. */
static void SpWhere(const BatSpot *spot, int n, int x, int y, int who, float *at)
{
  int best = 1 << 30, s = -1;
  for (int i = 0; i < n; i++) {
    if (who && !(who >> spot[i].body & 1)) continue;
    const int d = BatAway(&s_cap.pic[spot[i].body], x, y);
    if (d < best) { best = d; s = i; }
  }
  if (s < 0) { at[0] = (float)x - 128; at[1] = BAT_ROW - (float)y; at[2] = 0; return; }
  const BatPic *q = &s_cap.pic[spot[s].body];
  at[0] = spot[s].pos[0] + (float)(x - q->cx) * spot[s].size;
  at[1] = spot[s].pos[1] + (float)(q->ground - y) * spot[s].size;
  at[2] = spot[s].pos[2] + 2;
}
/* Somebody the spell aims at: feet at `at`; returns the height, 0 if nobody is there. */
static float SpTarget(const BatSpot *spot, int n, float *at)
{
  int hit[BAT_ACTORS], m = 0;
  for (int i = 0; i < n; i++) if (s_sp.targets >> spot[i].body & 1) hit[m++] = i;
  if (!m) return 0;
  const BatSpot *s = &spot[hit[(int)(SpRnd() * (float)m) % m]];
  const BatPic *q = &s_cap.pic[s->body];
  at[0] = s->pos[0]; at[1] = s->pos[1]; at[2] = s->pos[2];
  return (float)(q->ground - q->y0) * s->size;
}
static void SpFloor(float *at) { at[0] = SpAny(-190, 190); at[1] = 0; at[2] = SpAny(-190, 60); }
static void SpRing(const float *at, float grow, float life, float r, float g, float b)
{
  const float p[3] = {at[0], .6f, at[2]};
  SpSpawn(SP_RING, p, 0, 0, 0, 5, life, r, g, b, grow, 1, 3);
}
/* The spells with a treatment of their own. Returns 0 for the others. */
static int SpellOwn(const BatSpot *spot, int n)
{
  if (s_sp.charge || s_sp.kind < SP_CURE) return 0;
  if (!s_sp.beat) return 1;
  const int beat = s_sp.beat;
  const float tier = (float)s_sp.tier, less = s_light ? .6f : 1;
#define TIMES(k) for (int i_ = (int)((k) * less + SpRnd()); i_ > 0; i_--)
  float at[3], tall;
  if (s_sp.kind == SP_CURE) {                              /* motes winding upwards, in a shaft of light */
    if (beat % 26 == 1 && (tall = SpTarget(spot, n, at)) > 0) {
      at[1] = 0;
      SpSpawn(SP_SHAFT, at, 0, 0, 0, 17 + 3 * tier, 46, .13f, .24f, .10f, tall + 46 + 12 * tier, 1, 3);
      SpRing(at, .55f + .1f * tier, 40, .30f, .55f, .25f);
    }
    TIMES(.55f + .35f * tier) if ((tall = SpTarget(spot, n, at)) > 0) {
      const float turn = SpAny(0, 6.2832f), wide = SpAny(12, 20 + 2 * tier);
      const float cx = at[0], cz = at[2], w = SpRnd();
      at[1] = SpAny(0, tall * .5f);
      SpSpawn(SpRnd() < .5f ? SP_STAR : SP_SOFT, at, 0, SpAny(.4f, .95f), 0, SpAny(.7f, 1.6f), SpAny(38, 66), .30f + .35f * w, .75f, .25f + .30f * w, 0, 1, 4);
      SpPart *p = &s_sp.part[(s_sp.next - 1) % SP_PARTS];
      p->ring[0] = cx; p->ring[1] = cz; p->ring[2] = wide; p->ring[3] = turn;
    }
  } else if (s_sp.kind == SP_BIO) {                        /* bubbles, drops, and a mist that lies low */
    TIMES(.7f * tier) if ((tall = SpTarget(spot, n, at)) > 0) {
      const float x = at[0], z = at[2];
      at[0] = x + SpAny(-24, 24); at[1] = SpAny(0, tall); at[2] = z + SpAny(-10, 10);
      SpSpawn(SP_BUBBLE, at, SpAny(-.12f, .12f), SpAny(.25f, .8f), 0, SpAny(1.6f, 4.6f), SpAny(26, 58), .35f, .95f, .25f, 0, .99f, 1);
      if (SpRnd() < .5f) {
        at[0] = x + SpAny(-30, 30); at[1] = tall + SpAny(0, 24);
        SpSpawn(SP_STREAK, at, SpAny(-.3f, .3f), SpAny(-.6f, .4f), 0, SpAny(.6f, 1.1f), SpAny(24, 40), .25f, .85f, .15f, .09f, .995f, 0);
      }
      if (SpRnd() < .22f) {
        at[0] = x + SpAny(-30, 30); at[1] = SpAny(2, 7); at[2] = z + SpAny(-14, 14);
        SpSpawn(SP_SMOKE, at, SpAny(-.4f, .4f), SpAny(.02f, .12f), 0, SpAny(9, 15), SpAny(60, 100), .16f, .40f, .10f, 0, .98f, 0);
      }
    }
  } else if (s_sp.kind == SP_PEARL) {                      /* feathers of light, coming down */
    TIMES(1.5f) {
      SpFloor(at); at[1] = SpAny(20, 170);
      SpSpawn(SP_STAR, at, SpAny(-.25f, .25f), SpAny(-.55f, -.15f), 0, SpAny(1.4f, 3.4f), SpAny(40, 80), 1, .97f, .80f, 0, 1, 0);
    }
    if (beat % 34 == 1 && (tall = SpTarget(spot, n, at)) > 0) SpSpawn(SP_SHAFT, at, 0, 0, 0, 24, 60, .30f, .28f, .20f, 210, 1, 3);
  } else if (s_sp.kind == SP_FLARE) {                      /* everything is drawn in, then thrown out */
    const int burst = s_sp.flash >= .999f;
    if ((tall = SpTarget(spot, n, at)) > 0) {
      const float to[3] = {at[0], at[1] + tall * .5f, at[2] + 2};
      if (burst) SpRing(at, 2.4f, 34, 1, .55f, .18f);
      TIMES(burst ? 34 : 2.6f) {
        const float turn = SpAny(0, 6.2832f), up = SpAny(-.3f, 1), away = SpAny(48, 96), life = SpAny(20, 34), x = cosf(turn), z = sinf(turn);
        if (burst) SpSpawn(SP_STREAK, to, x * SpAny(1, 3.6f), up * SpAny(1, 3.4f), z * 1.4f, SpAny(.6f, 1.1f), SpAny(18, 36), 1, .62f, .22f, .05f, .97f, 0);
        else {
          at[0] = to[0] + x * away; at[1] = fabsf(to[1] + up * away * .8f); at[2] = to[2] + z * away * .5f;
          SpSpawn(SP_STREAK, at, (to[0] - at[0]) / life, (to[1] - at[1]) / life, (to[2] - at[2]) / life, SpAny(.4f, .8f), life, 1, .58f, .20f, 0, 1, 0);
        }
      }
    }
  } else if (s_sp.kind == SP_METEOR) {                     /* fire and smoke behind the rocks; the ground is hit */
    if (s_sp.seeds > 5) TIMES(4.5f) {
      const int i = (int)(SpRnd() * (float)s_sp.seeds) % s_sp.seeds;
      SpWhere(spot, n, s_sp.seed[i].x, s_sp.seed[i].y, 0, at);
      if (SpRnd() < .75f) SpSpawn(SP_SOFT, at, SpAny(-.3f, .3f), SpAny(-.1f, .8f), 0, SpAny(.8f, 1.9f), SpAny(16, 36), 1, .62f, .22f, 0, .97f, 1);
      else SpSpawn(SP_SMOKE, at, SpAny(-.15f, .15f), SpAny(.1f, .4f), 0, SpAny(5, 9), SpAny(26, 46), .13f, .11f, .10f, 0, .98f, 0);
    }
    if (s_sp.seeds > 60 && beat % 24 == 12) {
      SpTarget(spot, n, at); at[0] += SpAny(-26, 26); at[1] = 1; at[2] += SpAny(-16, 16);
      SpRing(at, 1.5f, 26, 1, .50f, .18f);
      s_sp.shake = 1.7f;
      TIMES(16) SpSpawn(SP_STREAK, at, SpAny(-2, 2), SpAny(.8f, 3), SpAny(-.6f, .6f), SpAny(.5f, 1), SpAny(18, 36), 1, .55f, .20f, .11f, .985f, 2);
      TIMES(4) SpSpawn(SP_SMOKE, at, SpAny(-.8f, .8f), SpAny(.1f, .5f), 0, SpAny(7, 12), SpAny(40, 70), .15f, .12f, .10f, 0, .97f, 0);
    }
  } else if (s_sp.kind == SP_ULTIMA) {                     /* light torn off the ground, more as it grows */
    const float grown = s_sp.sheet > 16000 ? 1 : (float)s_sp.sheet / 16000;
    if (s_sp.shake < .25f + .75f * grown) s_sp.shake = .25f + .75f * grown;
    if (beat % 30 == 1) { at[0] = 0; at[2] = -70; SpRing(at, 2.6f, 60, .20f, .50f, 1); }
    TIMES(1.2f + 3 * grown) {
      SpFloor(at);
      const float w = SpRnd();
      SpSpawn(SP_STREAK, at, SpAny(-.05f, .05f), SpAny(.8f, 2.6f), 0, SpAny(.5f, 1.1f), SpAny(36, 70), .25f + .6f * w, .60f + .35f * w, 1, -.012f, 1, 0);
    }
  } else if (s_sp.kind == SP_MERTON) {                     /* the whole field burns */
    s_sp.shake = s_sp.shake < .45f ? .45f : s_sp.shake;
    TIMES(4.2f) {
      SpFloor(at);
      SpSpawn(SP_SOFT, at, SpAny(-.3f, .3f), SpAny(.7f, 2.1f), 0, SpAny(.8f, 2.0f), SpAny(40, 84), 1, .72f, .28f, -.006f, .99f, 1);
    }
    TIMES(.35f) { SpFloor(at); at[1] = 6; SpSpawn(SP_SMOKE, at, SpAny(-.2f, .2f), SpAny(.4f, .9f), 0, SpAny(10, 17), SpAny(60, 100), .10f, .05f, .04f, 0, .99f, 0); }
  } else if (s_sp.kind == SP_WIND) {                       /* dust and leaves carried round, streaks of air */
    TIMES(.9f * tier) if ((tall = SpTarget(spot, n, at)) > 0) {
      const float cx = at[0], cz = at[2], w = SpRnd();
      at[1] = SpAny(0, tall + 10);
      SpSpawn(SP_SOFT, at, 0, SpAny(.3f, 1.3f), 0, SpAny(.5f, 1.2f), SpAny(30, 56), .55f + .3f * w, .75f, .45f + .25f * w, 0, 1, 4);
      SpPart *p = &s_sp.part[(s_sp.next - 1) % SP_PARTS];
      p->ring[0] = cx; p->ring[1] = cz; p->ring[2] = SpAny(14, 34); p->ring[3] = SpAny(0, 6.2832f);
      if (SpRnd() < .5f) {
        at[0] = cx + SpAny(-60, 20); at[1] = SpAny(2, tall + 16); at[2] = cz + SpAny(-14, 14);
        SpSpawn(SP_STREAK, at, SpAny(2.6f, 4.6f), SpAny(-.1f, .3f), 0, SpAny(.3f, .6f), SpAny(12, 22), .45f, .58f, .50f, 0, .98f, 0);
      }
      if (SpRnd() < .25f) {
        at[0] = cx + SpAny(-30, 30); at[1] = SpAny(1, 5); at[2] = cz + SpAny(-14, 14);
        SpSpawn(SP_SMOKE, at, SpAny(.4f, 1.2f), SpAny(.02f, .2f), 0, SpAny(6, 11), SpAny(36, 64), .34f, .30f, .22f, 0, .98f, 0);
      }
    }
  } else if (s_sp.kind == SP_EARTH) {                      /* the ground shakes, dust and pebbles jump */
    if (s_sp.shake < .35f * tier) s_sp.shake = .35f * tier;
    TIMES(.8f * tier) {
      if (SpTarget(spot, n, at) <= 0) SpFloor(at);
      at[0] += SpAny(-38, 38); at[1] = 1; at[2] += SpAny(-20, 20);
      SpSpawn(SP_SMOKE, at, SpAny(-.5f, .5f), SpAny(1.2f, 2.8f), 0, SpAny(1.2f, 2.4f), SpAny(26, 44), .20f, .15f, .10f, .13f, .995f, 2);
      if (SpRnd() < .4f) SpSpawn(SP_SMOKE, at, SpAny(-.4f, .4f), SpAny(.1f, .5f), 0, SpAny(7, 13), SpAny(46, 84), .30f, .24f, .17f, 0, .98f, 0);
    }
  } else if (s_sp.kind == SP_WATER) {                      /* spray, bubbles, a low mist */
    TIMES(1.1f * tier) if ((tall = SpTarget(spot, n, at)) > 0) {
      const float cx = at[0], cz = at[2];
      at[0] = cx + SpAny(-26, 26); at[1] = SpAny(0, tall); at[2] = cz + SpAny(-12, 12);
      if (SpRnd() < .6f) SpSpawn(SP_STREAK, at, SpAny(-.9f, .9f), SpAny(.6f, 2.4f), 0, SpAny(.4f, .8f), SpAny(20, 38), .35f, .65f, 1, .10f, .99f, 0);
      else SpSpawn(SP_BUBBLE, at, SpAny(-.15f, .15f), SpAny(.3f, .9f), 0, SpAny(1.2f, 3.4f), SpAny(26, 52), .30f, .60f, .95f, 0, .99f, 1);
      if (SpRnd() < .15f) { at[1] = SpAny(1, 5); SpSpawn(SP_SMOKE, at, SpAny(-.8f, .8f), SpAny(0, .1f), 0, SpAny(8, 14), SpAny(46, 80), .36f, .50f, .66f, 0, .97f, 0); }
    }
  } else if (s_sp.kind == SP_BLOW) {                       /* each time a blow is drawn: sparks and a ring of dust */
    if (s_sp.wait > 0) s_sp.wait--;
    if (!s_sp.wait && s_sp.seeds > 14 && s_sp.seeds > s_sp.drawn + s_sp.drawn / 3 + 10 && (tall = SpTarget(spot, n, at)) > 0) {
      s_sp.wait = 11;
      if (s_sp.shake < .45f + .3f * tier) s_sp.shake = .45f + .3f * tier;
      SpRing(at, .7f + .25f * tier, 20, .42f, .38f, .30f);
      TIMES(2 + tier) { const float p[3] = {at[0] + SpAny(-14, 14), SpAny(1, 5), at[2] + SpAny(-8, 8)}; SpSpawn(SP_SMOKE, p, SpAny(-.7f, .7f), SpAny(.05f, .4f), 0, SpAny(5, 9), SpAny(26, 48), .30f, .26f, .20f, 0, .96f, 0); }
      at[1] += tall * .55f; at[2] += 3;
      TIMES(10 + 6 * tier) {
        const float turn = SpAny(0, 6.2832f), go = SpAny(1, 3.4f), w = SpRnd();
        SpSpawn(SP_STREAK, at, cosf(turn) * go, sinf(turn) * go * .8f + .4f, 0, SpAny(.4f, .8f), SpAny(12, 26), 1, .85f + .15f * w, .50f + .5f * w, .07f, .96f, 0);
      }
    }
  }
  s_sp.drawn = s_sp.seeds;
#undef TIMES
  return 1;
}
/* An esper, the large drawing in mid-stage: the floor answers when it comes. */
static void SpellGuest(void)
{
  const BatPic *q = &s_cap.pic[20];
  const int here = s_sp.active && s_sp.id >= 0x36 && s_sp.id <= 0x50 && q->on && q->x1 - q->x0 >= 47;
  if (!here) { if (s_sp.guest > 0) s_sp.guest--; return; }
  const float half = (float)(q->x1 - q->x0) * .5f, less = s_light ? .6f : 1;
  const float at[3] = {(float)(q->x0 + q->x1 + 1) * .5f - 128, 0, 0};
  if (!s_sp.guest) {
    SpRing(at, 2.2f, 44, .75f, .68f, .45f);
    SpRing(at, 1.2f, 54, .40f, .50f, .80f);
    if (s_sp.flash < .5f) s_sp.flash = .5f;
    for (int i = (int)(30 * less); i > 0; i--) {
      const float p[3] = {at[0] + SpAny(-half, half), SpAny(0, 12), SpAny(-10, 14)};
      SpSpawn(SP_STREAK, p, 0, SpAny(.8f, 2.8f), 0, SpAny(.4f, .9f), SpAny(26, 52), .85f, .80f, .60f, -.006f, .995f, 0);
    }
  }
  s_sp.guest = 40;                                         /* it may blink without coming anew */
  if (SpRnd() < .9f * less) {
    const float turn = SpAny(0, 6.2832f), p[3] = {at[0] + cosf(turn) * half, SpAny(0, 5), sinf(turn) * 14};
    SpSpawn(SP_STAR, p, SpAny(-.1f, .1f), SpAny(.25f, .8f), 0, SpAny(1, 2.2f), SpAny(36, 64), .80f, .78f, .62f, 0, 1, 0);
  }
}
static void SpellEmit(const BatSpot *spot, int n)
{
  SpellGuest();
  if (!s_sp.active || SpellOwn(spot, n) || s_sp.seeds < 6) return;
  static const float rate[SP_KINDS] = {1.1f, 1.8f, 1.9f, 1.0f};
  const float full = s_sp.seeds > 160 ? 1 : (float)s_sp.seeds / 160, burst = s_sp.flash >= .999f ? 1 : 0;
  float want = s_sp.charge ? .8f : rate[s_sp.kind] * (float)s_sp.tier * (.35f + .65f * full);
  if (burst) want += s_sp.kind == SP_OTHER ? 10 : 12.0f + 9 * (float)s_sp.tier;
  if (s_light) want *= .6f;
  int count = (int)(want + SpRnd());
  const int who = s_sp.charge ? 1 << s_sp.from : s_sp.targets;
  while (count-- > 0) {
    const int i = (int)(SpRnd() * (float)s_sp.seeds) % s_sp.seeds;
    const float r = s_sp.seed[i].rgb[0] / 255.0f, g = s_sp.seed[i].rgb[1] / 255.0f, b = s_sp.seed[i].rgb[2] / 255.0f;
    float at[3];
    SpWhere(spot, n, s_sp.seed[i].x, s_sp.seed[i].y, who, at);
    const int kind = s_sp.charge ? SP_OTHER : s_sp.kind;
    at[2] += kind == SP_ICE ? SpAny(-26, 26) : SpAny(-6, 6);
    const float turn = SpAny(0, 6.2832f), kick = burst ? SpAny(.6f, 2.2f) : 0;
    const float kx = cosf(turn) * kick, ky = sinf(turn) * kick;
    if (kind == SP_FIRE) {
      SpSpawn(SP_SOFT, at, kx + SpAny(-.25f, .25f), fabsf(ky) + SpAny(.35f, 1.1f), SpAny(-.2f, .2f), SpAny(.7f, 1.5f), SpAny(26, 62), 1, .72f, .30f, -.004f, .975f, 1);
      if (SpRnd() < (burst ? .35f : .10f)) {
        at[1] += 6;
        SpSpawn(SP_SMOKE, at, kx * .3f + SpAny(-.12f, .12f), SpAny(.25f, .55f), 0, SpAny(6, 11), SpAny(50, 90), .10f, .09f, .09f, 0, .985f, 0);
      }
    } else if (kind == SP_ICE) {
      SpSpawn(SP_STAR, at, kx * .9f + SpAny(-.3f, .3f), ky * .8f + SpAny(-.1f, .5f), SpAny(-.3f, .3f), SpAny(1.2f, 3.0f), SpAny(34, 74), .62f, .86f, 1, .022f, .985f, 0);
      if (SpRnd() < (burst ? .4f : .14f)) {                /* cold air, along the floor */
        at[0] += SpAny(-14, 14); at[1] = SpAny(1, 5); at[2] += SpAny(-14, 14);
        SpSpawn(SP_SMOKE, at, kx * .8f + SpAny(-.9f, .9f), SpAny(0, .10f), SpAny(-.5f, .5f), SpAny(7, 13), SpAny(44, 80), .42f, .56f, .70f, 0, .97f, 0);
      }
    } else if (kind == SP_BOLT) {
      if (at[1] > 26 && SpRnd() < .75f) at[1] = SpAny(1, 14);              /* where it strikes */
      SpSpawn(SP_STREAK, at, SpAny(-1.7f, 1.7f) + kx, SpAny(.7f, 2.6f) + fabsf(ky), SpAny(-.6f, .6f), SpAny(.28f, .60f), SpAny(14, 34), .55f + r * .4f, .60f + g * .35f, .75f + b * .25f, .11f, .985f, 2);
    } else SpSpawn(s_sp.charge || SpRnd() < .4f ? SP_STAR : SP_SOFT, at, kx * .6f + SpAny(-.2f, .2f), ky * .6f + SpAny(.05f, .5f), SpAny(-.15f, .15f),
                   SpAny(.8f, 1.9f), SpAny(24, 52), r, g, b, 0, .97f, 0);
  }
}
static void SpellStep(const BatSpot *spot, int n)
{
  int ticks = s_bat.tick - s_sp.last;
  s_sp.last = s_bat.tick;
  if (ticks > 4) ticks = 4;
  if (ticks > 0) SpellEmit(spot, n);
  for (int t = 0; t < ticks; t++) {
    s_sp.flash *= .84f;
    s_sp.shake *= .86f;
    for (int i = 0; i < SP_PARTS; i++) {
      SpPart *p = &s_sp.part[i];
      if (!p->on) continue;
      if (++p->age >= p->life) { p->on = 0; continue; }
      if (p->hot == 3) { if (p->shape == SP_RING) p->size += p->fall * (1 - p->age / p->life * .6f); continue; }
      if (p->hot == 4) {
        p->ring[3] += .10f; p->ring[2] *= .994f; p->at[1] += p->go[1];
        p->at[0] = p->ring[0] + cosf(p->ring[3]) * p->ring[2]; p->at[2] = p->ring[1] + sinf(p->ring[3]) * p->ring[2];
        continue;
      }
      p->go[1] -= p->fall;
      if (p->hot == 1) p->go[0] += sinf(p->age * .21f + (float)i) * .018f;
      for (int k = 0; k < 3; k++) { p->go[k] *= p->drag; p->at[k] += p->go[k]; }
      if (p->at[1] < 0) {
        p->at[1] = 0;
        p->go[1] = p->hot == 2 ? -p->go[1] * .45f : 0;
        if (p->hot != 2) p->go[0] *= .6f;
      }
    }
  }
  s_sp.dx = s_sp.shake * sinf((float)s_bat.tick * 2.3f) * .9f;
  s_sp.dy = s_sp.shake * sinf((float)s_bat.tick * 3.1f + 1) * .7f;
}

/* ── drawing ────────────────────────────────────────────────────────────── */
static const char kSparkV[] = GLSL(
  layout(location = 0) in vec4 aP; layout(location = 1) in vec3 aQ; layout(location = 2) in vec4 aC; out vec3 q; out vec4 c;
  void main() { q = aQ; c = aC; gl_Position = aP; });
/* aC.a: how much of what is behind it hides; the rest is added light. */
static const char kSparkF[] = GLSL(
  in vec3 q; in vec4 c; out vec4 o;
  void main() {
    float d = dot(q.xy, q.xy); float a;
    if (q.z > 5.5) { float x = 1. - q.x * q.x; a = x * x * (1. - smoothstep(-.9, 1., q.y)) * smoothstep(-1., -.94, q.y); }
    else if (q.z > 4.5) { float r = sqrt(d); a = smoothstep(.5, .88, r) * (1. - smoothstep(.88, 1., r)) + .16 * step(r, .9) + (1. - smoothstep(.08, .24, length(q.xy - vec2(-.36, .38)))); }
    else if (q.z > 3.5) { float r = sqrt(d); a = smoothstep(.62, .92, r) * (1. - smoothstep(.92, 1., r)); }
    else if (q.z > 2.5) { a = max(1. - d, 0.); a *= a; }
    else if (q.z > 1.5) { vec2 p = abs(q.xy); a = max(1. - (p.x + p.y) * 1.6, 0.) + max(1. - (p.x * 7. + p.y), 0.) * .7 + max(1. - (p.y * 7. + p.x), 0.) * .7; }
    else if (q.z > .5) a = max(1. - q.x * q.x, 0.) * (1. - max(-q.y, 0.)) * max(1. - q.y * q.y, 0.);
    else { float e = max(1. - d, 0.); a = e * e * .55 + smoothstep(.22, .10, d); }
    o = c * a; });

static void SpellInit(void)
{
  s_sp.ready = 1;
  s_sp_halo = Blank(SP_CW, SP_CH, GL_LINEAR);
  s_sp_light = Blank(SP_LW, SP_LH * 2, GL_LINEAR);
  s_sp_prog = Program(kSparkV, kSparkF, "spark");
  glGenVertexArrays(1, &s_sp_vao);
  glBindVertexArray(s_sp_vao);
  glGenBuffers(1, &s_sp_vbo);
  glBindBuffer(GL_ARRAY_BUFFER, s_sp_vbo);
  glBufferData(GL_ARRAY_BUFFER, SP_PARTS * 6 * 11 * sizeof(float), NULL, GL_STREAM_DRAW);
  static const int size[3] = {4, 3, 4}, at[3] = {0, 4, 7};
  for (GLuint i = 0; i < 3; i++) {
    glEnableVertexAttribArray(i);
    glVertexAttribPointer(i, size[i], GL_FLOAT, GL_FALSE, 11 * sizeof(float), (const void *)(at[i] * sizeof(float)));
  }
}
static void SpellUpload(void)
{
  if (!s_sp.ready) SpellInit();
  static int was;
  if (s_sp.lit || was) {
    glBindTexture(GL_TEXTURE_2D, s_sp_light);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SP_LW, SP_LH * 2, GL_RGBA, GL_UNSIGNED_BYTE, s_sp.light);
  }
  was = s_sp.lit;
  if (s_sp.box[2] >= 0 && s_sp.active) {
    glBindTexture(GL_TEXTURE_2D, s_sp_halo);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SP_CW, SP_CH, GL_RGBA, GL_UNSIGNED_BYTE, s_sp.halo);
  }
}
/* Additive; with the sheet program in use, placed as the spells' own sheet is. */
static void SpellHalo(float lit)
{
  if (!s_sp.on || !s_sp.active || s_sp.box[2] < 0) return;
  const float x0 = (float)s_sp.box[0], y0 = (float)s_sp.box[1], x1 = (float)s_sp.box[2] + 1, y1 = (float)s_sp.box[3] + 1;
  glBlendFunc(GL_ONE, GL_ONE);
  Bind(0, s_sp_halo);
  glUniform1f(BU(B_FLAT, "uWide"), -2);
  glUniform4f(BU(B_FLAT, "uBox"), (x0 - SP_PAD) * 4 - 128, BAT_ROW - y0 * 4, (x1 - SP_PAD) * 4 - 128, BAT_ROW - y1 * 4);
  glUniform4f(BU(B_FLAT, "uUV"), x0 / SP_CW, y0 / SP_CH, x1 / SP_CW, y1 / SP_CH);
  glUniform1f(BU(B_FLAT, "uHalo"), (.55f + .45f * s_sp.flash) * lit);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}
/* Smoke goes under the spells' own drawings and the numbers, the rest over. */
static void SpellSparks(const Mat *vp, float across, float up, float lit, int smoke)
{
  static float v[SP_PARTS * 6][11];
  int n = 0;
  if (!s_sp.on) return;
  for (int i = 0; i < SP_PARTS; i++) {
    const SpPart *p = &s_sp.part[i];
    if (!p->on || (p->shape == SP_SMOKE) != smoke) continue;
    float c[2][4];
    for (int e = 0; e < 2; e++) {
      float w[3];
      for (int k = 0; k < 3; k++) w[k] = p->at[k] - (e && p->shape == SP_STREAK ? p->go[k] * 3.2f : 0);
      for (int k = 0; k < 4; k++) c[e][k] = vp->m[k] * w[0] + vp->m[4 + k] * w[1] + vp->m[8 + k] * w[2] + vp->m[12 + k];
    }
    if (c[0][3] < 60) continue;
    const float t = p->age / p->life, in = p->age < 5 ? (p->age + 1) / 6 : 1;
    float a = in * (1 - t) * (t < .5f ? 1 : 2 * (1 - t)) * 1.5f, size = p->size, col[4] = {p->rgb[0], p->rgb[1], p->rgb[2], 0};
    if (a > 1) a = 1;
    if (p->hot == 1) { col[1] *= 1 - t * .75f; col[2] *= (1 - t) * (1 - t); size *= 1 - t * .4f; }
    if (p->shape == SP_STAR) a *= .55f + .45f * sinf(p->age * .55f + (float)i);
    if (smoke) { size *= 1 + t * 1.5f; a *= (p->rgb[2] > .5f ? .16f : .34f) * s_sp.pale; col[3] = 1; }
    if (p->shape == SP_SOFT || p->shape == SP_STAR) size *= p->shape == SP_SOFT ? 2.0f : 1.6f;
    /* a quad facing the screen, or lying along the way it flies */
    float ux = 1, uy = 0, len = 0;
    if (p->shape == SP_STREAK) {
      const float dx = (c[0][0] / c[0][3] - c[1][0] / c[1][3]) / across, dy = (c[0][1] / c[0][3] - c[1][1] / c[1][3]) / up;
      len = sqrtf(dx * dx + dy * dy) * c[0][3] * .5f;
      const float l = len * 2 / c[0][3];
      if (l > 1e-6f) { ux = dy / l; uy = -dx / l; }        /* side; its way is (-uy, ux) */
    }
    static const float q[6][2] = {{-1,-1},{1,-1},{-1,1},{-1,1},{1,-1},{1,1}};
    for (int k = 0; k < 6; k++, n++) {
      const float s = q[k][0] * size, l = q[k][1] * (size + len) - len;
      float x = p->shape == SP_STREAK ? ux * s - uy * l : s, y = p->shape == SP_STREAK ? uy * s + ux * l : q[k][1] * size;
      if (p->shape == SP_RING) {                           /* it lies on the floor */
        const float w[3] = {p->at[0] + q[k][0] * size, p->at[1], p->at[2] + q[k][1] * size};
        for (int e = 0; e < 4; e++) c[0][e] = vp->m[e] * w[0] + vp->m[4 + e] * w[1] + vp->m[8 + e] * w[2] + vp->m[12 + e];
        const float o[11] = {c[0][0], c[0][1], c[0][2], c[0][3], q[k][0], q[k][1], SP_RING, col[0] * a * lit, col[1] * a * lit, col[2] * a * lit, 0};
        memcpy(v[n], o, sizeof o);
        continue;
      }
      if (p->shape == SP_SHAFT) y = (q[k][1] * .5f + .5f) * p->fall;
      const float o[11] = {c[0][0] + x * across, c[0][1] + y * up, c[0][2], c[0][3], q[k][0], q[k][1], (float)p->shape,
                           col[0] * a * lit, col[1] * a * lit, col[2] * a * lit, col[3] * a};
      memcpy(v[n], o, sizeof o);
    }
  }
  if (!n) return;
  glUseProgram(s_sp_prog);
  glBindVertexArray(s_sp_vao);
  glBindBuffer(GL_ARRAY_BUFFER, s_sp_vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof v, NULL, GL_STREAM_DRAW);
  glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)((size_t)n * sizeof v[0]), v);
  glDrawArrays(GL_TRIANGLES, 0, n);
  glBindVertexArray(s_vao);
}

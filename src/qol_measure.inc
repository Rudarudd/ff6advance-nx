/* Final Fantasy VI — what the 3D world map costs, measured where it runs.
 * Part of qol_voxel.c, in builds made with VOX_MEASURE only (or with FF6_MEASURE
 * set): stand still on the map, and in about half a minute the figures come up. */
#ifndef VOX_MEASURE
#define VOX_MEASURE 0
#endif
enum { M_NO_LAND = 1, M_ONLY_SHAPES = 2, M_PLAIN = 4, M_FETCH = 8, M_FLOW = 16, M_ORIGINAL = 32 };
static const struct { const char *name; int rows, flags, rad; unsigned clocks; } kCase[] = {
  {"QUADROS POR SEGUNDO HOJE", 0, M_FLOW, 0, 0},
  {"QUADROS POR SEGUNDO ORIGINAL", 0, M_FLOW | M_ORIGINAL, 0, 0},
  {"MAPA EM 720 LINHAS", 720, 0, 0, 0},
  {"MAPA EM 540 LINHAS", 540, 0, 0, 0},
  {"MAPA EM 360 LINHAS", 360, 0, 0, 0},
  {"540 SEM O RELEVO", 540, M_NO_LAND, 0, 0},
  {"540 SO AS FORMAS", 540, M_ONLY_SHAPES, 0, 0},
  {"540 COR SIMPLES", 540, M_PLAIN, 0, 0},
  {"540 COR E TEXTURA", 540, M_FETCH, 0, 0},
  {"540 METADE DO ALCANCE", 540, 0, 450, 0},
  {"540 PLACA EM 307", 540, 0, 0, GPU_307},
  {"QUADROS POR SEGUNDO EM 307", 0, M_FLOW, 0, GPU_307},
};
enum { M_CASES = sizeof kCase / sizeof *kCase, M_WARM = 10, M_TAKE = 20, M_FLOW_FRAMES = 240 };
static struct {
  int on, at, frame, sims, still;
  double cpu[M_CASES], all[M_CASES], guest, guests, since;
  int mhz[M_CASES][3];
  double timer, timer_battle;
  int battles, rows_battle;
  uint64_t t;
} s_m;
static int Measuring(void) { return s_m.on && s_m.at < M_CASES; }
static double Now(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }
static int MeasureFlags(void) { return Measuring() && s_m.still > 120 ? kCase[s_m.at].flags : 0; }

static void Clocks(int out[3])
{
  out[0] = out[1] = out[2] = 0;
#ifdef __SWITCH__
  static const PcvModuleId kModule[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
  if (R_FAILED(clkrstInitialize())) return;
  for (int i = 0; i < 3; i++) {
    ClkrstSession c;
    u32 hz = 0;
    if (R_FAILED(clkrstOpenSession(&c, kModule[i], 3))) continue;
    if (R_SUCCEEDED(clkrstGetClockRate(&c, &hz))) out[i] = (int)(hz / 1000000);
    clkrstCloseSession(&c);
  }
  clkrstExit();
#endif
}
static void MeasureDone(void)
{
  static char text[M_CASES + 4][64];
  const char *line[M_CASES + 4];
  int n = 0;
  snprintf(text[n++], 64, "%-29s %6s %6s", "PARTE", "TOTAL", "PLACA");
  for (int i = 0; i < M_CASES; i++) {
    if (kCase[i].flags & M_FLOW) snprintf(text[n++], 64, "%-29s %6.1f", kCase[i].name, s_m.all[i]);
    else snprintf(text[n++], 64, "%-29s %6.1f %6d", kCase[i].name, s_m.all[i], s_m.mhz[i][1]);
  }
  snprintf(text[n++], 64, "PROCESSADOR: JOGO %.1f  MAPA %.1f  RELOGIO %.1f", s_m.guest * 1000 / (s_m.guests > 0 ? s_m.guests : 1), s_m.cpu[3], s_m.timer);
  snprintf(text[n++], 64, "CPU %d  PLACA %d  MEMORIA %d MHZ", s_m.mhz[0][0], s_m.mhz[0][1], s_m.mhz[0][2]);
  for (int i = 0; i < n; i++) { line[i] = text[i]; fprintf(stderr, "[measure] %s\n", text[i]); }
  fflush(stderr);
  QolMenuNote("MEDIDAS DO MAPA 3D", line, n);
}
static void MeasureNext(void)
{
  Clocks(s_m.mhz[s_m.at]);
  if (s_m.at == 3) s_m.timer = s_load.ms;
  s_m.at++;
  s_m.frame = s_m.sims = 0;
  s_clocks = s_m.at < M_CASES && kCase[s_m.at].clocks ? kCase[s_m.at].clocks : GPU_460;
  if (s_m.at == M_CASES) MeasureDone();
}
/* A battle's own page: shown on the map after it. */
static void MeasureBattle(double guest)
{
  static struct { int n, shown, mhz[3]; double since, last, guest, rest; } b;
  if (!s_m.on) return;
  if (SnesOpenGLSceneShown && !s_v.valid) {
    if (++b.n <= 120) { b.since = Now(); s_m.battles = 0; b.guest = b.rest = 0; return; }
    b.guest += guest; b.rest += s_power.rest; b.last = Now();
    b.shown = (int)s_m.battles;
    if (b.n % 60 == 0) Clocks(b.mhz);
    return;
  }
  if (b.n > 300 && s_v.valid) {
    static char text[5][64];
    const char *line[5];
    const int n = b.n - 120;
    snprintf(text[0], 64, "QUADROS POR SEGUNDO %.1f", b.shown / (b.last - b.since));
    snprintf(text[1], 64, "QUADROS DO JOGO POR SEGUNDO %.1f", n / (b.last - b.since));
    snprintf(text[2], 64, "PROCESSADOR: JOGO %.1f  PINTURA %.1f", b.guest * 1000 / n, b.rest / n);
    snprintf(text[3], 64, "RELOGIO DA PLACA %.1f EM %d LINHAS", s_m.timer_battle, s_m.rows_battle);
    snprintf(text[4], 64, "CPU %d  PLACA %d  MEMORIA %d MHZ", b.mhz[0], b.mhz[1], b.mhz[2]);
    for (int i = 0; i < 5; i++) { line[i] = text[i]; fprintf(stderr, "[measure] battle: %s\n", text[i]); }
    fflush(stderr);
    QolMenuNote("MEDIDAS DA BATALHA 3D", line, 5);
    s_m.at = M_CASES;                                      /* one page at a time */
  }
  if (s_v.valid) { b.n = 0; s_m.battles = 0; }
}
/* Each simulated frame on the map; guest: what the game itself took. */
static void MeasureFrame(double guest)
{
  MeasureBattle(guest);
  if (!Measuring()) return;
  if (!s_v.valid || !s_v.walking) { s_m.still = s_m.frame = s_m.sims = 0; return; }
  if (++s_m.still <= 120) return;
  if (!(kCase[s_m.at].flags & M_FLOW)) return;
  if (++s_m.sims == 60) { s_m.frame = 0; s_m.since = Now(); }   /* the pace settles first */
  if (s_m.sims > 60 && !s_m.at) { s_m.guest += guest; s_m.guests++; }
  if (s_m.sims == 60 + M_FLOW_FRAMES) { s_m.all[s_m.at] = s_m.frame / (Now() - s_m.since); MeasureNext(); }
}
static void MeasureBegin(void)
{
  if (!Measuring()) return;
  if (kCase[s_m.at].flags & M_FLOW) { s_m.frame++; return; }
  glFinish();
  s_m.t = SDL_GetPerformanceCounter();
}
static void MeasureEnd(void)
{
  if (!Measuring() || s_m.still <= 120 || (kCase[s_m.at].flags & M_FLOW)) return;
  const double ms = 1000.0 / (double)SDL_GetPerformanceFrequency();
  const uint64_t sent = SDL_GetPerformanceCounter();
  glFinish();
  if (++s_m.frame <= M_WARM) return;
  s_m.cpu[s_m.at] += (double)(sent - s_m.t) * ms / M_TAKE;
  s_m.all[s_m.at] += (double)(SDL_GetPerformanceCounter() - s_m.t) * ms / M_TAKE;
  if (s_m.frame == M_WARM + M_TAKE) MeasureNext();
}
/* The land with less in its colours: none, or only what it reads from memory. */
static const char kPlainF[] = GLSL(
  in vec3 w; flat in int n; flat in int col; out vec4 o;
  void main() { o = vec4(vec3(.3 + float(n) * .1, .4, float(col) / 255.), 1.); });
static const char kFetchF[] = GLSL(
  in vec3 w; flat in int n; flat in int col; out vec4 o; uniform usampler2D uMap; uniform sampler2D uPal;
  void main() {
    ivec2 t = ivec2(floor(w.xz)) & 4095; uvec4 T = texelFetch(uMap, t, 0) + texelFetch(uMap, (t + ivec2(n, 0)) & 4095, 0);
    o = vec4(texelFetch(uPal, ivec2(col > 0 ? col : int(T.r & 255u), 0), 0).rgb + float(T.b) * .001, 1.); });
static int MeasureProgram(const Mat *vp)
{
  const int f = MeasureFlags(), p = f & M_FETCH ? P_FETCH : P_PLAIN;
  if (!(f & (M_FETCH | M_PLAIN))) return P_TERRAIN;
  if (!s_prog[p]) s_prog[p] = Program(kTerrainV, p == P_FETCH ? kFetchF : kPlainF, "measure");
  glUseProgram(s_prog[p]);
  glUniformMatrix4fv(U(p, "uVP"), 1, GL_FALSE, vp->m);
  glUniform1i(U(p, "uMap"), 0);
  glUniform1i(U(p, "uPal"), 2);
  return p;
}

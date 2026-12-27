/* Final Fantasy VI — the overworld in voxels: camera, light, sprites.
 * See qol_voxel.h; the model comes from voxel_world.c, battles from qol_battle.inc. */
#include "qol_voxel.h"
#include "qol_widescreen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "common_cpu_infra.h"   /* g_snes */
#include "common_rtl.h"         /* g_ppu */
#include "snes/ppu.h"
#include "snes/snes.h"
#include "qol_ini.h"
#include "qol_menu.h"
#include "voxel_world.h"
#include "desktop/sdl_compat.h"

#ifdef __SWITCH__
enum { SMALL_GPU = 1 };              /* a small GPU: one pass, resolution by its load */
#else
enum { SMALL_GPU = 0 };
#endif
static int s_on = 1, s_bat_on = 1, s_light = SMALL_GPU;

int  QolVoxelEnabled(void) { return s_on; }
void QolVoxelSet(int on) { s_on = !!on; QolIniSet("Voxel", s_on ? "on" : "off"); }
static int s_fld_on = 1;
int  QolField3dEnabled(void) { return s_fld_on; }
void QolField3dSet(int on) { s_fld_on = !!on; QolIniSet("Field3D", s_fld_on ? "on" : "off"); }
int  QolBattle3dEnabled(void) { return s_bat_on; }
void QolBattle3dSet(int on) { s_bat_on = !!on; QolIniSet("Battle3D", s_bat_on ? "on" : "off"); }

#include "gl_core_3_1.h"
#ifdef __SWITCH__
#include <switch.h>
#endif
#include "snes_savestate_menu.h"
#include "snes_rewind.h"

#ifdef _WIN32
/* Legacy Win32 memory-model macros conflict with C and GLSL identifiers. */
#undef near
#undef far
#undef small
#endif
static int s_steady_camera;
static int s_depth_of_field = 1;

extern int (*SnesOpenGLScene)(int drawable_w, int drawable_h);
extern int SnesOpenGLSceneLate, SnesOpenGLSceneShown;

/* ── the game's world module, read from WRAM ────────────────────────────── */
enum {
  W_MOVE = 0x20, W_ALT = 0x2F, W_X = 0x34, W_Y = 0x38, W_ANGLE = 0x72, W_ZOOM = 0x8B, W_KIND = 0xCA,
  W_NMI_BANK = 0x1503, W_AIRSHIP = 0x1F62, W_MAP = 0x1F64, W_FLAGS = 0x1EB7,
  W_BLOCKS = 0x6F50, W_TILES = 0x7350, W_ROWS = 0x9350, W_FRAME_PTR = 0x93D0, W_FRAMES = 0x95D0,
  W_ANIM = 0xB5D0, W_PAL = 0xE000, W_TILEMAP = 0x10000
};
static const uint8_t *Ram(void) { return g_snes->ram; }
static int R16(int a) { return Ram()[a] | Ram()[a + 1] << 8; }

/* The world map in normal play: walking, chocobo or airship, in either world. */
static int OnWorldMap(void)
{
  if (!g_snes || !g_ppu || (g_ppu->bgmode & 7) != 7) return 0;
  const uint8_t *r = Ram();
  return r[W_NMI_BANK] == 0xEE && (R16(W_MAP) & 0x1FF) < 2 && r[W_MOVE] >= 1 && r[W_MOVE] <= 3 &&
         r[W_KIND] >= 1 && r[W_KIND] <= 0x0B && r[W_KIND] != 4 && r[W_KIND] != 5;
}

/* ── building the model on a worker, so the game never waits ────────────── */
typedef struct { int world; uint64_t key; uint8_t map[65536], px[65536], pal[384]; VoxWorld *out; } Job;
static Job *s_job;
static SDL_Thread *s_thread;
static SDL_atomic_t s_done;
static VoxWorld *s_world[2];
static uint64_t s_key[2];
static int s_tick = -1, s_wait;

static const float kDirs[2][3] = {{-.45f,.80f,.40f},{-.62f,.55f,.42f}};      /* to the sun */

static uint64_t Key(void)
{
  uint64_t h = 1469598103934665603ull, v;
  const uint8_t *r = Ram();
  for (int i = 0; i < 65536; i += 8) { memcpy(&v, r + W_TILEMAP + i, 8); h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
  for (int i = 0; i < 1024; i += 8) { memcpy(&v, r + W_BLOCKS + i, 8); h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
  return h;
}
static int SDLCALL Work(void *p)
{
  Job *j = p;
#ifdef __SWITCH__
  /* Away from the game's core, and below the line drawing that shares this one. */
  svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
  svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
#endif
  const Uint32 t0 = SDL_GetTicks();
  j->out = VoxWorldBuild(j->world, j->map, j->px, j->pal);
  if (j->out && (!VoxWorldMesh(j->out) || (s_light && !VoxWorldDark(j->out, kDirs[j->world])))) { VoxWorldFree(j->out); j->out = NULL; }
  if (j->out) fprintf(stderr, "[voxel] world %d ready in %u ms: %d quads\n", j->world, (unsigned)(SDL_GetTicks() - t0), j->out->start[VOX_NC * 5 * VOX_NC]);
  else fprintf(stderr, "[voxel] no memory for the world; keeping the original map\n");
  SDL_AtomicSet(&s_done, 1);
  return 0;
}
static void Start(int world, uint64_t key)
{
  Job *j = calloc(1, sizeof *j);
  if (!j) return;
  const uint8_t *r = Ram();
  j->world = world; j->key = key;
  memcpy(j->map, r + W_TILEMAP, 65536);
  for (int b = 0; b < 256; b++) for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
    const int t = r[W_BLOCKS + b * 4 + (y >> 3) * 2 + (x >> 3)];
    const uint8_t two = r[W_TILES + t * 32 + (y & 7) * 4 + (x & 7) / 2];
    const uint8_t row = r[W_ROWS + t / 2];
    j->px[b * 256 + y * 16 + x] = (uint8_t)((x & 1 ? two >> 4 : two & 15) | (t & 1 ? row >> 4 : row & 15) << 4);
  }
  for (int i = 0; i < 128; i++) {
    const int c = R16(W_PAL + i * 2);
    for (int k = 0; k < 3; k++) j->pal[i * 3 + k] = (uint8_t)((c >> k * 5 & 31) * 255 / 31);
  }
  SDL_AtomicSet(&s_done, 0);
  s_job = j;
#if SNESRECOMP_SDL3
  s_thread = SDL_CreateThread(Work, "voxel world", j);
#else                          /* the console's default stack is too small */
  s_thread = SDL_CreateThreadWithStackSize(Work, "voxel world", 1 << 20, j);
#endif
  if (!s_thread) Work(j);
}

/* ── OpenGL ─────────────────────────────────────────────────────────────── */
enum { SPR = 128, SPR_FOOT = 96 };
static int SM = 2048;                                       /* shadow map size */
static int s_ready, s_failed, s_gl_world = -1;
static GLuint s_mesh_vao, s_mesh;
typedef void (GL_APIENTRY *MultiDraw)(GLenum, const GLsizei *, GLenum, const void *const *, GLsizei, const GLint *);
static MultiDraw s_multi;
static GLuint s_prog[10], s_vao, s_ebo, s_shadow, s_shadow_fbo;
static GLuint s_tex_map, s_tex_pal, s_tex_player, s_tex_ship, s_tex_hud, s_tex_menu;
static GLuint s_c0, s_d0, s_f0, s_c1, s_f1, s_b[2], s_fb[2];
static int s_w, s_h;
static unsigned s_frame, s_drawn;
enum { P_TERRAIN, P_DEPTH, P_SPRITE, P_DOF, P_BLOOM, P_FINAL, P_FLAT, P_SOFT, P_PLAIN, P_FETCH };

#define GLSL(...) "#version 330 core\n" #__VA_ARGS__
static const char kFull[] = GLSL(
  out vec2 v;
  void main() { v = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(v * 2. - 1., 0., 1.); });
#define TEXT(...) #__VA_ARGS__
#define LIGHT TEXT( \
  uniform vec3 uSun; uniform vec3 uSunC; uniform vec3 uSky; uniform vec3 uFog; uniform vec4 uFocus; \
  uniform mat4 uSM; uniform sampler2DShadow uShadow; \
  float shadow(vec3 p, vec3 n) { \
    vec3 s = (uSM * vec4(p + n * .7, 1.)).xyz * .5 + .5; \
    if (any(lessThan(s, vec3(.002))) || any(greaterThan(s, vec3(.998)))) return 1.; \
    float a = 0.; \
    for (int i = -1; i < 2; i++) for (int j = -1; j < 2; j++) \
      a += texture(uShadow, vec3(s.xy + vec2(i, j) / 2048., s.z - .0012)); \
    return a / 9.; } \
  /* the small GPU has no later pass for this */ \
  vec3 tone(vec3 c) { \
    if (!SMALL_GPU) return c; \
    c = (c * (2.51 * c + .03)) / (c * (2.43 * c + .59) + .14); \
    c = pow(clamp(c, 0., 1.), vec3(1. / 2.2)); return mix(vec3(dot(c, vec3(.3, .59, .11))), c, 1.14); } \
  vec3 fog(vec3 c, vec3 p) { return mix(c, uFog, smoothstep(uFocus.w * .5, uFocus.w, distance(p.xz, uFocus.xz))); })
#define GLSL_LIT(...) "#version 330 core\n" LIGHT "\n" #__VA_ARGS__

static const char kTerrainV[] = GLSL(
  layout(location = 0) in ivec4 a; uniform mat4 uVP; uniform vec2 uC;
  out vec3 w; flat out int n; flat out int col;
  void main() {
    n = a.w & 7; col = a.w >> 3; w = vec3(a.xyz) * .5;
    w.xz += 4096. * floor((uC - w.xz) / 4096. + .5);
    gl_Position = uVP * vec4(w, 1.); });
static const char kTerrainF[] = GLSL_LIT(
  in vec3 w; flat in int n; flat in int col; out vec4 o;
  uniform usampler2D uMap; uniform sampler2D uPal; uniform vec4 uBlob[2];
  uniform float uTime; uniform vec3 uEye; uniform vec3 uSea;
  const vec3 NN[5] = vec3[5](vec3(0, 1, 0), vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 0, 1), vec3(0, 0, -1));
  float hash(vec3 p) { p = fract(p * .1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
  void main() {
    vec3 N = NN[n]; vec3 q = w - N * .5; ivec2 t = ivec2(floor(q.xz)) & 4095;
    uvec4 T = texelFetch(uMap, t, 0); uvec4 G = n > 0 ? texelFetch(uMap, (t + ivec2(N.xz)) & 4095, 0) : T;
    int k = col > 0 ? col : int(T.r); float aux = float(T.b) / 255.;
    vec3 c = pow(texelFetch(uPal, ivec2(k, 0), 0).rgb, vec3(2.2)) * 1.25;
    int h = int(T.g); bool sea = col == 0 && h == 0; float ao = 1.;
    if (n == 0 && col == 0) ao = aux;
    if (n > 0 && col == 0) {
      int g = int(G.g);
      ao = mix(.62, 1., clamp((q.y - float(g) + max(0., 4. - float(h - g))) / 6., 0., 1.));
    }
    if (col == 255) {                                      /* VOX_FIRE */
      o = vec4(tone(vec3(2.1, .72, .10) * (1. + .22 * sin(uTime * 9. + w.x) * sin(uTime * 5.3 + w.z))), 1.); return; }
    float jit = n == 0 && col == 0 && h == 6 ? 1. : .93 + .14 * hash(floor(q));
    float L = max(dot(N, uSun), 0.); float sh = 0.;
    if (SMALL_GPU) {
      sh = clamp(w.y - float(G.a) + 1., 0., 1.);
      for (int i = 0; i < 2; i++) if (w.y < uBlob[i].w) sh *= smoothstep(.55, 1., distance(w.xz, uBlob[i].xy) / uBlob[i].z);
    } else if (L > 0.) sh = shadow(w, N);
    vec3 amb = uSky * (n == 0 ? 1. : col > 0 && n == 4 ? 1.7 : .72 + .12 * N.z);
    if (sea) {
      ao = 1.;
      float t1 = uTime * .6; vec2 s = floor(w.xz);
      float wv = sin(s.x * .21 + t1) + sin(s.y * .27 - t1 * 1.3) + sin((s.x + s.y) * .13 + t1 * .7);
      float near = aux;
      c = mix(c, uSea, .6) * (1. + near * .9);
      c = mix(c, vec3(.55, .48, .46), step(.80, near + .10 * sin(uTime * 1.6 + s.x * .4 + s.y * .3)) * .55);
      vec3 V = normalize(uEye - w);
      vec3 R = reflect(-V, normalize(vec3(wv * .035, 1., cos(s.x * .19 - t1) * .05)));
      c += min(uSunC * sh * pow(max(dot(R, uSun), 0.), 300.) * .3, vec3(.10)) + uSky * .10 * pow(1. - max(V.y, 0.), 3.);
      c += uSunC * sh * step(.996, hash(vec3(s, floor(uTime * 2.5)))) * .35;
    }
    o = vec4(tone(fog(c * jit * (amb * ao + uSunC * L * sh * mix(1., ao, .4)), w)), 1.);
  });
static const char kDepthV[] = GLSL(
  layout(location = 0) in ivec4 a; uniform mat4 uVP; uniform vec2 uC;
  void main() {
    vec3 w = vec3(a.xyz) * .5;
    w.xz += 4096. * floor((uC - w.xz) / 4096. + .5);
    gl_Position = uVP * vec4(w, 1.); });
static const char kDepthF[] = GLSL(void main() {});
/* A 2D character: SPR x SPR texels, its foot at SPR_FOOT, one texel per voxel. */
static const char kSpriteV[] = GLSL(
  uniform mat4 uVP; uniform vec3 uPos; uniform vec3 uR; uniform vec3 uU; out vec2 v; out vec3 w;
  void main() {
    vec2 q = vec2(gl_VertexID & 1, gl_VertexID >> 1); v = q;
    w = uPos + uR * (q.x * 128. - 64.) + uU * (96. - q.y * 128.);
    gl_Position = uVP * vec4(w, 1.); });
static const char kSpriteF[] = GLSL_LIT(
  in vec2 v; in vec3 w; out vec4 o; uniform sampler2D uTex; uniform float uCast; uniform vec3 uPos; uniform float uDark;
  void main() {
    vec4 c = texture(uTex, v); if (c.a < .5) discard;
    if (uCast > 1.5) {
      vec2 e = vec2(1. / 128., 0.);
      float in4 = min(min(texture(uTex, v + e.xy).a, texture(uTex, v - e.xy).a), min(texture(uTex, v + e.yx).a, texture(uTex, v - e.yx).a));
      o = in4 < .5 ? vec4(.40, .60, 1., .85) : vec4(.04, .10, .34, .6); return;
    }
    if (uCast > .5) { o = vec4(0.); return; }
    vec3 k = pow(c.rgb, vec3(2.2)) * 1.05;
    float s = SMALL_GPU ? clamp(w.y - uDark + 1., 0., 1.) : shadow(vec3(uPos.x, w.y, uPos.z) + uSun * 6., vec3(0., 1., 0.));
    o = vec4(tone(fog(k * (uSky * .95 + uSunC * .5 * s), uPos)), 1.);
  });
static const char kDofF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform sampler2D uD; uniform vec2 uPx; uniform vec4 uL;
  float coc(vec2 p) {
    float d = texture(uD, p).r * 2. - 1.;
    float z = 2. * uL.x * uL.y / (uL.y + uL.x - d * (uL.y - uL.x));
    return clamp(abs(z - uL.z) / uL.z * uL.w - .28, 0., 1.); }
  void main() {
    float c0 = coc(v); vec3 s = texture(uT, v).rgb; float W = 1.;
    if (c0 < .02) { o = vec4(s, 1.); return; }
    for (int i = 0; i < 18; i++) {
      float r = sqrt((float(i) + .5) / 18.); float a = float(i) * 2.39996;
      vec2 p = v + vec2(cos(a), sin(a)) * r * c0 * uPx * 9.;
      float w = max(smoothstep(0., 1., coc(p) / max(r * c0, .05)), .02);
      s += texture(uT, p).rgb * w; W += w; }
    o = vec4(s / W, 1.); });
static const char kBloomF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform vec2 uPx; uniform float uCut;
  void main() {
    vec3 s = vec3(0.); float W = 0.;
    for (int i = -6; i < 7; i++) {
      float w = exp(-float(i * i) / 14.); vec3 c = texture(uT, v + uPx * float(i)).rgb;
      if (uCut > 0.) { float l = max(c.r, max(c.g, c.b)); c *= max(l - uCut, 0.) / max(l, 1e-4); }
      s += c * w; W += w; }
    o = vec4(s / W, 1.); });
static const char kFinalF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform sampler2D uB; uniform float uLit;
  void main() {
    vec3 c = texture(uT, v).rgb + texture(uB, v).rgb * .9;
    c = (c * (2.51 * c + .03)) / (c * (2.43 * c + .59) + .14);
    c = pow(clamp(c, 0., 1.), vec3(1. / 2.2)); c = mix(vec3(dot(c, vec3(.3, .59, .11))), c, 1.14);
    vec2 q = v - .5; o = vec4(c * (1. - dot(q, q) * .55) * uLit, 1.); });
/* The small GPU's last pass: the picture grows to the window, softer far from its middle. */
static const char kSoftF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform vec2 uPx; uniform float uLit;
  void main() {
    vec2 r = uPx * clamp((abs(v.y - .45) - .2) * 5., .25, 1.); vec2 s = vec2(r.x, -r.y);
    vec3 c = (texture(uT, v).rgb * 2. + texture(uT, v + r).rgb + texture(uT, v - r).rgb + texture(uT, v + s).rgb + texture(uT, v - s).rgb) / 6.;
    vec2 q = v - .5; o = vec4(c * (1. - dot(q, q) * .55) * uLit, 1.); });
/* A plain picture over the scene: the mini-map, the options panel. */
static const char kFlatV[] = GLSL(
  uniform vec4 uBox; out vec2 v;
  void main() { v = vec2(gl_VertexID & 1, gl_VertexID >> 1); gl_Position = vec4(uBox.xy + uBox.zw * v, 0., 1.); });
static const char kFlatF[] = GLSL(
  in vec2 v; out vec4 o; uniform sampler2D uT; uniform float uLit;
  void main() { vec4 c = texture(uT, v); o = vec4(c.rgb * uLit, c.a); });

static GLuint Program(const char *vs, const char *fs, const char *name)
{
  GLuint p = glCreateProgram();
  for (int i = 0; i < 2; i++) {
    const char *src = i ? fs : vs;
    GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    GLint ok = 0;
    enum { VERSION = sizeof "#version 330 core\n" - 1 };
    const char *part[] = {"#version 330 core\n", s_light ? "const bool SMALL_GPU = true;\n" : "const bool SMALL_GPU = false;\n", src + VERSION};
    glShaderSource(s, 3, part, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof log, NULL, log);
      fprintf(stderr, "[voxel] %s: %s\n", name, log);
      s_failed = 1;
    }
    glAttachShader(p, s);
    glDeleteShader(s);
  }
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { fprintf(stderr, "[voxel] %s: link failed\n", name); s_failed = 1; }
  return p;
}
static GLint U(int p, const char *n) { return glGetUniformLocation(s_prog[p], n); }

static GLuint Texture(GLint ifmt, int w, int h, GLenum fmt, GLenum type, const void *px, GLint filter)
{
  GLuint t;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, px);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return t;
}
/* An empty picture: Refresh() starts from there. */
static GLuint Blank(int w, int h, GLint filter)
{
  void *zero = calloc((size_t)w * (size_t)h, 4);
  if (!zero) s_failed = 1;
  const GLuint t = Texture(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, zero, filter);
  free(zero);
  return t;
}
static GLuint Target(GLuint color, GLuint depth)
{
  GLuint f;
  glGenFramebuffers(1, &f);
  glBindFramebuffer(GL_FRAMEBUFFER, f);
  if (color) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
  else { glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE); }
  if (depth) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) s_failed = 1;
  return f;
}
/* One shader, or the rest: 1 when all is there. */
static int InitGl(void)
{
  static int at;
  static const char *const src[8][3] = {
    {kTerrainV, kTerrainF, "terrain"}, {kDepthV, kDepthF, "depth"}, {kSpriteV, kSpriteF, "sprite"},
    {kFull, kDofF, "dof"}, {kFull, kBloomF, "bloom"}, {kFull, kFinalF, "final"}, {kFlatV, kFlatF, "flat"}, {kFull, kSoftF, "soft"}};
  if (at < 8) { s_prog[at] = Program(src[at][0], src[at][1], src[at][2]); at++; return 0; }
  s_multi = (MultiDraw)SDL_GL_GetProcAddress("glMultiDrawElementsBaseVertex");
  if (!s_multi) s_failed = 1;
  if (s_light) SM = 1024;
  glGenVertexArrays(1, &s_vao);
  glGenVertexArrays(1, &s_mesh_vao);
  glGenBuffers(1, &s_ebo);
  s_shadow = Texture(GL_DEPTH_COMPONENT24, SM, SM, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
  s_shadow_fbo = Target(0, s_shadow);
  s_tex_pal = Texture(GL_RGB8, 256, 1, GL_RGB, GL_UNSIGNED_BYTE, NULL, GL_NEAREST);
  s_tex_player = Blank(SPR, SPR, GL_NEAREST);
  s_tex_ship = Blank(SPR, SPR, GL_NEAREST);
  s_tex_hud = Blank(256, 224, GL_NEAREST);
  s_ready = 1;
  return 1;
}
static void Resize(int w, int h)
{
  if (w == s_w && h == s_h) return;
  if (s_f0) {
    const GLuint t[] = {s_c0, s_d0, s_c1, s_b[0], s_b[1]}, f[] = {s_f0, s_f1, s_fb[0], s_fb[1]};
    glDeleteTextures(5, t);
    glDeleteFramebuffers(4, f);
  }
  s_w = w; s_h = h;
  const GLint fmt = s_light ? GL_RGBA8 : GL_RGBA16F;
  const GLenum type = s_light ? GL_UNSIGNED_BYTE : GL_HALF_FLOAT;
  s_c0 = Texture(fmt, w, h, GL_RGBA, type, NULL, GL_LINEAR);
  s_d0 = Texture(GL_DEPTH_COMPONENT24, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL, GL_NEAREST);
  s_f0 = Target(s_c0, s_d0);
  s_c1 = s_f1 = 0;
  if (!s_light) {
    s_c1 = Texture(fmt, w, h, GL_RGBA, type, NULL, GL_LINEAR);
    s_f1 = Target(s_c1, 0);
  }
  for (int i = 0; i < 2; i++) {
    s_b[i] = Texture(fmt, w / 4, h / 4, GL_RGBA, type, NULL, GL_LINEAR);
    s_fb[i] = Target(s_b[i], 0);
  }
}
/* The world's textures and mesh, one step of 4 MB a call; 1 when it is there. */
static int UseWorld(int world)
{
  static int loading = -1, quads, rows;
  static const VoxWorld *from;
  const VoxWorld *W = s_world[world];
  if (s_gl_world == world) return 1;
  if (loading != world || from != W) {
    if (!s_tex_map) s_tex_map = Texture(GL_RGBA8UI, VOX_N, VOX_N, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, NULL, GL_NEAREST);
    if (s_mesh) glDeleteBuffers(1, &s_mesh);
    s_mesh = 0;
    loading = world; from = W; quads = rows = 0; s_gl_world = -1;
  }
  if (rows < VOX_N) {                                      /* colour, height, light, and where the sun ends */
    enum { SLICE = 256 };
    const size_t at = (size_t)rows * VOX_N;
    uint8_t *px = malloc((size_t)SLICE * VOX_N * 4);
    if (!px) { s_failed = 1; return 0; }
    for (size_t i = 0; i < (size_t)SLICE * VOX_N; i++) {
      px[i * 4] = W->color[at + i]; px[i * 4 + 1] = W->height[at + i];
      px[i * 4 + 2] = W->shade[at + i]; px[i * 4 + 3] = W->dark ? W->dark[at + i] : 0;
    }
    glBindTexture(GL_TEXTURE_2D, s_tex_map);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, rows, VOX_N, SLICE, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, px);
    free(px);
    rows += SLICE;
    return 0;
  }
  const int total = W->start[VOX_NC * 5 * VOX_NC], size = 4 * (int)sizeof(VoxVertex);
  if (!s_mesh) {
    int most = 0;                                          /* one index list, as long as the longest run */
    for (int i = 0; i < VOX_NC * 5; i++) {
      const int k = W->start[(i + 1) * VOX_NC] - W->start[i * VOX_NC];
      if (k > most) most = k;
    }
    uint32_t *e = malloc((size_t)most * 24);
    if (!e) { s_failed = 1; return 0; }
    for (int i = 0; i < most; i++) {
      const uint32_t k = (uint32_t)i * 4, q[6] = {k, k + 1, k + 2, k + 2, k + 1, k + 3};
      memcpy(e + i * 6, q, sizeof q);
    }
    glBindVertexArray(s_mesh_vao);
    glGenBuffers(1, &s_mesh);
    glBindBuffer(GL_ARRAY_BUFFER, s_mesh);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)total * size, NULL, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribIPointer(0, 4, GL_SHORT, 0, NULL);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)most * 24, e, GL_STATIC_DRAW);
    glBindVertexArray(0);
    free(e);
    return 0;
  }
  const int n = total - quads < 131072 ? total - quads : 131072;
  glBindBuffer(GL_ARRAY_BUFFER, s_mesh);
  glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)quads * size, (GLsizeiptr)n * size, W->mesh + (size_t)quads * 4);
  quads += n;
  if (quads < total) return 0;
  loading = -1;
  s_gl_world = world;
  return 1;
}
/* Everything the map's picture needs, over a few frames where that would be felt. */
static int Prepare(int world)
{
  const int whole = s_wait || !s_light;
  while (!s_failed) {
    if (s_ready ? UseWorld(world) : (InitGl(), 0)) return 1;
    if (!whole) return 0;
  }
  return 0;
}

/* ── the game's sprites as pictures ─────────────────────────────────────── */
static void RgbFrom(const Ppu *p, int color, uint8_t out[4])
{
  const int c = p->cgram[color & 255];
  for (int k = 0; k < 3; k++) out[k] = (uint8_t)((c >> k * 5 & 31) * 255 / 31);
  out[3] = 255;
}
static void Rgb(int color, uint8_t out[4]) { RgbFrom(g_ppu, color, out); }
/* One square object; attr as in OAM: tile | flags << 8. Earlier objects win. */
static void ObjectFrom(const Ppu *p, uint8_t *dst, int w, int h, int x, int y, int attr, int size, int alpha)
{
  const int base = (attr & 0x100) ? PPU_objTileAdr2(p) : PPU_objTileAdr1(p), pal = 128 + (attr >> 9 & 7) * 16;
  for (int j = 0; j < size; j++) for (int i = 0; i < size; i++) {
    const int X = x + i, Y = y + j;
    if (X < 0 || Y < 0 || X >= w || Y >= h || dst[(Y * w + X) * 4 + 3]) continue;
    const int sx = attr & 0x4000 ? size - 1 - i : i, sy = attr & 0x8000 ? size - 1 - j : j;
    const int tile = ((attr + (sx >> 3)) & 0x0F) | ((attr + (sy >> 3) * 16) & 0xF0);
    const uint16_t *v = &p->vram[(base + tile * 16 + (sy & 7)) & 0x7FFF];
    const int b = 7 - (sx & 7);
    const int c = (v[0] >> b & 1) | (v[0] >> (b + 8) & 1) << 1 | (v[8] >> b & 1) << 2 | (v[8] >> (b + 8) & 1) << 3;
    if (!c) continue;
    RgbFrom(p, pal + c, &dst[(Y * w + X) * 4]);
    dst[(Y * w + X) * 4 + 3] = (uint8_t)alpha;
  }
}
static void Object(uint8_t *dst, int w, int h, int x, int y, int attr, int size) { ObjectFrom(g_ppu, dst, w, h, x, y, attr, size, 255); }
static void OamObject(uint8_t *dst, int w, int h, int i, int dx, int dy)
{
  static const uint8_t sizes[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
  const int a = g_ppu->oam[i * 2], attr = g_ppu->oam[i * 2 + 1], hi = g_ppu->highOam[i >> 2] >> (i & 3) * 2;
  const int x = (a & 255) - (hi & 1 ? 256 : 0), y = a >> 8;
  if (y >= 0xE0) return;
  Object(dst, w, h, x + dx, y + dy, attr, sizes[PPU_objSize(g_ppu)][hi >> 1 & 1]);
}
static int FrameObjects(int frame) { return frame ? Ram()[W_FRAMES + R16(W_FRAME_PTR + frame * 2)] : 0; }

/* The player (or vehicle): animation objects 20.., centred on x = 128. */
static int PlayerPicture(uint8_t *dst, int walking)
{
  int count = 0, foot = 0;
  for (int e = 0; e < 8; e++) if (!walking || e != 1) {
    int first = 20;
    for (int k = 0; k < e; k++) first += FrameObjects(R16(W_ANIM + k * 8) & 255);
    const int n = FrameObjects(R16(W_ANIM + e * 8) & 255);
    if (!count && n)
      for (int i = first; i < first + n && i < 128; i++) {
        const int y = g_ppu->oam[i * 2] >> 8;
        if (y < 0xE0 && y + 8 > foot) foot = y + 8;
      }
    for (int i = first; i < first + n && i < 128; i++) OamObject(dst, SPR, SPR, i, SPR / 2 - 128, SPR_FOOT - foot);
    count += n;
  }
  return count > 0 && foot > 0;
}
/* The parked airship, always from its largest drawing: distance is the camera's job. */
static void ShipPicture(uint8_t *dst, int world)
{
  const int frame = 0x45 + 3 + (world ? 0x1D : 0), p = R16(W_FRAME_PTR + frame * 2), n = Ram()[W_FRAMES + p];
  int foot = -128;
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < n && i < 40; i++) {
      const int a = W_FRAMES + p + 1 + i * 4, x = (int8_t)Ram()[a], y = (int8_t)Ram()[a + 1];
      if (!pass) { if (y + 8 > foot) foot = y + 8; }
      else Object(dst, SPR, SPR, SPR / 2 + x, SPR_FOOT - foot + y, R16(a + 2), 8);
    }
}
static void Upload(GLuint t, int w, int h, const uint8_t *px)
{
  glBindTexture(GL_TEXTURE_2D, t);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

/* The same as Upload(), when it is not what the texture already holds. */
static void Refresh(GLuint t, int w, int h, const uint8_t *px, uint8_t *held)
{
  const size_t n = (size_t)w * (size_t)h * 4;
  if (!memcmp(px, held, n)) return;
  memcpy(held, px, n);
  Upload(t, w, h, px);
}

/* ── matrices (column major) ────────────────────────────────────────────── */
typedef struct { float m[16]; } Mat;
static Mat Mul(Mat a, Mat b)
{
  Mat o;
  for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) {
    float s = 0;
    for (int k = 0; k < 4; k++) s += a.m[k * 4 + r] * b.m[c * 4 + k];
    o.m[c * 4 + r] = s;
  }
  return o;
}
static float Dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void Norm(float *v) { const float l = sqrtf(Dot(v, v)); for (int i = 0; i < 3; i++) v[i] /= l; }
static void Cross(float *o, const float *a, const float *b)
{
  o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
}
static Mat Look(const float *e, const float *t)
{
  static const float up[3] = {0, 1, 0};
  float x[3], y[3], z[3] = {e[0] - t[0], e[1] - t[1], e[2] - t[2]};
  Norm(z); Cross(x, up, z); Norm(x); Cross(y, z, x);
  return (Mat){{x[0], y[0], z[0], 0, x[1], y[1], z[1], 0, x[2], y[2], z[2], 0, -Dot(x, e), -Dot(y, e), -Dot(z, e), 1}};
}

/* ── the scene ──────────────────────────────────────────────────────────── */
static int BattleFrame(void);
static int FieldFrame(void);
static int s_in_field;
static struct { int valid; float x, z, yaw, alt, zoom, lit; int world, walking, flying, ship; float sx, sz; } s_v;

/* While the map is seen in 3D nobody sees the game's own frame, and painting it
 * is much of a small CPU's work. Saved games' little pictures still come from
 * it, so it is painted now and then: at best while the leader stands still. */
static void SpareFrame(void)
{
  static float x, z;
  static int spared;
  const int still = x == s_v.x && z == s_v.z;
  x = s_v.x; z = s_v.z;
  if (SnesOpenGLSceneShown && spared < (still ? 30 : 180)) { spared++; PpuSetPixelsRequested(false); }
  else spared = 0;
}

/* ── a small GPU: how long a picture takes there decides its resolution ── */
static const struct { int rows; float cost; } kLoad[] = {
  {360, 1}, {432, 1.3f}, {540, 1.9f}, {720, 3.1f}, {900, 4.7f}, {1080, 6.6f}};
static struct {
  int level, hold, asked, read, asking, answers, frames;
  GLuint q[4];
  float ms, sum, worst, cpu;
  int late;                                                /* frames in a row with some left undrawn */
} s_load = {.level = -1};

/* ── the console's speed: for the GPU while something is seen in 3D ─────── */
#ifdef __SWITCH__
int Ff6SwitchPower(int mode, unsigned config);             /* switch_main.c */
#else
static int Ff6SwitchPower(int mode, unsigned config) { (void)mode; (void)config; return 1; }
#endif
enum { FOR_CPU, FOR_GPU, FOR_BOTH };
enum { GPU_460 = 0x92220008, GPU_307 = 0x00020003 };       /* handheld clocks */
static unsigned s_clocks = GPU_460;
static struct { uint64_t t; float rest; int away; } s_power;
static void Power(void)
{
  s_power.t = SDL_GetPerformanceCounter();
  if (!SnesOpenGLSceneShown) { if (++s_power.away >= 30) Ff6SwitchPower(FOR_CPU, 0); return; }
  s_power.away = 0;
  if (s_v.valid) Ff6SwitchPower(FOR_GPU, s_clocks);
  /* A battle also has the game's own frame to paint, line by line: it needs
   * the CPU too, and that one first. */
  else if (!Ff6SwitchPower(FOR_BOTH, 0)) {
    /* Towns and dungeons leave most of it unpainted: like the world map, they need the GPU more. */
    if (s_in_field) Ff6SwitchPower(FOR_GPU, s_clocks); else Ff6SwitchPower(FOR_CPU, 0);
  }
}

#include "qol_measure.inc"

/* Once per game frame: read everything the picture needs. */
static void ReadFrame(void)
{
  PpuSetPixelsRequested(true);
  s_frame++;
  s_v.valid = s_in_field = 0;
  if (BattleFrame() || (s_in_field = FieldFrame()) || !SnesOpenGLScene || !s_on || s_failed) return;
  if (s_job && SDL_AtomicGet(&s_done)) {
    if (s_thread) SDL_WaitThread(s_thread, NULL);
    s_thread = NULL;
    const int w = s_job->world;
    if (s_job->out) {
      if (s_gl_world == w) s_gl_world = -1;                /* textures and meshes are remade */
      VoxWorldFree(s_world[w]);
      s_world[w] = s_job->out;
    }
    s_key[w] = s_job->key;
    free(s_job);
    s_job = NULL;
  }
  if (!OnWorldMap()) { s_tick = -1; return; }
  const int w = R16(W_MAP) & 1;
  if (++s_tick % 30 == 0 && !s_job) {                      /* events change the map */
    const uint64_t k = Key();
    if (k != s_key[w]) Start(w, k);
    if (s_wait && s_thread) { SDL_WaitThread(s_thread, NULL); s_thread = NULL; s_tick = -1; }
  }
  if (!s_world[w] || (s_job && s_job->world == w)) return;
  const uint8_t *r = Ram();
  s_v.world = w;
  s_v.walking = r[W_MOVE] == 3;
  s_v.flying = r[W_MOVE] == 1 && r[W_KIND] == 1;
  s_v.x = (float)(R16(W_X) & 0xFFF) + 8;
  s_v.z = (float)(R16(W_Y) & 0xFFF) + 8;
  s_v.yaw = s_v.walking ? 0 : (R16(W_ANGLE + 1) + r[W_ANGLE] / 256.0f) * 3.14159265f / 180;
  s_v.alt = s_v.walking ? 0 : R16(W_ALT) / 256.0f;
  s_v.zoom = s_v.walking && !s_steady_camera ? R16(W_ZOOM) / (float)0x9000 : 1;
  s_v.lit = PPU_forcedBlank(g_ppu) ? 0 : PPU_brightness(g_ppu) / 15.0f;
  s_v.ship = s_v.walking && (r[W_FLAGS] & 2) && r[W_KIND] == 3;
  s_v.sx = r[W_AIRSHIP] * 16 + 8.0f;
  s_v.sz = r[W_AIRSHIP + 1] * 16 + 8.0f;
  s_v.valid = 1;
  SpareFrame();
}

void QolVoxelAfterFrame(double guest)
{
  ReadFrame();
  Power();
  MeasureFrame(guest);
}

static float s_sun[3], s_focus[4];
/* A row of chunks: the runs of them in view and in the shadow map, as columns
 * counted without wrapping; empty when first > last. */
typedef struct { int z; float d; int first[2], last[2]; } Row;
static int s_quads;                                         /* drawn this frame, for the log */
static int Low(int a, int b) { return a < b ? a : b; }
static int High(int a, int b) { return a > b ? a : b; }
static void DrawChunks(int prog, const VoxWorld *W, const float *at, const float *eye, const Row *row, int n, int shadow)
{
  static GLsizei count[VOX_NC * 5 * 3];
  static GLint base[VOX_NC * 5 * 3];
  static const void *first[VOX_NC * 5 * 3];                 /* all zero: the shared index list */
  int k = 0;
  for (int i = 0; i < n; i++) {
    enum { OUT = 80 };                                      /* objects may reach out of their chunk */
    const Row *q = &row[i];
    const float z = (float)q->z * VOX_CHUNK;
    for (int s = 0; s < 5; s++) {                           /* only sides that can face the viewer */
      int a = q->first[shadow], b = q->last[shadow];
      if (shadow) { if (s && (s < 3 ? s_sun[0] : s_sun[2]) * (s & 1 ? 1 : -1) <= 0) continue; }
      else if (s == 1) b = Low(b, (int)floorf((eye[0] + OUT) / VOX_CHUNK));
      else if (s == 2) a = High(a, (int)floorf((eye[0] - OUT) / VOX_CHUNK) - 1);
      else if (s == 3 ? eye[2] <= z - OUT : s == 4 && eye[2] >= z + VOX_CHUNK + OUT) continue;
      const int32_t *start = W->start + ((q->z & (VOX_NC - 1)) * 5 + s) * VOX_NC;
      while (a <= b) {                                      /* in two where the world wraps */
        const int c = a & (VOX_NC - 1), len = Low(b - a + 1, VOX_NC - c), quads = start[c + len] - start[c];
        a += len;
        if (!quads || k == VOX_NC * 5 * 3) continue;
        count[k] = quads * 6; base[k++] = start[c] * 4;
        s_quads += quads;
      }
    }
  }
  glUniform2f(U(prog, "uC"), at[0], at[2]);
  glBindVertexArray(s_mesh_vao);
  if (k) s_multi(GL_TRIANGLES, count, GL_UNSIGNED_INT, first, k, base);
}
static Mat s_lm;
static const float kSunC[2][3] = {{1.45f,1.36f,1.15f},{1.75f,1.05f,.62f}}, kSky[2][3] = {{.40f,.45f,.54f},{.36f,.32f,.46f}},
                   kFog[2][3] = {{.45f,.55f,.66f},{.30f,.16f,.17f}}, kSea[2][3] = {{.012f,.045f,.16f},{.018f,.014f,.05f}};
static void Lights(int prog, int world)
{
  glUniform3fv(U(prog, "uSun"), 1, s_sun);
  glUniform3fv(U(prog, "uSunC"), 1, kSunC[world]);
  glUniform3fv(U(prog, "uSky"), 1, kSky[world]);
  glUniform3fv(U(prog, "uFog"), 1, kFog[world]);
  glUniform4fv(U(prog, "uFocus"), 1, s_focus);
  glUniformMatrix4fv(U(prog, "uSM"), 1, GL_FALSE, s_lm.m);
  glUniform1i(U(prog, "uShadow"), 7);
}
enum { AS_SEEN, AS_SHADOW, AS_SILHOUETTE };
static void DrawSprite(GLuint tex, const float *pos, const Mat *vp, int cast, float yaw, float pitch)
{
  static const float up[3] = {0, 1, 0};
  float right[3] = {cosf(yaw), 0, -sinf(yaw)}, u[3] = {0, 1, 0};
  if (cast == AS_SHADOW) { Cross(right, up, s_sun); Norm(right); }
  else {                                                   /* lean back a little, keep the drawn height */
    u[0] = -sinf(yaw) * .28f; u[2] = -cosf(yaw) * .28f;
    Norm(u);
    float c = cosf(pitch - atanf(.28f));
    if (c < .6f) c = .6f;
    for (int i = 0; i < 3; i++) u[i] *= .92f / c;
  }
  glUniformMatrix4fv(U(P_SPRITE, "uVP"), 1, GL_FALSE, vp->m);
  glUniform3fv(U(P_SPRITE, "uPos"), 1, pos);
  glUniform3fv(U(P_SPRITE, "uR"), 1, right);
  glUniform3fv(U(P_SPRITE, "uU"), 1, u);
  glUniform1f(U(P_SPRITE, "uCast"), (float)cast);
  glUniform1i(U(P_SPRITE, "uTex"), 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void Bind(int unit, GLuint tex) { glActiveTexture((GLenum)(GL_TEXTURE0 + unit)); glBindTexture(GL_TEXTURE_2D, tex); }
static void Pass(int prog, GLuint fbo, int w, int h, GLuint a, GLuint b, const char *bn)
{
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, w, h);
  glUseProgram(s_prog[prog]);
  Bind(0, a);
  glUniform1i(U(prog, "uT"), 0);
  if (b) { Bind(1, b); glUniform1i(U(prog, bn), 1); }
}
static void Picture(GLuint tex, float x, float y, float w, float h, int dw, int dh, float lit)
{
  glUseProgram(s_prog[P_FLAT]);
  Bind(0, tex);
  glUniform1i(U(P_FLAT, "uT"), 0);
  glUniform1f(U(P_FLAT, "uLit"), lit);
  glUniform4f(U(P_FLAT, "uBox"), x / dw * 2 - 1, 1 - y / dh * 2, w / dw * 2, -h / dh * 2);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static int Top(const VoxWorld *W, float x, float z, int r)
{
  int h = 0;
  for (int j = -r; j <= r; j += r) for (int i = -r; i <= r; i += r) {
    const int v = W->height[((size_t)(((int)z + j) & (VOX_N - 1)) << 12) | (((int)x + i) & (VOX_N - 1))];
    if (v > h) h = v;
  }
  return h;
}
/* What a vehicle must clear here: the lowest flight tops the mountains, towers are taller. */
static float Clearance(const VoxWorld *W, float x, float z)
{
  float top = 58;
  for (int j = -3; j <= 3; j++) for (int i = -3; i <= 3; i++) {
    const int c = (((int)z / VOX_CHUNK + j) & (VOX_NC - 1)) * VOX_NC + (((int)x / VOX_CHUNK + i) & (VOX_NC - 1));
    for (int k = W->first[c]; k >= 0; k = W->places[k].next) {
      const VoxPlace *p = &W->places[k];
      const float y = p->y + W->models[p->model].height * p->size / 2.0f + 4;
      if (y > top && hypotf(p->x - x, p->z - z) < 170) top = y;
    }
  }
  return top - VOX_GROUND;
}
static int Near(const void *a, const void *b)
{
  const float d = ((const Row *)a)->d - ((const Row *)b)->d;
  return d < 0 ? -1 : d > 0;
}

#include "qol_battle.inc"
int  QolSpells3dEnabled(void) { return s_sp.on; }
void QolSpells3dSet(int on) { s_sp.on = !!on; QolIniSet("Spells3D", s_sp.on ? "on" : "off"); }
#include "qol_field.inc"

/* The options panel goes over any scene; then hand the GL state back. */
static int Finish(int dw, int dh, const uint32_t *panel, int pw, int ph)
{
  if (panel) {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!s_tex_menu) s_tex_menu = Texture(GL_RGBA8, pw, ph, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, panel, GL_LINEAR);
    else { Bind(0, s_tex_menu); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, panel); }
    const float ps = dh * .92f / ph, pwid = pw * ps * 7 / 6.0f;
    Picture(s_tex_menu, (dw - pwid) / 2, dh * .04f, pwid, ph * ps, dw, dh, 1);
  }
  glDisable(GL_BLEND);
  glActiveTexture(GL_TEXTURE0);
  glBindVertexArray(0);
  return 1;
}

static int LoadRows(int dh)
{
  if (s_load.level < 0) s_load.level = 2;
  while (s_load.level > 0 && kLoad[s_load.level - 1].rows >= dh) s_load.level--;
  return kLoad[s_load.level].rows < dh ? kLoad[s_load.level].rows : dh;
}
static void LoadBegin(void)
{
  if (!s_load.q[0]) glGenQueries(4, s_load.q);
  while (s_load.read < s_load.asked) {                      /* answers come a few frames late */
    GLuint ready = 0, ns = 0;
    glGetQueryObjectuiv(s_load.q[s_load.read & 3], GL_QUERY_RESULT_AVAILABLE, &ready);
    if (!ready) break;                                      /* never wait for one */
    glGetQueryObjectuiv(s_load.q[s_load.read++ & 3], GL_QUERY_RESULT, &ns);
#ifdef __SWITCH__
    const float ms = ns / 1e6f * 625 / 384;                 /* this GPU's clock ticks are not nanoseconds */
#else
    const float ms = ns / 1e6f;
#endif
    s_load.ms += (ms - s_load.ms) * .1f;
    if (ms > s_load.worst) s_load.worst = ms;
    s_load.sum += ms;
    s_load.answers++;
  }
  s_load.asking = s_load.asked - s_load.read < 4;
  if (s_load.asking) glBeginQuery(0x88BF /* GL_TIME_ELAPSED */, s_load.q[s_load.asked++ & 3]);
}
static void LoadEnd(const char *what, int dh, uint64_t began)
{
  if (s_load.asking) glEndQuery(0x88BF);
  s_load.cpu += (float)(SDL_GetPerformanceCounter() - began) * 1000 / SDL_GetPerformanceFrequency();
  if (++s_load.frames == 300) {
    fprintf(stderr, "[voxel] %s %dx%d on %d rows: gpu=%.1f ms (worst %.1f) cpu=%.1f ms quads=%d undrawn=%d\n",
            what, s_w, s_h, dh, s_load.sum / (s_load.answers ? s_load.answers : 1), s_load.worst, s_load.cpu / 300, s_quads, SnesOpenGLSceneLate);
    s_load.frames = s_load.answers = 0; s_load.sum = s_load.worst = s_load.cpu = 0;
  }
  s_load.late = SnesOpenGLSceneLate ? s_load.late + 1 : 0;
  if (Measuring() && !(kCase[s_m.at].flags & M_FLOW)) return;
  if (s_load.hold > 0) { s_load.hold--; return; }
  int to = s_load.level;
#define WOULD(k) (s_load.ms * kLoad[k].cost / kLoad[s_load.level].cost)
  if (s_load.ms > 13) while (to > 0 && WOULD(to) > 11.5f) to--;
  else if (s_load.ms < .1f) to -= to > 0 && s_load.late > 30;    /* no clock here: go by a lasting delay */
  else if (to < 5 && !SnesOpenGLSceneLate && kLoad[to].rows < dh && s_load.ms > .1f && WOULD(to + 1) < 10) to++;
  if (to == s_load.level) return;
  s_load.hold = to < s_load.level ? 60 : 300;               /* down soon, up with patience */
  fprintf(stderr, "[voxel] %.1f ms: now %d rows\n", s_load.ms, kLoad[to].rows);
  s_load.ms = WOULD(to);
#undef WOULD
  s_load.level = to;
}

/* Called by the OpenGL presenter instead of drawing the frame; 0 = draw it. */
static int Scene(int dw, int dh)
{
  static float ground, ahead, air;
  const uint32_t *panel = NULL;
  int pw = 0, ph = 0;
  const int fight = BattleReady(), field = !fight && FieldReady(), battle = fight || field;
  if (!(battle || (s_v.valid && s_on)) || dw < 64 || dh < 64) return 0;
  if (!battle && (MeasureFlags() & M_ORIGINAL)) { s_m.frame++; return 0; }
  if (snes_savestate_menu_overlay_image(&panel, &pw, &ph) || snes_rewind_overlay_image(&panel, &pw, &ph)) return 0;
  panel = NULL;
  const int menu = QolMenuImage(&panel, &pw, &ph) && panel;
  if (battle) while (!s_ready && !s_failed) InitGl();
  else if (!Prepare(s_v.world) && !s_failed) { glBindFramebuffer(GL_FRAMEBUFFER, 0); return 0; }
  int w = dw, h = dh;
  if (w > 1920) { h = h * 1920 / w; w = 1920; }
  if (s_light) { const int fix = Measuring() && !battle ? kCase[s_m.at].rows : 0, rows = fix ? fix : LoadRows(dh); w = (w * rows / h + 1) & ~1; h = rows; }
  const uint64_t began = SDL_GetPerformanceCounter();
  Resize(w, h);
  if (s_failed) {
    fprintf(stderr, "[voxel] not available here; drawing the original map\n");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return 0;
  }
  s_quads = 0;
  if (!battle) MeasureBegin();
  if (s_light) LoadBegin();
  if (battle) {
    if (s_m.on) { s_m.battles++; s_m.timer_battle = s_load.ms; s_m.rows_battle = h; }
    const int drawn = (fight ? BattleScene(dw, dh, w, h) : FieldScene(dw, dh, w, h)) && Finish(dw, dh, menu ? panel : NULL, pw, ph);
    if (s_light) LoadEnd(fight ? "battle" : "field", dh, began);
    return drawn;
  }
  const VoxWorld *W = s_world[s_v.world];
  const float time = s_frame / 60.0f, yaw = s_v.yaw;

  /* ── pictures ── */
  static uint8_t pic[SPR * SPR * 4], hud[256 * 224 * 4], pal[256 * 3];
  static uint8_t had_me[sizeof pic], had_ship[sizeof pic], had_hud[sizeof hud];
  static float dark;
  if (s_drawn != s_frame) {
    for (int i = 0; i < 256; i++) { uint8_t c[4]; Rgb(i, c); memcpy(pal + i * 3, c, 3); }
    glBindTexture(GL_TEXTURE_2D, s_tex_pal);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGB, GL_UNSIGNED_BYTE, pal);
    memset(pic, 0, sizeof pic);
    if (PlayerPicture(pic, s_v.walking)) Refresh(s_tex_player, SPR, SPR, pic, had_me);
    if (s_v.ship) { memset(pic, 0, sizeof pic); ShipPicture(pic, s_v.world); Refresh(s_tex_ship, SPR, SPR, pic, had_ship); }
    memset(hud, 0, sizeof hud);
    for (int i = 0; i < 20; i++) if (i != 2 && i != 3) OamObject(hud, 256, 224, i, 0, 0);
    Refresh(s_tex_hud, 256, 224, hud, had_hud);
    const float g = (float)Top(W, s_v.x, s_v.z, 3), want = s_v.walking ? 0.0f : 1.0f;
    ground = s_drawn + 2 < s_frame ? g : ground + (g - ground) * .2f;
    ahead = s_drawn + 2 < s_frame ? want : ahead + (want - ahead) * .06f;
    /* The game's lowest flight already clears the mountains: so must this one. */
    const float up = s_v.flying ? Clearance(W, s_v.x, s_v.z) : 0.0f;
    air = s_drawn + 2 < s_frame ? up : air + (up - air) * .07f;
    if (W->dark) {
      const float d = W->dark[((size_t)((int)s_v.z & (VOX_N - 1)) << 12) | ((int)s_v.x & (VOX_N - 1))];
      dark = s_drawn + 2 < s_frame ? d : dark + (d - dark) * .2f;
    }
    s_drawn = s_frame;
  }

  /* ── camera: over the shoulder on foot; behind and ahead of a vehicle ── */
  const float lift = air + s_v.alt * .62f, pitch = .80f - .22f * ahead;
  float dist = (300 - 40 * ahead + s_v.alt * 1.5f) * s_v.zoom;
  if (dist < 24) dist = 24;
  const float lead = ahead * (50 + s_v.alt * .55f), fx = -sinf(yaw), fz = -cosf(yaw);
  const float tgt[3] = {s_v.x + fx * lead, ground * (1 - ahead) + 8 + air * .8f + s_v.alt * .34f, s_v.z + fz * lead};
  const float eye[3] = {tgt[0] - fx * cosf(pitch) * dist, tgt[1] + sinf(pitch) * dist, tgt[2] - fz * cosf(pitch) * dist};
  float rad = 300 + dist * 1.6f + ahead * 260;
  if (rad > 1150) rad = 1150;
  if (s_light && rad > 900) rad = 900;
  if (Measuring() && kCase[s_m.at].rad) rad = (float)kCase[s_m.at].rad;
  const float near = dist * .15f, far = dist + rad * 1.5f, f = 1 / tanf(.31f);
  const Mat persp = {{f * h / w, 0, 0, 0, 0, f, 0, 0, 0, 0, (far + near) / (near - far), -1, 0, 0, 2 * far * near / (near - far), 0}};
  const Mat vp = Mul(persp, Look(eye, tgt));

  /* ── rows of chunks in reach, nearest first; the world wraps around ── */
  static Row row[VOX_NC];
  int n = 0;
  const int cr = (int)(rad / VOX_CHUNK) + 1, ccx = (int)floorf(tgt[0] / VOX_CHUNK), ccz = (int)floorf(tgt[2] / VOX_CHUNK);
  for (int j = -cr; j <= cr; j++) {
    Row o = {ccz + j, fabsf((float)(ccz + j) * VOX_CHUNK + 32 - eye[2]), {1 << 20, 1 << 20}, {-(1 << 20), -(1 << 20)}};
    for (int i = -cr; i <= cr; i++) {
      const float cx = (float)((ccx + i) * VOX_CHUNK + 32), cz = (float)((ccz + j) * VOX_CHUNK + 32);
      if (hypotf(cx - tgt[0], cz - tgt[2]) > rad + 45) continue;
      float q[4];
      for (int k = 0; k < 4; k++) q[k] = vp.m[k] * cx + vp.m[4 + k] * 20 + vp.m[8 + k] * cz + vp.m[12 + k];
      const float R = 90 * f, reach = R * h / w;
      const int in[2] = {q[3] > -60 && fabsf(q[0]) < q[3] + reach + 60 && fabsf(q[1]) < q[3] + R + 60,
                         hypotf(cx - s_v.x, cz - s_v.z) < 430};
      for (int k = 0; k < 2; k++) if (in[k]) { o.first[k] = Low(o.first[k], ccx + i); o.last[k] = High(o.last[k], ccx + i); }
    }
    if (o.last[0] >= o.first[0] || o.last[1] >= o.first[1]) row[n++] = o;
  }
  qsort(row, (size_t)n, sizeof *row, Near);

  /* ── sun and its shadow map, snapped to its own texels so edges hold still ── */
  static const float zero[3] = {0, 0, 0};
  memcpy(s_sun, kDirs[s_v.world], sizeof s_sun);
  Norm(s_sun);
  const float half = 330, far_eye[3] = {s_sun[0] * 700, s_sun[1] * 700, s_sun[2] * 700}, step = 2 * half / SM;
  const float mid[3] = {(s_v.x + tgt[0]) / 2, 0, (s_v.z + tgt[2]) / 2};
  Mat lv = Look(far_eye, zero);
  lv.m[12] -= roundf((lv.m[0] * mid[0] + lv.m[8] * mid[2]) / step) * step;
  lv.m[13] -= roundf((lv.m[1] * mid[0] + lv.m[9] * mid[2]) / step) * step;
  lv.m[14] -= lv.m[2] * mid[0] + lv.m[10] * mid[2];
  s_lm = Mul((Mat){{1 / half, 0, 0, 0, 0, 1 / half, 0, 0, 0, 0, -2 / 1300.0f, 0, 0, 0, -1500 / 1300.0f, 1}}, lv);
  s_focus[0] = tgt[0]; s_focus[1] = 0; s_focus[2] = tgt[2]; s_focus[3] = rad;

  const float me[3] = {s_v.x, ground + (VOX_GROUND - ground) * (air < 52 ? air / 52 : 1) + lift + .2f, s_v.z + (s_v.walking ? 4 : 0)};
  const float ship[3] = {s_v.sx + (s_v.sx - s_v.x > 2048 ? -4096 : s_v.sx - s_v.x < -2048 ? 4096 : 0), VOX_GROUND + .2f,
                         s_v.sz + (s_v.sz - s_v.z > 2048 ? -4096 : s_v.sz - s_v.z < -2048 ? 4096 : 0) - 1};

  glEnable(GL_DEPTH_TEST);
  glEnable(GL_CULL_FACE);
  glDepthMask(GL_TRUE);
  glDepthFunc(GL_LEQUAL);
  glDisable(GL_BLEND);
  if (!s_light) {
  Bind(7, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, s_shadow_fbo);
  glViewport(0, 0, SM, SM);
  glClear(GL_DEPTH_BUFFER_BIT);
  glEnable(GL_POLYGON_OFFSET_FILL);
  glPolygonOffset(1.5f, 2);
  glUseProgram(s_prog[P_DEPTH]);
  glUniformMatrix4fv(U(P_DEPTH, "uVP"), 1, GL_FALSE, s_lm.m);
  DrawChunks(P_DEPTH, W, tgt, eye, row, n, 1);
  glDisable(GL_CULL_FACE);
  glBindVertexArray(s_vao);
  glUseProgram(s_prog[P_SPRITE]);
  glUniform1i(U(P_SPRITE, "uShadow"), 7);
  if (s_v.ship) DrawSprite(s_tex_ship, ship, &s_lm, AS_SHADOW, yaw, pitch);
  DrawSprite(s_tex_player, me, &s_lm, AS_SHADOW, yaw, pitch);
  glDisable(GL_POLYGON_OFFSET_FILL);
  Bind(7, s_shadow);
  }

  glBindFramebuffer(GL_FRAMEBUFFER, s_f0);
  glViewport(0, 0, w, h);
  float sky[3];
  for (int i = 0; i < 3; i++) {
    const float v = kFog[s_v.world][i];                    /* as the shader's tone() would */
    sky[i] = s_light ? powf(v * (2.51f * v + .03f) / (v * (2.43f * v + .59f) + .14f), 1 / 2.2f) : v;
  }
  if (s_light) {
    const float g = sky[0] * .3f + sky[1] * .59f + sky[2] * .11f;
    for (int i = 0; i < 3; i++) sky[i] = g + (sky[i] - g) * 1.14f;
  }
  glClearColor(sky[0], sky[1], sky[2], 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_CULL_FACE);
  glUseProgram(s_prog[P_TERRAIN]);
  Lights(P_TERRAIN, s_v.world);
  glUniformMatrix4fv(U(P_TERRAIN, "uVP"), 1, GL_FALSE, vp.m);
  glUniform3fv(U(P_TERRAIN, "uEye"), 1, eye);
  glUniform3fv(U(P_TERRAIN, "uSea"), 1, kSea[s_v.world]);
  glUniform1f(U(P_TERRAIN, "uTime"), time);
  Bind(0, s_tex_map); glUniform1i(U(P_TERRAIN, "uMap"), 0);
  Bind(2, s_tex_pal); glUniform1i(U(P_TERRAIN, "uPal"), 2);
  if (s_light) {                                           /* round shadows, where the sun puts them */
    const float up = me[1] - (float)Top(W, s_v.x, s_v.z, 3), sx = s_sun[0] / s_sun[1], sz = s_sun[2] / s_sun[1];
    const float blob[8] = {me[0] - sx * (up + 5), me[2] - sz * (up + 5), s_v.walking ? 8.0f : 15.0f, me[1] + 3,
                           ship[0] - sx * 10, ship[2] - sz * 10, 26, s_v.ship ? 40.0f : -1.0f};
    glUniform4fv(U(P_TERRAIN, "uBlob"), 2, blob);
  }
  const int probe = MeasureFlags();
  if (probe & M_ONLY_SHAPES) glEnable(GL_RASTERIZER_DISCARD);
  if (!(probe & M_NO_LAND)) DrawChunks(MeasureProgram(&vp), W, tgt, eye, row, n, 0);
  if (probe & M_ONLY_SHAPES) glDisable(GL_RASTERIZER_DISCARD);
  glDisable(GL_CULL_FACE);
  glBindVertexArray(s_vao);
  glUseProgram(s_prog[P_SPRITE]);
  Lights(P_SPRITE, s_v.world);
  glUniform1f(U(P_SPRITE, "uDark"), 0);
  if (s_v.ship) DrawSprite(s_tex_ship, ship, &vp, AS_SEEN, yaw, pitch);
  if (!s_v.flying) {                 /* where something hides the leader, the shape shows through */
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    DrawSprite(s_tex_player, me, &vp, AS_SILHOUETTE, yaw, pitch);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
  }
  glUniform1f(U(P_SPRITE, "uDark"), dark);
  DrawSprite(s_tex_player, me, &vp, AS_SEEN, yaw, pitch);

  /* ── lens, glow, tone ── */
  glDisable(GL_DEPTH_TEST);
  if (s_light) {
    Pass(P_SOFT, 0, dw, dh, s_c0, 0, NULL);
    const float r = s_depth_of_field ? (2.2f - ahead) * h / 720 : 0;
    glUniform2f(U(P_SOFT, "uPx"), r / w, r / h);
    glUniform1f(U(P_SOFT, "uLit"), s_v.lit);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  } else {
  Pass(P_DOF, s_f1, w, h, s_c0, s_d0, "uD");
  glUniform2f(U(P_DOF, "uPx"), h / 900.0f / w, 1 / 900.0f);
  glUniform4f(U(P_DOF, "uL"), near, far, dist, s_depth_of_field ? 3.4f - 1.9f * ahead : 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  Pass(P_BLOOM, s_fb[0], w / 4, h / 4, s_c1, 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 4.0f / w, 0);
  glUniform1f(U(P_BLOOM, "uCut"), .8f);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  Pass(P_BLOOM, s_fb[1], w / 4, h / 4, s_b[0], 0, NULL);
  glUniform2f(U(P_BLOOM, "uPx"), 0, 4.0f / h);
  glUniform1f(U(P_BLOOM, "uCut"), 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  Pass(P_FINAL, 0, dw, dh, s_c1, s_b[1], "uB");
  glUniform1f(U(P_FINAL, "uLit"), s_v.lit);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  }

  /* ── the game's own mini-map, in the corner of the wide picture ── */
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  const float k = dh / 224.0f;
  Picture(s_tex_hud, dw - 256 * k, 0, 256 * k, (float)dh, dw, dh, s_v.lit);
  MeasureEnd();
  const int note = !menu && QolMenuNoteImage(&panel, &pw, &ph);
  Finish(dw, dh, menu || note ? panel : NULL, pw, ph);
  if (s_light) LoadEnd("map", dh, began);
  return 1;
}

int QolVoxelAvailable(void) { return g_config.output_method == kOutputMethod_OpenGL && !s_failed; }

static int IsOff(const char *v) { return v[0] == '0' || v[0] == 'n' || v[0] == 'N' || !SDL_strncasecmp(v, "of", 2); }
void QolVoxelAfterConfig(void)
{
  char v[32];
  if (QolIniGet("SteadyCamera", v, sizeof v)) s_steady_camera = !IsOff(v);
  if (QolIniGet("DepthOfField", v, sizeof v)) s_depth_of_field = !IsOff(v);
  if (QolIniGet("Voxel", v, sizeof v)) s_on = !IsOff(v);
  if (QolIniGet("Battle3D", v, sizeof v)) s_bat_on = !IsOff(v);
  if (QolIniGet("Field3D", v, sizeof v)) s_fld_on = !IsOff(v);
  if (QolIniGet("Spells3D", v, sizeof v)) s_sp.on = !IsOff(v);
  s_m.on = VOX_MEASURE || getenv("FF6_MEASURE") != NULL;
  s_wait = getenv("FF6_VOXEL_WAIT") != NULL;               /* repeatable captures */
  const char *light = getenv("FF6_VOXEL_LIGHT");           /* the console's settings, elsewhere */
  if (light) { s_light = 1; if (*light >= '0' && *light <= '5') { s_load.level = *light - '0'; s_load.hold = 1 << 30; } }
  SnesOpenGLScene = Scene;
}

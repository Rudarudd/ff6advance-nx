/* Final Fantasy VI — the lie of the land in towns and dungeons.
 *
 * The game keeps no heights: a map is a painting, seen from above and from the
 * front at once, plus where one can walk. In it a floor and a wall look alike,
 * row under row: the row a point is drawn on is its place on the ground less its
 * height. So any relief laid out that way gives back the painting, seen from the
 * game's own angle.
 *
 * Two parts. The ground: a height for every tile, floors level, cliffs between
 * them. And what stands on it, cut out along its own outline, dot by dot: what
 * the game draws over people (its priority bit), and what bars the way. */
#pragma once
#include <stdint.h>
enum { REL_W = 128, REL_H = 64, REL_PW = REL_W * 16, REL_PH = REL_H * 16 };
enum { REL_FLOOR, REL_SOLID, REL_VOID, REL_FLAT };        /* flat: water and the like */
enum { REL_CHUNK = 8, REL_CW = REL_W / REL_CHUNK, REL_CH = REL_H / REL_CHUNK };
/* The game's memory, as it was when the map was looked at. */
typedef struct {
  int map, set, w, h, w2, h2, on;                               /* sizes in tiles; layers shown */
  int chars[2];                                            /* where each layer's drawings start */
  uint8_t lay[2][REL_H][256], prop[256];
  uint16_t tile[2][0x400], vram[0x8000 + 16];
  uint32_t rgb[256];
  int doors; uint8_t door[64][2];                          /* the tiles that lead to another map */
} RelIn;
/* Places in eighths of a dot; light in 1/128; id: 255 the ground, 0 any dot, else only dots so marked. */
typedef struct { int16_t p[3], t[2]; uint8_t light, id; } RelV;
typedef struct {
  int w, h, keep, rock, level;                                          /* keep: better left as it is */
  uint32_t nothing;                                        /* the colour of the map's empty tiles */
  uint8_t kind[REL_H][REL_W], stair[REL_H][REL_W], stands[REL_H][REL_W], over[REL_H][REL_W];   /* over: how much of it hides people, % */
  uint16_t room[REL_H][REL_W];                             /* which piece of the map; 0: void */
  uint16_t look[REL_H][REL_W];                             /* the same number: the same drawing */
  float lo[REL_H][REL_W], hi[REL_H][REL_W];                /* height at the tile's lower and upper edge */
  float light[REL_H + 1][REL_W + 1];                       /* at the corners, 0..1 */
  float skin[REL_H * 2 + 1][REL_W * 2 + 1], gleam[REL_H * 2 + 1][REL_W * 2 + 1];   /* rock: height and light, for every half tile */
  uint8_t under[REL_H][REL_W][2];                          /* whose ground lies beneath: a tile; 254: the layer below; 255: none */
  RelV *v;                                                 /* four for each quad */
  int quads, lost, start[REL_CW * REL_CH + 1];             /* quads by piece of the map */
} Relief;
/* For every dot: the mark of the thing it belongs to (0: ground), and how light the ground is there. */
extern uint8_t g_relief_dots[REL_PH][REL_PW][2];
extern uint32_t g_relief_rows[REL_H];                       /* a number for each row of tiles in it: changes with it */
uint32_t ReliefDot(const RelIn *in, int x, int y, int *near);    /* the painting there; 0: no layer has any */
void ReliefKinds(Relief *r, const RelIn *in);
void ReliefMouths(Relief *r, const RelIn *in);
void ReliefLook(Relief *r, const RelIn *in);
void ReliefSolve(Relief *r);
float ReliefSkin(const Relief *r, float x, float y);        /* the height there, where the map is rock */
void ReliefObjects(Relief *r, const RelIn *in);

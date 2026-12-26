#ifndef VOXEL_WORLD_H
#define VOXEL_WORLD_H
/*
 * Final Fantasy VI — the overworld as voxels: the model, no drawing.
 *
 * Everything is derived at run time from what the game itself has in WRAM (the
 * 256x256 block map, the block table, the tiles). Nothing from the ROM is
 * stored in this project. The game has no heights: they come from the terrain
 * type of each block and the distance to that terrain's edge.
 */
#include <stdint.h>

enum { VOX_N = 4096, VOX_CHUNK = 64, VOX_NC = VOX_N / VOX_CHUNK, VOX_GROUND = 6, VOX_FIRE = 255 };

/* Positions are in half voxels: enlarged buildings have voxels of 1.5 or 2. */
typedef struct { int16_t x, y, z, w; } VoxVertex;          /* w: normal | colour << 3 */
typedef struct { int16_t x, y, z; uint8_t n, c; } VoxFace;
typedef struct { VoxFace *f; int count, height; } VoxModel;
typedef struct { int16_t model, x, z, y, size; int32_t next; } VoxPlace;   /* size: of a voxel, in halves */

typedef struct {
  int world;                 /* 0 Balance, 1 Ruin */
  uint8_t *color;            /* VOX_N^2 palette indices of the ground */
  uint8_t *height;           /* VOX_N^2; 0 is water */
  uint8_t *shade;            /* land: open sky; water: nearness of the shore */
  uint8_t *dark;             /* below this height the sun does not reach; or NULL */
  VoxModel *models; int model_count, model_cap;
  VoxPlace *places; int place_count, place_cap;
  int32_t first[VOX_NC * VOX_NC];                         /* places per chunk */
  /* Every quad, 4 vertices each, by row of chunks, then direction, then chunk:
   * what is in view of a row is one run per direction. */
  VoxVertex *mesh;
  int32_t start[VOX_NC * 5 * VOX_NC + 1];                 /* [(row * 5 + direction) * VOX_NC + chunk] */
} VoxWorld;

/* map: 65536 blocks; px: 256 blocks of 16x16 palette indices; pal: 128 RGB. */
VoxWorld *VoxWorldBuild(int world, const uint8_t *map, const uint8_t *px, const uint8_t *pal);
void VoxWorldFree(VoxWorld *w);
/* Fills mesh and start; 0 if there is no memory for it. */
int VoxWorldMesh(VoxWorld *w);
/* Fills dark for a sun in direction s (up, and more or less from z+). */
int VoxWorldDark(VoxWorld *w, const float s[3]);
#endif

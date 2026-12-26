#ifndef QOL_VOXEL_H
#define QOL_VOXEL_H
/*
 * Final Fantasy VI — the overworld in voxels and battles as a stage with
 * depth, characters in 2D.
 *
 * qol.ini [QoL]:
 *   Voxel = on      ; off = the original Mode 7 map
 *   Field3D = on    ; off = the original towns and dungeons
 *   Battle3D = on   ; off = the original battle picture
 *   Spells3D = on   ; off = spells in 3D battles without light and particles
 *
 * Only the picture changes: the game runs as always and is only read, never
 * written. OpenGL presenter only (OutputMethod = OpenGL); others keep the
 * original picture. Cutscenes and the serpent trench are left alone.
 */
void QolVoxelAfterConfig(void);
void QolVoxelAfterFrame(double guest_seconds);
int  QolVoxelAvailable(void);        /* the presenter can draw it */
int  QolVoxelEnabled(void);
void QolVoxelSet(int on);
int  QolField3dEnabled(void);
void QolField3dSet(int on);
int  QolBattle3dEnabled(void);
void QolBattle3dSet(int on);
int  QolSpells3dEnabled(void);
void QolSpells3dSet(int on);
#endif

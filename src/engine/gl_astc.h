// ASTC textures (Android, the OpenGL ES 3.2 path through NG-GL4ES): the PNG textures go to the GPU as ASTC LDR made
// by the app's astc-encoder (app/src/main/jni/astcencsources), kept in a RAM and a disk cache (gl_texturecache.cpp)
// and recorded by source, so that a texture is compressed once and the next loads take it without decoding its PNG.
// The OpenGL ES 2.0 path (the legacy gl4es) uploads the PNGs as before. gl_astc.cpp; built when DOOM64_ASTC is.

#ifndef __GL_ASTC_H__
#define __GL_ASTC_H__

#include <stdint.h>

// What a texture is (the footprint): world textures and sprites take the launcher's block size, the interface
// (gfx) 4x4; whatever has transparency is 4x4 with its alpha checked
#define GLASTC_WORLD    0
#define GLASTC_SPRITE   1
#define GLASTC_GFX      2

// The alpha a texture's texels have (GL_WorldTexClassify's classes)
#define GLASTC_ALPHA_ZERO       1   // a texel with alpha 0
#define GLASTC_ALPHA_FULL       2   // one with 255
#define GLASTC_ALPHA_BETWEEN    4   // one in between

typedef struct {
    int width;
    int height;
    int alphaClass;     // GLASTC_ALPHA_*
} glastc_info_t;

#ifdef DOOM64_ASTC

#ifdef __cplusplus
extern "C" {
#endif

// GL_Init, the context current: whether the textures go up as ASTC from now on (the OpenGL ES 3.2 path, a driver
// that decodes ASTC LDR). Logs the decision and the encoder's settings.
void GL_AstcInit(int useGLES2_0);
// Whether the textures go up as ASTC (false once an upload failed: the rest go up uncompressed)
int GL_AstcActive(void);
// Whether the cache, and with it the records by source, is on (the launcher's setTextureCacheData)
int GL_AstcCacheOn(void);
// The key of a texture's record: pngKey (I_PNGSourceKey) with the kind, the encoder's settings and this code's
// version; 0 when the cache is off
uint64_t GL_AstcSourceKey(uint64_t pngKey, int kind);
// The record of key: 0 none; 1 an ASTC texture - uploaded into the texture bound to GL_TEXTURE_2D when upload is
// set (0 instead when its data is gone from the cache: decode it again); 2 a texture kept uncompressed (its alpha did
// not survive the encoder). info gets the size and the alpha class (1 and 2).
int GL_AstcBySource(uint64_t key, int upload, glastc_info_t* info);
// A decoded image (channels 4: RGBA, 3: RGB) into the texture bound to GL_TEXTURE_2D as ASTC: from the cache, or
// compressed (its transparency checked) and cached; recorded under key (0: not). 0 when it stays uncompressed: the
// caller uploads the image itself then. info (may be null) gets the size and the alpha class.
int GL_AstcUpload(const unsigned char* pixels, int width, int height, int channels, int kind, uint64_t key,
                  glastc_info_t* info);
// The end of R_PrecacheLevel: the level's counts in the log, the encoder's idle contexts given back
void GL_AstcLevelLoaded(void);

#ifdef __cplusplus
}
#endif

#endif // DOOM64_ASTC

#endif // __GL_ASTC_H__

// Emacs style mode select   -*- C -*-
//-----------------------------------------------------------------------------
//
// Copyright(C) 1993-1997 Id Software, Inc.
// Copyright(C) 1997 Midway Home Entertainment, Inc
// Copyright(C) 2007-2012 Samuel Villarreal
//
// This source is available for distribution and/or modification
// only under the terms of the DOOM Source Code License as
// published by id Software. All rights reserved.
//
// The source is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// FITNESS FOR A PARTICULAR PURPOSE. See the DOOM Source Code License
// for more details.
//
//-----------------------------------------------------------------------------
//
// DESCRIPTION: Sky rendering code
//
//-----------------------------------------------------------------------------

#include <stdlib.h>
#include <math.h>

#include "doomstat.h"
#include "r_lights.h"
#include "r_sky.h"
#include "i_system.h"
#include "w_wad.h"
#include "m_random.h"
#include "sounds.h"
#include "s_sound.h"
#include "p_local.h"
#include "z_zone.h"
#define close _close
#include "i_png.h"
#include "gl_astc.h"
#undef _close
#include "gl_texture.h"
#include "gl_draw.h"
#include "r_drawlist.h"
#include "con_cvar.h"
#include "r_main.h"
#include "dgl.h"
#include "i_sectorcombiner.h"
#include "i_video.h"

extern vtx_t drawVertex[MAXDLDRAWCOUNT];
extern void I_ShaderSetTextureSize(int w, int h);
extern void I_ShaderSetUseTexture(int on);

skydef_t* sky;
int         skypicnum = -1;
int         skybackdropnum = -1;
int         skyflatnum = -1;
int         thunderCounter = 0;
int         lightningCounter = 0;
int         thundertic = 1;
bool        skyfadeback = false;
byte* fireBuffer;
dPalette_t  firePal16[256];
int         fireLumpGfxId;

static word CloudOffsetY = 0;
static word CloudOffsetX = 0;
static float sky_cloudpan1 = 0;
static float sky_cloudpan2 = 0;

#define FIRESKY_WIDTH   64
#define FIRESKY_HEIGHT  64

CVAR_EXTERNAL(r_texturecombiner);
CVAR_EXTERNAL(r_fov);
CVAR_EXTERNAL(r_skyFilter);
CVAR(r_skybox, 1);
#define SKYVIEWPOS(angle, amount, x) x = -(angle / (float)ANG90 * amount); while(x < 1.0f) x += 1.0f

// atsb: crappy hack
static rcolor PostProcessSkyColor(rcolor original_color, boolean is_cloud) {
    int r = (original_color >> 0) & 0xFF;
    int g = (original_color >> 8) & 0xFF;
    int b = (original_color >> 16) & 0xFF;
    int a = (original_color >> 24) & 0xFF;

    r = (r * 130) / 100;
    b = (b * 180) / 100;
    g = (g * 140) / 100;

    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;

    return r | (g << 8) | (b << 16) | ((unsigned int)a << 24);
}

//
// R_SkyPitchShift
//
// The flat skies are laid out for a level view. With mouse look the world view
// pitches, so they move with the horizon: down when looking up, up when looking
// down. Returns the vertical offset of the horizon in the 320x240 screen space,
// from the projection the world is drawn with.
//

static float R_SkyPitchShift(void) {
    float pitch = TRUEANGLES(viewpitch) - 90.0f;
    float halfFov = r_fov.value * (float)(M_PI / 360.0);

    if (pitch > 89.0f) {
        pitch = 89.0f;
    }
    else if (pitch < -89.0f) {
        pitch = -89.0f;
    }

    if ((pitch > -0.01f && pitch < 0.01f) || halfFov <= 0.0f || halfFov >= (float)(M_PI / 2.0)) {
        return 0.0f;
    }

    return ((float)SCREENHEIGHT * 0.5f) * tanf(pitch * (float)(M_PI / 180.0)) / tanf(halfFov);
}

//
// R_SkyFillHeight
// Height of the band above a flat sky that looking up uncovers, 0 if none
//

static int R_SkyFillHeight(float top) {
    if (top <= 0.0f) {
        return 0;
    }
    if (top >= (float)SCREENHEIGHT) {
        return SCREENHEIGHT;
    }
    return (int)ceilf(top);
}

//
// R_SkyFillBelow
// The band below a flat sky that looking down uncovers: its first line, SCREENHEIGHT if none
// (the line under the sky's last one is included, so that no gap shows between them)
//

static int R_SkyFillBelow(float bottom) {
    if (bottom >= (float)SCREENHEIGHT) {
        return SCREENHEIGHT;
    }
    if (bottom <= 0.0f) {
        return 0;
    }
    return (int)floorf(bottom);
}

//
// R_AverageRows
// Average color of the rows first .. first + count - 1 of an RGBA image
//

static rcolor R_AverageRows(const byte* rgba, int width, int first, int count) {
    unsigned int r = 0, g = 0, b = 0, n = 0;
    int x, y;

    for (y = first; y < first + count; y++) {
        const byte* p = rgba + (size_t)y * (size_t)width * 4;
        for (x = 0; x < width; x++, p += 4) {
            r += p[0];
            g += p[1];
            b += p[2];
            n++;
        }
    }

    if (!n) {
        return D_RGBA(0, 0, 0, 0xff);
    }
    return D_RGBA(r / n, g / n, b / n, 0xff);
}

//
// R_ModulateColor
// A texel color times a vertex color, like the texture combiner
//

static rcolor R_ModulateColor(rcolor texel, rcolor color) {
    const byte* a = (const byte*)&texel;
    const byte* b = (const byte*)&color;

    return D_RGBA(a[0] * b[0] / 255, a[1] * b[1] / 255, a[2] * b[2] / 255, 0xff);
}

//
// Sky picture info
//
// Looking past the edges of a sky shows what the picture does not have: the
// average colors of its top and bottom rows fill it, stretching the outermost
// row instead turns every star in it into a streak. Star skies continue with
// their star field instead: a tile of the star rows at the top of the picture.
// Read with the gamma the sky texture is loaded with, cached per sky.
//

CVAR_EXTERNAL(i_gamma);

static int      skyInfoLump = -1;
static float    skyInfoGamma = 0.0f;
static rcolor   skyEdgeTop = 0;
static rcolor   skyEdgeBottom = 0;
static dtexture skyStarTexture = 0;
static int      skyStarRows = 0;    // rows of skyStarTexture (a power of two), 0: no star field
static int      skyStarWidth = 0;

static int R_SkyLuminance(const byte* p) {
    return (p[0] * 54 + p[1] * 183 + p[2] * 19) >> 8;
}

//
// R_SkyStarRows
// Rows at the top of the picture that are a star field: a flat dark
// background with sparse bright points. 0 if the top is not one.
//

static int R_SkyStarRows(const byte* rgba, int width, int height) {
    int histogram[256];
    int background = 0;
    int stars = 0;
    int rows = 0;
    int x, y;

    for (y = 0; y < height; y++) {
        const byte* row = rgba + (size_t)y * (size_t)width * 4;
        int median = 0;
        int count = 0;
        int dark = 0;
        int bright = 0;

        memset(histogram, 0, sizeof(histogram));
        for (x = 0; x < width; x++) {
            histogram[R_SkyLuminance(row + x * 4)]++;
        }
        for (median = 0; median < 255; median++) {
            count += histogram[median];
            if (count * 2 >= width) {
                break;
            }
        }

        if (y == 0) {
            if (median > 64) {
                return 0;   // a bright top: clouds, a day sky
            }
            background = median;
        }
        else if (median > background + 10) {
            break;          // the background brightens: horizon glow, clouds, a planet
        }

        for (x = 0; x < 256; x++) {
            if (x <= median + 24) {
                dark += histogram[x];
            }
            else if (x >= median + 48) {
                bright += histogram[x];
            }
        }
        if (dark * 10 < width * 8) {
            break;          // not mostly background: more than sparse stars
        }

        stars += bright;
        rows++;
    }

    return (rows >= 8 && stars >= 4) ? rows : 0;
}

//
// R_BuildSkyStars
// Repeating, mipmapped texture of the first rows of the picture
//

static void R_BuildSkyStars(const byte* rgba, int width, int rows) {
    const boolean nearest = (int)r_skyFilter.value != 0;
    GLint previous = 0;

    dglGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    dglGenTextures(1, &skyStarTexture);
    dglBindTexture(GL_TEXTURE_2D, skyStarTexture);
    dglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
#ifdef ANDROID
    // Seen up close on the walls and far away towards the zenith: without
    // mipmaps the stars would shimmer.
    glGenerateMipmap(GL_TEXTURE_2D);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
        nearest ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
#else
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
#endif
    dglBindTexture(GL_TEXTURE_2D, (dtexture)previous);
}

//
// R_UpdateSkyInfo
//

static void R_UpdateSkyInfo(int lump) {
    int w = 0;
    int h = 0;
    byte* png;

    if (lump == skyInfoLump && i_gamma.value == skyInfoGamma) {
        return;
    }

    if (skyStarTexture) {
        dglDeleteTextures(1, &skyStarTexture);
        skyStarTexture = 0;
    }
    skyStarRows = 0;
    skyStarWidth = 0;
    skyEdgeTop = skyEdgeBottom = D_RGBA(0, 0, 0, 0xff);

    png = I_PNGReadData(lump, false, true, true, &w, &h, NULL, 0);
    if (png) {
        if (w > 0 && h > 0) {
            const int edgeRows = h < 4 ? h : 4;
            const int starRows = R_SkyStarRows(png, w, h);
            // a power of two, so the tile repeats and mipmaps on OpenGL ES 2.0 too
            int tileRows = 8;

            skyEdgeTop = R_AverageRows(png, w, 0, edgeRows);
            skyEdgeBottom = R_AverageRows(png, w, h - edgeRows, edgeRows);

            while (tileRows * 2 <= starRows) {
                tileRows *= 2;
            }
            if (starRows >= 8) {
                R_BuildSkyStars(png, w, tileRows);
                skyStarRows = tileRows;
                skyStarWidth = w;
            }
        }
        Z_Free(png);
    }

    skyInfoLump = lump;
    skyInfoGamma = i_gamma.value;
}

//
// R_GetSkyEdgeColors
//

static void R_GetSkyEdgeColors(int lump, rcolor* top, rcolor* bottom) {
    R_UpdateSkyInfo(lump);
    *top = skyEdgeTop;
    *bottom = skyEdgeBottom;
}

// atsb: a small little function to not have to copy and paste so much
static inline void R_NeutralizeShaders(void) {
    I_ShaderUnBind();
    I_SectorCombiner_Unbind();
    I_ShaderSetUseTexture(1);
    I_ShaderSetTextureSize(0, 0);
}

static GLuint gCloudAlphaTex = 0;
static int gCloudAlphaForLump = -1;
static float gCloudAlphaGamma = 0.0f;

// The cloud picture with its luminance as alpha. Made from the lump's PNG as GL_BindGfxTexture(name, true) uploads
// it, no longer read back from that texture: an ASTC texture (the OpenGL ES 3.2 path) has no texels to read back,
// and NG-GL4ES gives it no size (GL_TEXTURE_WIDTH 0), which would leave the clouds without their alpha. Made again
// when the gamma changes, as the picture is.
static void R_BuildCloudAlphaTexture(int lumpNum)
{
    if (gCloudAlphaForLump == lumpNum && gCloudAlphaGamma == i_gamma.value && gCloudAlphaTex)
        return;

    int w = 0, h = 0;
    byte* src = I_PNGReadData(lumpNum, false, true, true, &w, &h, NULL, 0);
    if (!src)
        return;

    size_t n = (size_t)w * (size_t)h * 4;
    unsigned char* dst = (unsigned char*)Z_Malloc(n, PU_STATIC, 0);
    if (!dst) { Z_Free(src); return; }

    for (int i = 0; i < w * h; ++i) {
        unsigned char r = src[i * 4 + 0];
        unsigned char g = src[i * 4 + 1];
        unsigned char b = src[i * 4 + 2];
        // luminance -> alpha
        unsigned int a = (unsigned int)(0.2126f * r + 0.7152f * g + 0.0722f * b + 0.5f);
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = (unsigned char)a;
    }

    if (!gCloudAlphaTex) {
        dglGenTextures(1, &gCloudAlphaTex);
    }
    dglBindTexture(GL_TEXTURE_2D, gCloudAlphaTex);
    curgfx = -1;
#ifdef DOOM64_ASTC
    if (!(GL_AstcActive() && GL_AstcUpload(dst, w, h, 4, GLASTC_GFX, 0, NULL)))
#endif
    dglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, dst);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    Z_Free(src);
    Z_Free(dst);

    gCloudAlphaForLump = lumpNum;
    gCloudAlphaGamma = i_gamma.value;
}

//
// R_CloudThunder
// Loosely based on subroutine at 0x80026418
//

static void R_CloudThunder(void) {
    if (!(gametic & ((thunderCounter & 1) ? 1 : 3))) {
        return;
    }

    if ((thunderCounter - thundertic) > 0) {
        thunderCounter = (thunderCounter - thundertic);
        return;
    }

    if (lightningCounter == 0) {
        S_StartSound(NULL, sfx_thndrlow + (M_Random() & 1));
        thundertic = (1 + (M_Random() & 1));
    }

    if (!(lightningCounter < 6)) {  // Reset loop after 6 lightning flickers
        int rand = (M_Random() & 7);
        thunderCounter = (((rand << 4) - rand) << 2) + 60;
        lightningCounter = 0;
        return;
    }

    if ((lightningCounter & 1) == 0) {
        sky->skycolor[0] += 0x001111;
        sky->skycolor[1] += 0x001111;
    }
    else {
        sky->skycolor[0] -= 0x001111;
        sky->skycolor[1] -= 0x001111;
    }

    thunderCounter = (M_Random() & 7) + 1;    // Do short delay loops for lightning flickers
    lightningCounter++;
}

//
// R_CloudTicker
//

static void R_CloudTicker(void) {
    CloudOffsetX -= (dcos(viewangle) >> 10);
    CloudOffsetY += (dsin(viewangle) >> 9);

    if (r_skybox.value) {
        sky_cloudpan1 += 0.00225f;
        sky_cloudpan2 += 0.00075f;
    }

    if (sky->flags & SKF_THUNDER) {
        R_CloudThunder();
    }
}

//
// R_TitleSkyTicker
//

static void R_TitleSkyTicker(void) {
    if (skyfadeback == true) {
        logoAlpha += 8;
        if (logoAlpha > 0xff) {
            logoAlpha = 0xff;
            skyfadeback = false;
        }
    }
}

//
// R_DrawSkyDome
//

// atsb: largely rewritten

/* how this works now is that we draw a ring around the 'border' of the void
we set it at the pitch angle and yaw of the camera and lock it steady
we then push/pop from the depth buffer so that there is no fighting against geometry and skies
after we finish writing, we turn the depth test off to restore the standard rendering

skies are also 'only' GL_LINEAR.  GL_NEAREST skies do NOT look good
*/
static void R_DrawSkyDome(int tiles, float rows, int height,
    int radius, float offset, float topoffs,
    rcolor c1, rcolor c2, boolean closed, rcolor capTopColor, rcolor capBottomColor,
    dtexture stars, int starRows, float texRowsPerUnit) {
    fixed_t x, y, z;
    fixed_t lx, ly;
    fixed_t rx, ry;
    int i;
    angle_t an;
    float tu1, tu2;
    int r;
    vtx_t* vtx;
    int count;

    lx = ly = count = 0;

#define NUM_SKY_DOME_FACES  32

    GL_SetOrthoScale(1.0f);

    //
    // setup view projection
    //
    dglMatrixMode(GL_PROJECTION);
    dglPushMatrix();
    dglLoadIdentity();
    dglViewFrustum(video_width, video_height, r_fov.value, 0.1f);
    dglMatrixMode(GL_MODELVIEW);
    dglLoadIdentity();
    dglPushMatrix();
    dglRotatef(-TRUEANGLES(viewpitch), 1.0f, 0.0f, 0.0f);

    dglDisable(GL_DEPTH_TEST);
    dglDepthMask(GL_FALSE);
    dglRotatef(-TRUEANGLES(viewangle) + 90.0f, 0.0f, 0.0f, 1.0f);
    dglTranslated(0.0f, 0.0f, -offset);

    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PRIMARY_COLOR);

    // atsb: prevents z-buffer fighting
    dglDisable(GL_DEPTH_TEST);
    dglDepthMask(GL_FALSE);

    //
    // front faces are drawn here, so cull the back faces
    //
    dglCullFace(GL_BACK);
    GL_SetState(GLSTATE_BLEND, 1);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    GLint old2DMin, old2DMag;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &old2DMin);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &old2DMag);
    GLint oldWrapS, oldWrapT;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &oldWrapS);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &oldWrapT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
#ifdef GL_TEXTURE_CUBE_MAP
    GLint oldCubeMin, oldCubeMag;
    glGetTexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, &oldCubeMin);
    glGetTexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, &oldCubeMag);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
#endif

    // void radius of the sky
    r = radius;

    //
    // set pointer for the main vertex list
    //
    dglSetVertex(drawVertex);
    vtx = drawVertex;

#define SKYDOME_VERTEX() vtx->x = F2D3D(x); vtx->y = F2D3D(y); vtx->z = F2D3D(z)
#define SKYDOME_UV(u, v) vtx->tu = u; vtx->tv = v
#define SKYDOME_LEFT(v, h)                      \
    x = lx;                                     \
    y = ly;                                     \
    z = INT2F(h);                               \
    SKYDOME_UV(-tu1, v);                        \
    SKYDOME_VERTEX();                           \
    vtx++

#define SKYDOME_RIGHT(v, h)                     \
    x = rx;                                     \
    y = ry;                                     \
    z = INT2F(h);                               \
    SKYDOME_UV(-(tu2 * (i + 1)), v);            \
    SKYDOME_VERTEX();                           \
    vtx++

    tu1 = 0;
    tu2 = (float)tiles / (float)NUM_SKY_DOME_FACES;
    an = (ANGLE_MAX / NUM_SKY_DOME_FACES);

    //
    // setup vertex data
    //
    for (i = 0; i < NUM_SKY_DOME_FACES; i++) {
        angle_t a0 = an * i;
        angle_t a1 = an * (i + 1);

        lx = FixedMul(INT2F(r), dcos(a0));
        ly = FixedMul(INT2F(r), dsin(a0));
        rx = FixedMul(INT2F(r), dcos(a1));
        ry = FixedMul(INT2F(r), dsin(a1));

        dglSetVertexColor(&vtx[0], c2, 1);
        dglSetVertexColor(&vtx[1], c1, 1);
        dglSetVertexColor(&vtx[2], c1, 1);
        dglSetVertexColor(&vtx[3], c2, 1);

        SKYDOME_LEFT(1.0f, -height);
        SKYDOME_LEFT(0.0f, height);
        SKYDOME_RIGHT(0.0f, height);
        SKYDOME_RIGHT(1.0f, -height);

        dglTriangle(0 + count, 1 + count, 2 + count);
        dglTriangle(3 + count, 0 + count, 2 + count);
        count += 4;

        tu1 += tu2;
    }

    //
    // draw sky dome
    //
    dglDrawGeometry(count, drawVertex);

    //
    // Mouse look can face (almost) straight up or down, past the edges of the
    // ring. Star skies continue upwards with their star field: walls up to 60
    // degrees above the horizon, then a disc over the viewer, tiled with the
    // star rows from the top of the picture (mipmapped so they do not shimmer,
    // and mapped flat on the disc so nothing converges at the zenith). The rest
    // past the ring gets the average color of the sky's top or bottom rows:
    // stretching the outermost row of the picture streaked every star in it.
    //
    if (closed) {
        const float capTop = (float)(height * 16);
        const rcolor topColor = R_ModulateColor(capTopColor, c1);
        const rcolor bottomColor = R_ModulateColor(capBottomColor, c2);
        const boolean starry = stars != 0 && starRows > 0 && texRowsPerUnit > 0.0f;
        const float wallTop = (float)r * 1.7320508f;    // tan(60 degrees)
        const float starTop = wallTop > (float)height ? wallTop : (float)height;

        if (starry) {
            const float vPerUnit = texRowsPerUnit / (float)starRows;
            const float uPerUnit = (float)tiles / (2.0f * (float)M_PI * (float)r);
            const float vTop = -(starTop - (float)height) * vPerUnit;
            GLint skyTexture = 0;

            count = 0;
            vtx = drawVertex;

            for (i = 0; i < NUM_SKY_DOME_FACES; i++) {
                angle_t a0 = an * i;
                angle_t a1 = an * (i + 1);
                float x0 = F2D3D(FixedMul(INT2F(r), dcos(a0)));
                float y0 = F2D3D(FixedMul(INT2F(r), dsin(a0)));
                float x1 = F2D3D(FixedMul(INT2F(r), dcos(a1)));
                float y1 = F2D3D(FixedMul(INT2F(r), dsin(a1)));

                if (starTop > (float)height) {
                    // wall: same winding and u as the ring, the tile repeating upwards
                    vtx[0].x = x0; vtx[0].y = y0; vtx[0].z = (float)height;
                    vtx[1].x = x0; vtx[1].y = y0; vtx[1].z = starTop;
                    vtx[2].x = x1; vtx[2].y = y1; vtx[2].z = starTop;
                    vtx[3].x = x1; vtx[3].y = y1; vtx[3].z = (float)height;
                    vtx[0].tu = vtx[1].tu = -(tu2 * i);
                    vtx[2].tu = vtx[3].tu = -(tu2 * (i + 1));
                    vtx[0].tv = vtx[3].tv = 0.0f;
                    vtx[1].tv = vtx[2].tv = vTop;
                    dglSetVertexColor(vtx, c1, 4);
                    dglTriangle(0 + count, 1 + count, 2 + count);
                    dglTriangle(3 + count, 0 + count, 2 + count);
                    count += 4;
                    vtx += 4;
                }

                // disc over the viewer, mapped flat, facing down
                vtx[0].x = 0.0f; vtx[0].y = 0.0f; vtx[0].z = starTop;
                vtx[1].x = x0;   vtx[1].y = y0;   vtx[1].z = starTop;
                vtx[2].x = x1;   vtx[2].y = y1;   vtx[2].z = starTop;
                vtx[0].tu = 0.0f;
                vtx[0].tv = 0.0f;
                vtx[1].tu = x0 * uPerUnit;
                vtx[1].tv = y0 * vPerUnit;
                vtx[2].tu = x1 * uPerUnit;
                vtx[2].tv = y1 * vPerUnit;
                dglSetVertexColor(vtx, c1, 3);
                dglTriangle(0 + count, 2 + count, 1 + count);
                count += 3;
                vtx += 3;
            }

            dglGetIntegerv(GL_TEXTURE_BINDING_2D, &skyTexture);
            dglBindTexture(GL_TEXTURE_2D, stars);
            dglDrawGeometry(count, drawVertex);
            dglBindTexture(GL_TEXTURE_2D, (dtexture)skyTexture);
        }

        count = 0;
        vtx = drawVertex;

        for (i = 0; i < NUM_SKY_DOME_FACES; i++) {
            angle_t a0 = an * i;
            angle_t a1 = an * (i + 1);
            float x0 = F2D3D(FixedMul(INT2F(r), dcos(a0)));
            float y0 = F2D3D(FixedMul(INT2F(r), dsin(a0)));
            float x1 = F2D3D(FixedMul(INT2F(r), dcos(a1)));
            float y1 = F2D3D(FixedMul(INT2F(r), dsin(a1)));
            int side;

            for (side = starry ? 1 : 0; side < 2; side++) {
                const boolean top = (side == 0);
                const float edge = top ? (float)height : -(float)height;
                const float far = top ? capTop : -capTop;
                const rcolor color = top ? topColor : bottomColor;
                const float lowZ = top ? edge : far;
                const float highZ = top ? far : edge;

                // wall from the ring edge to the cap, same winding as the ring
                vtx[0].x = x0; vtx[0].y = y0; vtx[0].z = lowZ;
                vtx[1].x = x0; vtx[1].y = y0; vtx[1].z = highZ;
                vtx[2].x = x1; vtx[2].y = y1; vtx[2].z = highZ;
                vtx[3].x = x1; vtx[3].y = y1; vtx[3].z = lowZ;
                vtx[0].tu = vtx[1].tu = vtx[2].tu = vtx[3].tu = 0.0f;
                vtx[0].tv = vtx[1].tv = vtx[2].tv = vtx[3].tv = 0.0f;
                dglSetVertexColor(vtx, color, 4);
                dglTriangle(0 + count, 1 + count, 2 + count);
                dglTriangle(3 + count, 0 + count, 2 + count);
                count += 4;
                vtx += 4;

                // cap triangle, facing the viewer inside the dome
                vtx[0].x = 0.0f; vtx[0].y = 0.0f; vtx[0].z = far;
                vtx[1].x = x0; vtx[1].y = y0; vtx[1].z = far;
                vtx[2].x = x1; vtx[2].y = y1; vtx[2].z = far;
                vtx[0].tu = vtx[1].tu = vtx[2].tu = 0.0f;
                vtx[0].tv = vtx[1].tv = vtx[2].tv = 0.0f;
                dglSetVertexColor(vtx, color, 3);
                if (top) {
                    dglTriangle(0 + count, 2 + count, 1 + count);
                }
                else {
                    dglTriangle(0 + count, 1 + count, 2 + count);
                }
                count += 3;
                vtx += 3;
            }
        }

        dglDisable(GL_TEXTURE_2D);
        dglDrawGeometry(count, drawVertex);
        dglEnable(GL_TEXTURE_2D);
    }

    // atsb: the below restore the renderer filter and also pops the depth test back
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, old2DMin);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, old2DMag);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, oldWrapS);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, oldWrapT);
#ifdef GL_TEXTURE_CUBE_MAP
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, oldCubeMin);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, oldCubeMag);
#endif

    dglDepthMask(GL_TRUE);
    dglEnable(GL_DEPTH_TEST);

    dglPopMatrix();
    dglMatrixMode(GL_PROJECTION);
    dglPopMatrix();
    dglMatrixMode(GL_MODELVIEW);

    dglCullFace(GL_FRONT);
    GL_SetState(GLSTATE_BLEND, 0);

#undef SKYDOME_RIGHT
#undef SKYDOME_LEFT
#undef SKYDOME_UV
#undef SKYDOME_VERTEX
#undef NUM_SKY_DOME_FACES
}

//
// R_DrawSimpleSky
//

static void R_DrawSimpleSky(int lump, int offset, boolean fillTop) {
    float pos1;
    float width;
    int height;
    int lumpheight;
    int gfxLmp;
    float row;
    float top;
    int fill;

    float skyScaleX = 1.3f;
    float skyScaleY = 1.0f;

    I_ShaderUnBind();

    if (fillTop) {
        R_UpdateSkyInfo(lump);
    }

    gfxLmp = GL_BindGfxTexture(lumpinfo[lump].name, true);

    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);

    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PRIMARY_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_TEXTURE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.2f);

    height = gfxheight[gfxLmp];
    lumpheight = gfxorigheight[gfxLmp];

    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    SKYVIEWPOS(viewangle, 1, pos1);

    width = ((float)SCREENWIDTH / (float)gfxwidth[gfxLmp]) * skyScaleX;
    row = ((float)lumpheight / (float)height) * skyScaleY;

    GL_SetState(GLSTATE_BLEND, 1);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    top = (float)offset - lumpheight + R_SkyPitchShift();

    // Looking up shows the space above the picture: star skies continue with
    // their star field, the others with the average color of their top rows
    // (stretching the top row streaked every star).
    fill = fillTop ? R_SkyFillHeight(top) : 0;
    if (fill > 0) {
        if (skyStarTexture && skyInfoLump == lump && gfxLmp >= 0) {
            const float scale = (float)gfxwidth[gfxLmp] / (float)skyStarWidth;

            // one texel per screen line like the picture, repeating upwards
            dglBindTexture(GL_TEXTURE_2D, skyStarTexture);
            GL_SetupAndDraw2DQuad(0, 0, SCREENWIDTH, fill,
                pos1 * scale, (width + pos1) * scale, -(float)fill / (float)skyStarRows, 0.0f, WHITE, 1);
            dglBindTexture(GL_TEXTURE_2D, gfxptr[gfxLmp]);
        }
        else {
            rcolor edgeTop;
            rcolor edgeBottom;

            R_GetSkyEdgeColors(lump, &edgeTop, &edgeBottom);
            dglDisable(GL_TEXTURE_2D);
            GL_SetupAndDraw2DQuad(0, 0, SCREENWIDTH, fill, 0, 0, 0, 0, edgeTop, 1);
            dglEnable(GL_TEXTURE_2D);
        }
    }

    GL_SetupAndDraw2DQuad(0, top, SCREENWIDTH, lumpheight,
        pos1, width + pos1, 0.006f, row, WHITE, 1);

    // Looking down shows the space below the picture: the average color of its bottom rows
    fill = fillTop ? R_SkyFillBelow(top + lumpheight) : SCREENHEIGHT;
    if (fill < SCREENHEIGHT) {
        rcolor edgeTop;
        rcolor edgeBottom;

        R_GetSkyEdgeColors(lump, &edgeTop, &edgeBottom);
        dglDisable(GL_TEXTURE_2D);
        GL_SetupAndDraw2DQuad(0, fill, SCREENWIDTH, SCREENHEIGHT - fill, 0, 0, 0, 0, edgeBottom, 1);
        dglEnable(GL_TEXTURE_2D);
    }

    GL_SetState(GLSTATE_BLEND, 0);

    glDisable(GL_ALPHA_TEST);
    dglPopMatrix();
    GL_ResetViewport();
    I_ShaderBind();
}

//
// R_DrawVoidSky
//

static void R_DrawVoidSky(void) {
    GL_SetOrtho(1);

    dglDisable(GL_TEXTURE_2D);
    dglColor4ubv((byte*)&sky->skycolor[2]);
    dglRecti(SCREENWIDTH, SCREENHEIGHT, 0, 0);
    dglEnable(GL_TEXTURE_2D);

    GL_ResetViewport();
}

//
// R_DrawTitleSky
//

static void R_DrawTitleSky(void) {
    R_DrawSimpleSky(skypicnum, 240, false);
    Draw_GfxImage(63, 25, sky->backdrop, D_RGBA(255, 255, 255, logoAlpha), false);
}

//
// R_DrawClouds
//

static void R_DrawClouds(void) {

    R_NeutralizeShaders();
    rfloat pos = 0.0f;
    vtx_t v[4];
    const float shift = R_SkyPitchShift();
    const int fill = R_SkyFillHeight(shift);

    I_ShaderUnBind();
    GL_SetTextureUnit(0, true);
    R_NeutralizeShaders();
    GL_BindGfxTexture(lumpinfo[skypicnum].name, true);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);

    R_BuildCloudAlphaTexture(skypicnum);
    if (gCloudAlphaTex) {
        dglBindTexture(GL_TEXTURE_2D, gCloudAlphaTex);
        curgfx = -1;	// (the same picture as the sky's background is not bound now)
    }

    pos = (TRUEANGLES(viewangle) / 360.0f) * 2.0f;

    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    GLboolean wasAlphaTest = glIsEnabled(GL_ALPHA_TEST);
    GLboolean wasBlend = glIsEnabled(GL_BLEND);
    GLint previousBlendSrc = 0, previousBlendDst = 0;
#ifdef GL_BLEND_SRC
    glGetIntegerv(GL_BLEND_SRC, &previousBlendSrc);
    glGetIntegerv(GL_BLEND_DST, &previousBlendDst);
#else
    previousBlendSrc = GL_SRC_ALPHA;
    previousBlendDst = GL_ONE_MINUS_SRC_ALPHA;
#endif

    dglDisable(GL_ALPHA_TEST);
    dglEnable(GL_BLEND);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    dglSetVertex(v);

    I_ShaderUnBind();
    dglDisable(GL_TEXTURE_2D);
    if (fill > 0) {
        // looking up: the top of the gradient continues above it
        GL_Set2DQuad(v, 0, 0, SCREENWIDTH, fill, 0, 0, 0, 0, 0);
        dglSetVertexColor(&v[0], PostProcessSkyColor(sky->skycolor[1], true), 4);
        GL_Draw2DQuad(v, true);
    }
    GL_Set2DQuad(v, 0, shift, SCREENWIDTH, 120, 0, 0, 0, 0, 0);
    dglSetVertexColor(&v[0], PostProcessSkyColor(sky->skycolor[1], true), 4);
    dglSetVertexColor(&v[2], PostProcessSkyColor(sky->skycolor[0], false), 2); // bottom
    GL_Draw2DQuad(v, true);
    {
        // looking down: the horizon's color continues below the gradient
        const int below = R_SkyFillBelow(shift + 120.0f);
        if (below < SCREENHEIGHT) {
            GL_Set2DQuad(v, 0, below, SCREENWIDTH, SCREENHEIGHT - below, 0, 0, 0, 0, 0);
            dglSetVertexColor(&v[0], PostProcessSkyColor(sky->skycolor[0], false), 4);
            GL_Draw2DQuad(v, true);
        }
    }
    dglEnable(GL_TEXTURE_2D);

    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_PRIMARY_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_TEXTURE);

    dglSetVertexColor(&v[0], sky->skycolor[2], 4);

    I_ShaderUnBind();
    GL_Set2DQuad(v, 0, shift, SCREENWIDTH, 120, 0, 0, 0, 0, 0);
    dglSetVertexColor(&v[0], PostProcessSkyColor(sky->skycolor[1], true), 4);
    dglSetVertexColor(&v[2], PostProcessSkyColor(sky->skycolor[0], false), 2);

    dglDisable(GL_TEXTURE_2D);

    GL_Draw2DQuad(v, true);

    dglEnable(GL_TEXTURE_2D);

    GL_SetTextureUnit(1, true);
    R_NeutralizeShaders();
    GL_SetTextureMode(GL_ADD);
    GL_UpdateEnvTexture(sky->skycolor[1]);
    GL_SetTextureUnit(0, true);
    R_NeutralizeShaders();

    dglSetVertexColor(&v[0], sky->skycolor[2], 4);
    v[0].a = v[1].a = v[2].a = v[3].a = 0x60;

    //
    // The cloud layer: a plane sloping down from above the viewer to the horizon (in the eye space of a level view,
    // y 0.4315 at distance 1, 0 at distance 2, drawn with a 45 degree field of view). It used to be moved with the
    // horizon by shifting the picture, which looking up near the vertical cannot follow: the plane's near edge came
    // down the screen and the dark top of the gradient filled the rest. Now it turns with the view pitch for real,
    // in the world's field of view (x and y scaled by tan(fov/2) / tan(22.5): a level view is the same picture),
    // and goes on to straight above the viewer, then on as a ceiling behind it, the texture with it.
    //
    {
        const float halfFov = r_fov.value * (float)(M_PI / 360.0);
        const float fov = (halfFov > 0.0f && halfFov < (float)(M_PI / 2.0)) ? r_fov.value : 45.0f;
        const float k = tanf(fov * (float)(M_PI / 360.0)) / tanf(22.5f * (float)(M_PI / 180.0));
        const float wide = 8.0f;                    // the original 2.205 wide strip, eight times: the sides looking up
        const float zenith = 2.0f * 0.4315f * k;    // the plane's height straight above the viewer
        const float tu0 = F2D3D(CloudOffsetX) - pos;
        const float tv0 = F2D3D(CloudOffsetY);
        float pitch = TRUEANGLES(viewpitch) - 90.0f;
        int seg;

        if (pitch > 90.0f) {
            pitch = 90.0f;
        }
        else if (pitch < -90.0f) {
            pitch = -90.0f;
        }

        GL_SetOrthoScale(1.0f);

        dglMatrixMode(GL_PROJECTION);
        dglLoadIdentity();
        dglViewFrustum(SCREENWIDTH, SCREENHEIGHT, fov, 0.1f);
        dglMatrixMode(GL_MODELVIEW);
        dglEnable(GL_BLEND);
        dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        // Draw the 3D overlay without touching depth, then restore.
        GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
        GLboolean previousDepth = GL_TRUE;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &previousDepth);
        dglDisable(GL_DEPTH_TEST);
        dglDepthMask(GL_FALSE);

        dglPushMatrix();
        dglLoadIdentity();
        dglRotatef(-pitch, 1.0f, 0.0f, 0.0f);

        // two quads: the slope from straight above to the horizon (eye z 0 .. -2), then the ceiling behind (0 .. 3)
        for (seg = 0; seg < 2; seg++) {
            const float zNear = seg == 0 ? 0.0f : 3.0f;
            const float zFar = seg == 0 ? -2.0f : 0.0f;
            const float yNear = zenith;
            const float yFar = seg == 0 ? 0.0f : zenith;

            // tu across x as before (1.5 over the strip), tv 2 per unit of eye z (0 at distance 1, 2 at the horizon)
            v[0].x = v[2].x = -1.1025f * wide * k;
            v[1].x = v[3].x = 1.1025f * wide * k;
            v[0].y = v[1].y = yNear;
            v[2].y = v[3].y = yFar;
            v[0].z = v[1].z = zNear;
            v[2].z = v[3].z = zFar;
            v[0].tu = v[2].tu = tu0 + (1.0f - wide) * 0.75f;
            v[1].tu = v[3].tu = tu0 + (1.0f + wide) * 0.75f;
            v[0].tv = v[1].tv = tv0 - 2.0f - 2.0f * zNear;
            v[2].tv = v[3].tv = tv0 - 2.0f - 2.0f * zFar;

            dglTriangle(0, 1, 2);
            dglTriangle(3, 2, 1);
            dglDrawGeometry(4, v);
        }
        dglPopMatrix();

        dglDepthMask(previousDepth);
        if (hadDepth)
            dglEnable(GL_DEPTH_TEST);
        else
            dglDisable(GL_DEPTH_TEST);
    }

    glBlendFunc(previousBlendSrc, previousBlendDst);
    if (wasAlphaTest)
        dglEnable(GL_ALPHA_TEST);
    else
        dglDisable(GL_ALPHA_TEST);
    if (wasBlend)
        dglEnable(GL_BLEND);
    else
        dglDisable(GL_BLEND);

    GL_SetDefaultCombiner();
    I_ShaderBind();
}

//
// R_DrawSkyboxCloud
//
// Cloud skies with r_skybox: a horizon and two cloud layers far above the
// viewer, turned with the view pitch and angle (from the earlier EX+ engine,
// dropped by the 5.0 update, after which cloud skies drew nothing at all with
// the default r_skybox 1).
//

static void R_DrawSkyboxCloud(void) {
    rcolor color;
    vtx_t v[4];
    GLboolean hadDepth;
    GLboolean previousDepth = GL_TRUE;
    GLboolean hadCull;

#define SKYBOX_SETALPHA(c, x)           \
    c ^= (((c >> 24) & 0xff) << 24);    \
    c |= ((rcolor)(x) << 24)

    R_NeutralizeShaders();
    GL_SetDefaultCombiner();
    GL_SetTextureUnit(0, true);

    //
    // hack to force ortho scale back to 1
    //
    GL_SetOrthoScale(1.0f);

    hadDepth = glIsEnabled(GL_DEPTH_TEST);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &previousDepth);
    hadCull = glIsEnabled(GL_CULL_FACE);
    dglDisable(GL_DEPTH_TEST);
    dglDepthMask(GL_FALSE);
    dglDisable(GL_CULL_FACE);

    //
    // setup view projection
    //
    dglMatrixMode(GL_PROJECTION);
    dglPushMatrix();
    dglLoadIdentity();
    dglViewFrustum(video_width, video_height, r_fov.value, 0.1f);
    dglMatrixMode(GL_MODELVIEW);
    dglPushMatrix();
    dglLoadIdentity();
    dglRotatef(-TRUEANGLES(viewpitch), 1.0f, 0.0f, 0.0f);

    dglSetVertex(v);

    //
    // disable textures for horizon effect
    //
    dglDisable(GL_TEXTURE_2D);

    //
    // draw horizon ceiling
    //
    v[0].x = -MAX_COORD; v[0].y = -MAX_COORD; v[0].z = 512;
    v[1].x = MAX_COORD;  v[1].y = -MAX_COORD; v[1].z = 512;
    v[2].x = MAX_COORD;  v[2].y = MAX_COORD;  v[2].z = 512;
    v[3].x = -MAX_COORD; v[3].y = MAX_COORD;  v[3].z = 512;

    dglSetVertexColor(&v[0], sky->skycolor[0], 4);

    dglTriangle(0, 1, 3);
    dglTriangle(2, 3, 1);
    dglDrawGeometry(4, v);

    //
    // draw horizon wall
    //
    v[0].x = -MAX_COORD; v[0].y = 512; v[0].z = 12;
    v[1].x = -MAX_COORD; v[1].y = 512; v[1].z = 512;
    v[2].x = MAX_COORD;  v[2].y = 512; v[2].z = 512;
    v[3].x = MAX_COORD;  v[3].y = 512; v[3].z = 12;

    dglSetVertexColor(&v[0], sky->skycolor[1], 1);
    dglSetVertexColor(&v[1], sky->skycolor[0], 1);
    dglSetVertexColor(&v[2], sky->skycolor[0], 1);
    dglSetVertexColor(&v[3], sky->skycolor[1], 1);

    dglTriangle(0, 1, 2);
    dglTriangle(3, 0, 2);
    dglDrawGeometry(4, v);

    //
    // below the horizon (looking down): the horizon's color goes on, a wall down
    // from the bottom of the one above and a floor under the viewer, as the
    // ceiling is above it (nothing was drawn there)
    //
    v[0].x = -MAX_COORD; v[0].y = 512; v[0].z = -512;
    v[1].x = -MAX_COORD; v[1].y = 512; v[1].z = 12;
    v[2].x = MAX_COORD;  v[2].y = 512; v[2].z = 12;
    v[3].x = MAX_COORD;  v[3].y = 512; v[3].z = -512;
    dglSetVertexColor(&v[0], sky->skycolor[1], 4);

    dglTriangle(0, 1, 2);
    dglTriangle(3, 0, 2);
    dglDrawGeometry(4, v);

    v[0].x = -MAX_COORD; v[0].y = -MAX_COORD; v[0].z = -512;
    v[1].x = MAX_COORD;  v[1].y = -MAX_COORD; v[1].z = -512;
    v[2].x = MAX_COORD;  v[2].y = MAX_COORD;  v[2].z = -512;
    v[3].x = -MAX_COORD; v[3].y = MAX_COORD;  v[3].z = -512;

    dglTriangle(0, 1, 3);
    dglTriangle(2, 3, 1);
    dglDrawGeometry(4, v);
    dglEnable(GL_TEXTURE_2D);

    //
    // turn the clouds with the view
    //
    dglRotatef(-TRUEANGLES(viewangle) + 90.0f, 0.0f, 0.0f, 1.0f);

    //
    // bind cloud texture and set blending
    //
    GL_BindGfxTexture(lumpinfo[skypicnum].name, false);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    GL_SetState(GLSTATE_BLEND, 1);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    //
    // draw first cloud layer
    //
    v[0].tu = sky_cloudpan1;      v[0].tv = sky_cloudpan1;
    v[1].tu = 16 + sky_cloudpan1; v[1].tv = sky_cloudpan1;
    v[2].tu = 16 + sky_cloudpan1; v[2].tv = 16 + sky_cloudpan1;
    v[3].tu = sky_cloudpan1;      v[3].tv = 16 + sky_cloudpan1;
    v[0].x = -MAX_COORD; v[0].y = -MAX_COORD; v[0].z = 768;
    v[1].x = MAX_COORD;  v[1].y = -MAX_COORD; v[1].z = 768;
    v[2].x = MAX_COORD;  v[2].y = MAX_COORD;  v[2].z = 768;
    v[3].x = -MAX_COORD; v[3].y = MAX_COORD;  v[3].z = 768;

    color = sky->skycolor[2];
    SKYBOX_SETALPHA(color, 0x3f);
    dglSetVertexColor(&v[0], color, 4);

    dglTriangle(0, 1, 3);
    dglTriangle(2, 3, 1);
    dglDrawGeometry(4, v);

    //
    // draw second cloud layer: same color and corners, new uv and height
    //
    v[0].tu = sky_cloudpan2;      v[0].tv = sky_cloudpan2;
    v[1].tu = 32 + sky_cloudpan2; v[1].tv = sky_cloudpan2;
    v[2].tu = 32 + sky_cloudpan2; v[2].tv = 32 + sky_cloudpan2;
    v[3].tu = sky_cloudpan2;      v[3].tv = 32 + sky_cloudpan2;
    v[0].z = v[1].z = v[2].z = v[3].z = 1024;

    dglTriangle(0, 1, 3);
    dglTriangle(2, 3, 1);
    dglDrawGeometry(4, v);

    //
    // add more contrast to the top cloud layer:
    // a non-textured plane blended over it
    //
    dglDisable(GL_TEXTURE_2D);
    SKYBOX_SETALPHA(color, 0x1f);
    dglSetVertexColor(&v[0], color, 4);
    dglTriangle(0, 1, 3);
    dglTriangle(2, 3, 1);
    dglDrawGeometry(4, v);
    dglEnable(GL_TEXTURE_2D);

    GL_SetState(GLSTATE_BLEND, 0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);

    dglPopMatrix();
    dglMatrixMode(GL_PROJECTION);
    dglPopMatrix();
    dglMatrixMode(GL_MODELVIEW);

    if (hadCull) {
        dglEnable(GL_CULL_FACE);
    }
    dglDepthMask(previousDepth);
    if (hadDepth) {
        dglEnable(GL_DEPTH_TEST);
    }
    else {
        dglDisable(GL_DEPTH_TEST);
    }

    GL_SetDefaultCombiner();
    I_ShaderBind();

#undef SKYBOX_SETALPHA
}

//
// R_SpreadFire
//

static void R_SpreadFire(byte* src1, byte* src2, int pixel, int counter, int* rand) {
    int randIdx = 0;
    byte* tmpSrc;

    if (pixel != 0) {
        randIdx = rndtable[*rand];
        *rand = ((*rand + 2) & 0xff);

        tmpSrc = (src1 + (((counter - (randIdx & 3)) + 1) & (FIRESKY_WIDTH - 1)));
        *(byte*)(tmpSrc - FIRESKY_WIDTH) = pixel - ((randIdx & 1));
    }
    else {
        *(byte*)(src2 - FIRESKY_WIDTH) = 0;
    }
}

//
// R_Fire
//

static void R_Fire(byte* buffer) {
    int counter = 0;
    int rand = 0;
    int step = 0;
    int pixel = 0;
    byte* src;
    byte* srcoffset;

    rand = (M_Random() & 0xff);
    src = buffer;
    counter = 0;
    src += FIRESKY_WIDTH;

    do {  // width
        srcoffset = (src + counter);
        pixel = *(byte*)srcoffset;

        step = 2;

        R_SpreadFire(src, srcoffset, pixel, counter, &rand);

        src += FIRESKY_WIDTH;
        srcoffset += FIRESKY_WIDTH;

        do {  // height
            pixel = *(byte*)srcoffset;
            step += 2;

            R_SpreadFire(src, srcoffset, pixel, counter, &rand);

            pixel = *(byte*)(srcoffset + FIRESKY_WIDTH);
            src += FIRESKY_WIDTH;
            srcoffset += FIRESKY_WIDTH;

            R_SpreadFire(src, srcoffset, pixel, counter, &rand);

            src += FIRESKY_WIDTH;
            srcoffset += FIRESKY_WIDTH;

        } while (step < FIRESKY_HEIGHT);

        counter++;
        src -= ((FIRESKY_WIDTH * FIRESKY_HEIGHT) - FIRESKY_WIDTH);

    } while (counter < FIRESKY_WIDTH);
}

//
// R_InitFire
//

static rcolor firetexture[FIRESKY_WIDTH * FIRESKY_HEIGHT];

void R_InitFire(void) {
    int i;

    // FIRE itself: g_start, once the first of the pictures, is always -1 now, and the picture after FIRE was taken
    // for it. In the map pack Mzansi that's its mountains: the fire was drawn into a corner of them.
    int fireLump = W_GetNumForName("FIRE");
    fireLumpGfxId = GL_GetGfxIdForLump(fireLump);
    if (fireLumpGfxId < 0) {
        I_Error("R_InitFire: FIRE is not a PNG picture");
    }
    dmemset(&firePal16, 0, sizeof(dPalette_t) * 256);
    for (i = 0; i < 16; i++) {
        firePal16[i].r = 16 * i;
        firePal16[i].g = 16 * i;
        firePal16[i].b = 16 * i;
        firePal16[i].a = 0xff;
    }

    fireBuffer = I_PNGReadData(fireLump,
        true, true, false, 0, 0, 0, 0);

    for (i = 0; i < 4096; i++) {
        fireBuffer[i] >>= 4;
    }
}

//
// R_FireTicker
//

static void R_FireTicker(void) {
    if (leveltime & 1) {
        R_Fire(fireBuffer);
    }
}

//
// R_DrawFire
//

static void R_DrawFire(void) {
    R_NeutralizeShaders();
    I_ShaderUnBind();
    GL_SetTextureUnit(0, true);
    float pos1;
    vtx_t v[4];
    dtexture t = gfxptr[fireLumpGfxId];
    int i;

    //
    // copy fire pixel data to texture data array
    //
    dmemset(firetexture, 0, sizeof(int) * FIRESKY_WIDTH * FIRESKY_HEIGHT);
    for (i = 0; i < FIRESKY_WIDTH * FIRESKY_HEIGHT; i++) {
        byte rgb[3];

        rgb[0] = firePal16[fireBuffer[i]].r;
        rgb[1] = firePal16[fireBuffer[i]].g;
        rgb[2] = firePal16[fireBuffer[i]].b;

        firetexture[i] = D_RGBA(rgb[2], rgb[1], rgb[0], 0xff);
    }

    if (!t) {
        dglGenTextures(1, &gfxptr[fireLumpGfxId]);
    }

    dglBindTexture(GL_TEXTURE_2D, gfxptr[fireLumpGfxId]);
    curgfx = fireLumpGfxId;	// (or the next picture, if it was the last one before, would not be bound)
    GL_CheckFillMode();
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);

    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PRIMARY_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_TEXTURE);
    if (devparm) {
        glBindCalls++;
    }


    if (!t) {
        //
        // copy data if it didn't exist before
        //
        dglTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            FIRESKY_WIDTH,
            FIRESKY_HEIGHT,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            firetexture
        );
    }
    else {
        //
        // update texture data
        //
        dglTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            0,
            0,
            FIRESKY_WIDTH,
            FIRESKY_HEIGHT,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            firetexture
        );
    }

    if (r_skybox.value <= 0) {
        const float shift = R_SkyPitchShift();
        const int fill = R_SkyFillHeight(shift);

        SKYVIEWPOS(viewangle, 4, pos1);

        if (fill > 0) {
            // looking up: the average color of the top of the fire continues above it
            GL_Set2DQuad(v, 0, 0, SCREENWIDTH, fill, 0, 0, 0, 0,
                R_ModulateColor(R_AverageRows((const byte*)firetexture, FIRESKY_WIDTH, 0, 4),
                    PostProcessSkyColor(sky->skycolor[0], false)));
            dglDisable(GL_TEXTURE_2D);
            GL_Draw2DQuad(v, 1);
            dglEnable(GL_TEXTURE_2D);
        }

        //
        // adjust UV by 0.0035f units due to the fire sky showing a
        // strip of color going along the top portion of the texture
        //
        GL_Set2DQuad(v, 0, shift, SCREENWIDTH, 120,
            pos1, 5.0f + pos1, 0.0035f, 1.0f, 0);

        dglSetVertexColor(&v[0], PostProcessSkyColor(sky->skycolor[0], false), 2);
        dglSetVertexColor(&v[2], PostProcessSkyColor(sky->skycolor[1], false), 2);

        GL_Draw2DQuad(v, 1);

        {
            // looking down: the average color of the bottom of the fire continues below it
            const int below = R_SkyFillBelow(shift + 120.0f);
            if (below < SCREENHEIGHT) {
                GL_Set2DQuad(v, 0, below, SCREENWIDTH, SCREENHEIGHT - below, 0, 0, 0, 0,
                    R_ModulateColor(R_AverageRows((const byte*)firetexture, FIRESKY_WIDTH, FIRESKY_HEIGHT - 4, 4),
                        PostProcessSkyColor(sky->skycolor[1], false)));
                dglDisable(GL_TEXTURE_2D);
                GL_Draw2DQuad(v, 1);
                dglEnable(GL_TEXTURE_2D);
            }
        }
    }
    else {
        R_DrawSkyDome(16, 1, 1024, 4096, -896, 0.0075f,
            sky->skycolor[0], sky->skycolor[1], true,
            R_AverageRows((const byte*)firetexture, FIRESKY_WIDTH, 0, 4),
            R_AverageRows((const byte*)firetexture, FIRESKY_WIDTH, FIRESKY_HEIGHT - 4, 4),
            0, 0, 0.0f);
    }
    GL_SetDefaultCombiner();
    I_ShaderBind();
}

//
// R_DrawSky
//

void R_DrawSky(void) {

    if (!sky) {
        return;
    }

    if (sky->flags & SKF_VOID) {
        R_DrawVoidSky();
    }
    else if (skypicnum >= 0) {
        if (sky->flags & SKF_CLOUD) {
            if (r_skybox.value <= 0) {
                R_DrawSimpleSky(skypicnum, 128, true);
                R_DrawClouds();
            }
            else {
                R_DrawSkyboxCloud();
            }
        }
        else {
            if (r_skybox.value <= 0) {
                R_DrawSimpleSky(skypicnum, 128, true);
            }
            else {
                rcolor edgeTop;
                rcolor edgeBottom;
                int gfx;

                GL_SetTextureUnit(0, true);
                R_NeutralizeShaders();
                R_UpdateSkyInfo(skypicnum);
                gfx = GL_BindGfxTexture(lumpinfo[skypicnum].name, true);
                dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
                dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);

                //
                // drawer will assume that the texture's
                // dimensions is already in powers of 2
                //
                R_GetSkyEdgeColors(skypicnum, &edgeTop, &edgeBottom);
                R_DrawSkyDome(4, 2, 512, 1024,
                    0, 0, WHITE, WHITE, true, edgeTop, edgeBottom,
                    skyStarTexture, skyStarRows,
                    gfx >= 0 ? (float)gfxheight[gfx] / 1024.0f : 0.0f);
            }
        }
    }

    if (sky->flags & SKF_FIRE) {
        R_DrawFire();
    }

    if (skybackdropnum >= 0) {
        if (sky->flags & SKF_FADEBACK) {
            R_DrawTitleSky();
        }
        else if (sky->flags & SKF_BACKGROUND) {
            if (r_skybox.value <= 0) {
                R_DrawSimpleSky(skybackdropnum, 170, false);
            }
            else {
                float h;
                float origh;
                int l;
                int domeheight;
                float offset;
                float base;

                GL_SetTextureUnit(0, true);
                R_NeutralizeShaders();
                l = GL_BindGfxTexture(lumpinfo[skybackdropnum].name, true);
                dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);
                dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_skyFilter.value == 0 ? GL_LINEAR : GL_NEAREST);

                //
                // handle the case for non-powers of 2 texture
                // dimensions. height and offset is adjusted
                // accordingly
                //
                origh = (float)gfxorigheight[l];
                h = (float)gfxheight[l];
                base = 160.0f - ((128 - origh) / 2.0f);
                domeheight = (int)(base / (origh / h));
                offset = (float)domeheight - base - 16.0f;

                // the backdrop is drawn over the sky with transparency: no caps
                R_DrawSkyDome(5, 1, domeheight, 768,
                    offset, 0.005f, WHITE, WHITE, false, 0, 0, 0, 0, 0.0f);
            }
        }
    }
}

//
// R_SkyTicker
//

void R_SkyTicker(void) {
    if (menuactive) {
        return;
    }

    if (!sky) {
        return;
    }

    if (sky->flags & SKF_CLOUD) {
        R_CloudTicker();
    }

    if (sky->flags & SKF_FIRE) {
        R_FireTicker();
    }

    if (sky->flags & SKF_FADEBACK) {
        R_TitleSkyTicker();
    }
}

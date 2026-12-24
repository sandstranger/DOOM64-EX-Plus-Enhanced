// Emacs style mode select   -*- C -*-
//-----------------------------------------------------------------------------
//
// Copyright(C) 1993-1997 Id Software, Inc.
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
// DESCRIPTION: OpenGL backend system
//
//-----------------------------------------------------------------------------

#ifndef ANDROID
#include <SDL3/SDL_opengl.h>
#else
#include "glad.h"
#endif

#ifdef SDL_PLATFORM_MACOS
#include <OpenGL/OpenGL.h>
#endif

#include "gl_main.h"
#include "i_sdlinput.h"
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "i_video.h"
#include "z_zone.h"
#include "r_main.h"
#include "gl_texture.h"
#include "con_console.h"
#include "m_misc.h"
#include "g_actions.h"
#include "dgl.h"
#include "i_sectorcombiner.h"
#include "gl_astc.h"
#include "i_video.h"
#ifdef ANDROID
#include "gl_passtrace.h"
#endif

int ViewWindowX = 0;
int ViewWindowY = 0;
int ViewWidth   = 0;
int ViewHeight  = 0;

int gl_max_texture_units;
int gl_max_texture_size;
boolean gl_has_combiner;

const char *gl_vendor;
const char *gl_renderer;
const char *gl_version;

static float glScaleFactor = 1.0f;

boolean    usingGL = false;
#ifndef ANDROID
float       max_anisotropic = 16.0;
#else
float       max_anisotropic = 2.0f;
#endif
boolean    widescreen = false;

CVAR_EXTERNAL(r_filter);
CVAR_EXTERNAL(r_texturecombiner);
CVAR_EXTERNAL(r_anisotropic);
CVAR_EXTERNAL(r_multisample);
CVAR_EXTERNAL(st_flashoverlay);
CVAR_EXTERNAL(r_colorscale);

#ifdef ANDROID
static float maxAllowedAnisotropyValue = 2.0f;
// Set by updateMaxAnisotropyValue on the java side's thread (-1: nothing new); the renderer takes it as it uses the values
// (it set the renderer's max_anisotropic there, while the render thread used it)
static int s_requestedAnisotropyValue = -1;

__attribute__((used)) __attribute__((visibility("default")))
void updateMaxAnisotropyValue (int targetAnisotropyValue) {
    __atomic_store_n(&s_requestedAnisotropyValue, (targetAnisotropyValue < 0) ? 0 : targetAnisotropyValue, __ATOMIC_RELAXED);
}

static void GL_TakeRequestedAnisotropy(void) {
    const int requested = __atomic_exchange_n(&s_requestedAnisotropyValue, -1, __ATOMIC_RELAXED);
    if (requested >= 0) {
        maxAllowedAnisotropyValue = (float)requested;
        max_anisotropic = (float)requested;
    }
}

#endif

void GL_OnResize(int w, int h);

//
// CMD_DumpGLExtensions
//

static CMD(DumpGLExtensions) {
    char *string;
    int i = 0;
    int len = 0;

    string = (char*)dglGetString(GL_EXTENSIONS);
    len = dstrlen(string);

    for(i = 0; i < len; i++) {
        if(string[i] == 0x20) {
            string[i] = '\n';
        }
    }

    M_WriteTextFile("GL_EXTENSIONS.TXT", string, len);
    CON_Printf(WHITE, "Written GL_EXTENSIONS.TXT\n");
}

// ======================== OGL Extensions ===================================

GL_ARB_multitexture_Define();
GL_EXT_compiled_vertex_array_Define();
GL_ARB_texture_env_combine_Define();
GL_EXT_texture_env_combine_Define();
GL_EXT_texture_filter_anisotropic_Define();

//
// GL_CheckExtension
//

boolean GL_CheckExtension(const char *ext) {
    if(SDL_GL_ExtensionSupported(ext)) {
        CON_Printf(WHITE, "GL Extension: %s = true\n", ext);
        return true;
    }
    else {
        CON_Printf(YELLOW, "GL Extension: %s = false\n", ext);
    }

    return false;
}

//
// GL_RegisterProc
//

void* GL_RegisterProc(const char *address) {
    void *proc = SDL_GL_GetProcAddress(address);
#ifdef ANDROID
    if (I_GLES_IsActive()) {
        if (dstreq(address, "glActiveTextureARB"))
            proc = SDL_GL_GetProcAddress("glActiveTexture");
    }
#endif

    if(!proc) {
        CON_Warnf("GL_RegisterProc: Failed to get proc address: %s", address);
        return NULL;
    }

    return proc;
}

//
// GL_SetOrtho
//

static byte checkortho = 0;

void GL_SetOrtho(boolean stretch) {
    float width;
    float height;

    if(checkortho) {
        if(widescreen) {
            if(stretch && checkortho == 2) {
                return;
            }
        }
        else {
            return;
        }
    }

    dglMatrixMode(GL_MODELVIEW);
    dglLoadIdentity();
    dglMatrixMode(GL_PROJECTION);
    dglLoadIdentity();

    if(widescreen && !stretch) {
        const float ratio = (4.0f / 3.0f);
        float fitwidth = ViewHeight * ratio;
        float fitx = (ViewWidth - fitwidth) / 2.0f;

        dglViewport(ViewWindowX + (int)fitx, ViewWindowY, (int)fitwidth, ViewHeight);
    }

    width = SCREENWIDTH;
    height = SCREENHEIGHT;

    if(glScaleFactor != 1.0f) {
        width /= glScaleFactor;
        height /= glScaleFactor;
    }

    dglOrtho(0, width, height, 0, -1, 1);

    checkortho = (stretch && widescreen) ? 2 : 1;
}

//
// GL_ResetViewport
//

void GL_ResetViewport(void) {
    if(widescreen) {
        dglViewport(ViewWindowX, ViewWindowY, ViewWidth, ViewHeight);
    }
}

//
// GL_SetOrthoScale
//

void GL_SetOrthoScale(float scale) {
    glScaleFactor = scale;
    checkortho = 0;
}

//
// GL_GetOrthoScale
//

float GL_GetOrthoScale(void) {
    return glScaleFactor;
}

//
// GL_SwapBuffers
//

void GL_SwapBuffers(void) {
    I_FinishUpdate();
}

//
// GL_GetScreenBuffer
//

byte* GL_GetScreenBuffer(int x, int y, int width, int height) {
    byte* buffer;
    byte* data;
    int i;
    int j;
    int offset1;
    int offset2;
    int pack;
    int col;

    col     = (width * 3);
    data    = (byte*)Z_Calloc(height * width * 3, PU_STATIC, 0);
    buffer  = (byte*)Z_Calloc(col, PU_STATIC, 0);

    //
    // 20120313 villsa - force pack alignment to 1
    //
    dglGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    dglPixelStorei(GL_PACK_ALIGNMENT, 1);
#ifndef ANDROID    
    dglFlush();
#endif    
    dglReadPixels(x, y, width, height, GL_RGB, GL_UNSIGNED_BYTE, data);
    dglPixelStorei(GL_PACK_ALIGNMENT, pack);

    //
    // Need to vertically flip the image
    // 20120313 villsa - better method to flip image. uses one buffer instead of two
    //
    for(i = 0; i < height / 2; i++) {
        for(j = 0; j < col; j++) {
            offset1 = (i * col) + j;
            offset2 = ((height - (i + 1)) * col) + j;

            buffer[j] = data[offset1];
            data[offset1] = data[offset2];
            data[offset2] = buffer[j];
        }
    }

    Z_Free(buffer);

    return data;
}

//
// GL_GetThumbnail
// What's in the back buffer now (call it before the swap: after it, what's left there is the driver's business,
// black on many), as a size x size RGB image, top row first, box-filtered down. Read as RGBA, the one format every
// GL, GLES and gl4es reads back.
//

// size x size RGB, top row first, box-filtered down from w x h RGBA rows bottom up
static void GL_ThumbnailFromRGBA(const byte* rgba, int w, int h, byte* out, int size) {
    int x, y, xx, yy;

    for(y = 0; y < size; y++) {
        // gl's rows are bottom up
        int y0 = (size - 1 - y) * h / size;
        int y1 = (size - y) * h / size;

        if(y1 <= y0) {
            y1 = y0 + 1;
        }

        for(x = 0; x < size; x++) {
            int x0 = x * w / size;
            int x1 = (x + 1) * w / size;
            unsigned int r = 0, g = 0, b = 0, n = 0;
            byte* o = out + (y * size + x) * 3;

            if(x1 <= x0) {
                x1 = x0 + 1;
            }

            for(yy = y0; yy < y1 && yy < h; yy++) {
                const byte* p = rgba + ((size_t)yy * w + x0) * 4;

                for(xx = x0; xx < x1 && xx < w; xx++, p += 4) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                    n++;
                }
            }

            if(!n) {
                n = 1;
            }

            o[0] = (byte)(r / n);
            o[1] = (byte)(g / n);
            o[2] = (byte)(b / n);
        }
    }
}

boolean GL_GetThumbnail(byte* out, int size) {
    byte* rgba;
    int w = video_width;
    int h = video_height;
    int pack;

    if(w <= 0 || h <= 0 || size <= 0) {
        return false;
    }

    rgba = (byte*)Z_Malloc(w * h * 4, PU_STATIC, 0);

    dglGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    dglPixelStorei(GL_PACK_ALIGNMENT, 4);
    dglReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    dglPixelStorei(GL_PACK_ALIGNMENT, pack);

    GL_ThumbnailFromRGBA(rgba, w, h, out, size);
    Z_Free(rgba);
    return true;
}

#ifdef ANDROID
//
// GL_RequestThumbnail, GL_TakeThumbnail
// The native renderer's thumbnail: the frame read at its end without a wait (I_GLES_RequestFrameRead), taken once
// the GPU is done with it (wait: now, for a save in the very frames after the capture)
//

void GL_RequestThumbnail(void) {
    I_GLES_RequestFrameRead(video_width, video_height);
}

boolean GL_ThumbnailPending(void) {
    return I_GLES_FrameReadPending();
}

boolean GL_TakeThumbnail(byte* out, int size, boolean wait) {
    GLsizei w = 0, h = 0;
    const GLubyte* rgba = I_GLES_TakeFrameRead(wait, &w, &h);
    if(!rgba) {
        return false;
    }
    GL_ThumbnailFromRGBA(rgba, w, h, out, size);
    I_GLES_ReleaseFrameRead();
    return true;
}

//
// GL_TakeScreenRead
// The screen read at the end of a frame (GL_RequestThumbnail's read) as GL_GetScreenBuffer gives it: RGB, the
// top row first, Z_Calloc'd. NULL while the GPU is not done with it.
//

byte* GL_TakeScreenRead(boolean wait, int* width, int* height) {
    GLsizei w = 0, h = 0;
    const GLubyte* rgba = I_GLES_TakeFrameRead(wait, &w, &h);
    byte* data;
    int x;
    int y;

    if(!rgba) {
        return NULL;
    }
    data = (byte*)Z_Calloc((size_t)w * h * 3, PU_STATIC, 0);
    for(y = 0; y < h; y++) {
        const GLubyte* src = rgba + (size_t)y * w * 4;
        byte* dst = data + (size_t)(h - 1 - y) * w * 3;
        for(x = 0; x < w; x++) {
            dst[x * 3 + 0] = src[x * 4 + 0];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 2];
        }
    }
    I_GLES_ReleaseFrameRead();
    *width = w;
    *height = h;
    return data;
}
#endif

//
// GL_SetTextureFilter
//

void GL_SetTextureFilter(void) {
    if(!usingGL) {
        return;
    }

    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (int)r_filter.value == 1 ? GL_LINEAR : GL_NEAREST);
    dglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (int)r_filter.value == 1 ? GL_LINEAR : GL_NEAREST);

    if(has_GL_EXT_texture_filter_anisotropic) {
#ifdef ANDROID
        GL_TakeRequestedAnisotropy();
#endif
        if(r_anisotropic.value) {
            dglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, max_anisotropic);
        }
        else {
            dglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 0);
        }
    }
}

//
// GL_SetDefaultCombiner
//

void GL_SetDefaultCombiner(void) {
    if (!usingGL) {
        return;
    }

    if(has_GL_ARB_multitexture) {
        GL_SetTextureUnit(1, false);
        GL_SetTextureUnit(2, false);
        GL_SetTextureUnit(3, false);
        GL_SetTextureUnit(0, true);
    }

    GL_CheckFillMode();

    if(r_texturecombiner.value > 0) {
        dglTexCombModulate(GL_TEXTURE0_ARB, GL_PRIMARY_COLOR);
    }
    else {
        GL_SetTextureMode(GL_MODULATE);
    }
}

//
// GL_SetColorScale
//

void GL_SetColorScale(void) {
    if (!usingGL) {
        return;
    }

    int cs = (int)r_colorscale.value;

    switch(cs) {
        case 1:
            dglTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 2);
            break;
        case 2:
            dglTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 4);
            break;
        default:
            dglTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 1);
            break;
    }
}

//
// GL_Set2DQuad
//

void GL_Set2DQuad(vtx_t *v, float x, float y, int width, int height,
                  float u1, float u2, float v1, float v2, rcolor c) {
    float left, right, top, bottom;

    //
    // in the ortho projection's own units, as Draw_BigText and the rest of the 2D are. It scaled them by
    // ViewWidth / video_width (the window's pixels over the size the window was asked for), which moved and
    // grew everything drawn through here (the menus' skull, the title and legal screens, the weapon, the HUD's
    // pictures, the mouse pointer) wherever those differ: HiDPI, a window fullscreened or resized, android's
    // system bars and cutouts
    //
    left = x;
    right = left + width;
    top = y;
    bottom = top + height;

    v[0].x = v[2].x = left;
    v[1].x = v[3].x = right;
    v[0].y = v[1].y = top;
    v[2].y = v[3].y = bottom;

    v[0].z = v[1].z = v[2].z = v[3].z = 0.0f;

    v[0].tu = u1;
    v[2].tu = u1;
    v[1].tu = u2;
    v[3].tu = u2;
    v[0].tv = v1;
    v[1].tv = v1;
    v[2].tv = v2;
    v[3].tv = v2;

    dglSetVertexColor(v, c, 4);
}

//
// GL_Draw2DQuad
//

void GL_Draw2DQuad(vtx_t *v, boolean stretch) {
    GL_SetOrtho(stretch);

    dglSetVertex(v);
    dglTriangle(0, 1, 2);
    dglTriangle(3, 2, 1);
    dglDrawGeometry(4, v);

    GL_ResetViewport();

    if(devparm) {
        vertCount += 4;
    }
}

//
// GL_SetupAndDraw2DQuad
//

void GL_SetupAndDraw2DQuad(float x, float y, int width, int height,
                           float u1, float u2, float v1, float v2, rcolor c, boolean stretch) {
    vtx_t v[4];

    GL_Set2DQuad(v, x, y, width, height, u1, u2, v1, v2, c);
    GL_Draw2DQuad(v, stretch);
}

//
// GL_SetState
//

static int glstate_flag = 0;

void GL_SetState(int bit, boolean enable) {
#define TOGGLEGLBIT(flag, bit)                          \
    if(enable && !(glstate_flag & (1 << flag)))         \
    {                                                   \
        dglEnable(bit);                                 \
        glstate_flag |= (1 << flag);                    \
    }                                                   \
    else if(!enable && (glstate_flag & (1 << flag)))    \
    {                                                   \
        dglDisable(bit);                                \
        glstate_flag &= ~(1 << flag);                   \
    }

    switch(bit) {
    case GLSTATE_BLEND:
        TOGGLEGLBIT(GLSTATE_BLEND, GL_BLEND);
        break;
    case GLSTATE_CULL:
        TOGGLEGLBIT(GLSTATE_CULL, GL_CULL_FACE);
        break;
    case GLSTATE_TEXTURE0:
        TOGGLEGLBIT(GLSTATE_TEXTURE0, GL_TEXTURE_2D);
        break;
    case GLSTATE_TEXTURE1:
        TOGGLEGLBIT(GLSTATE_TEXTURE1, GL_TEXTURE_2D);
        break;
    case GLSTATE_TEXTURE2:
        TOGGLEGLBIT(GLSTATE_TEXTURE2, GL_TEXTURE_2D);
        break;
    case GLSTATE_TEXTURE3:
        TOGGLEGLBIT(GLSTATE_TEXTURE3, GL_TEXTURE_2D);
        break;
    default:
        CON_Warnf("GL_SetState: unknown bit flag: %i\n", bit);
        break;
    }

#undef TOGGLEGLBIT
}

//
// GL_CheckFillMode
//

void GL_CheckFillMode(void) {
    if(r_fillmode.value <= 0) {
        GL_SetState(GLSTATE_TEXTURE0, 0);
    }
    else if(r_fillmode.value > 0) {
        GL_SetState(GLSTATE_TEXTURE0, 1);
    }
}

//
// GL_ClearView
//

void GL_ClearView(rcolor clearcolor) {
    float f[4];

    dglGetColorf(clearcolor, f);
    dglClearColor(f[0], f[1], f[2], f[3]);

    // Every drawer starts its frame here: clear the whole surface, color and depth. The depth
    // write mask the last frame left off (the weapon sprite, GL_BindSpriteTexture, when no HUD
    // graphic was drawn after it) made glClear skip the depth, and the scissor the last frame
    // left could make it partial. A tile-based GPU then loads from memory what it was not told
    // to clear - and the world was depth tested against the last frame's depth.
    dglDisable(GL_SCISSOR_TEST);
    dglDepthMask(GL_TRUE);
    dglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    dglEnable(GL_SCISSOR_TEST);    // on for good since GL_Init

    dglViewport(ViewWindowX, ViewWindowY, ViewWidth, ViewHeight);
    dglScissor(ViewWindowX, ViewWindowY, ViewWidth, ViewHeight);
}

//
// GL_GetBool
//

boolean GL_GetBool(int x) {
    byte b;
    dglGetBooleanv(x, &b);

    return (bool)b;
}

//
// CalcViewSize
//

static void CalcViewSize(void) {
    ViewWidth  = (win_px_w > 0) ? win_px_w : video_width;
    ViewHeight = (win_px_h > 0) ? win_px_h : video_height;

    widescreen = !dfcmp(((float)ViewWidth / (float)ViewHeight), (4.0f / 3.0f));

    ViewWindowX = 0;
    ViewWindowY = 0;
}

//
// GL_OnResize
// Keep GL viewport in sync with res.
//

void GL_OnResize(int w, int h) {
    ViewWidth  = w;
    ViewHeight = h;
    ViewWindowX = 0;
    ViewWindowY = 0;

    widescreen = !dfcmp(((float)w / (float)h), (4.0f / 3.0f));

    dglViewport(0, 0, w, h);
    dglScissor(0, 0, w, h);

    checkortho = 0;
}

#ifdef ANDROID
// the pass tracer's settings (gl_passtrace.h): "passtrace N", "passtrace_angle 0|1", "anglecounters N"
static CMD(PassTrace) {
    GL_PassTraceCommand((const char*)(intptr_t)data, param[0]);
}
#endif

//
// GL_Init
//

void GL_Init(void) {
    gl_vendor = (const char *)dglGetString(GL_VENDOR);
    I_Printf("GL_VENDOR: %s\n", gl_vendor);
    gl_renderer = (const char *)dglGetString(GL_RENDERER);
    I_Printf("GL_RENDERER: %s\n", gl_renderer);
    gl_version = (const char *)dglGetString(GL_VERSION);
    I_Printf("GL_VERSION: %s\n", gl_version);
    dglGetIntegerv(GL_MAX_TEXTURE_SIZE, &gl_max_texture_size);
    I_Printf("GL_MAX_TEXTURE_SIZE: %i\n", gl_max_texture_size);
    dglGetIntegerv(GL_MAX_TEXTURE_UNITS_ARB, &gl_max_texture_units);
    I_Printf("GL_MAX_TEXTURE_UNITS_ARB: %i\n", gl_max_texture_units);

    if(gl_max_texture_units <= 2) {
        CON_Warnf("Not enough texture units supported...\n");
    }

    CalcViewSize();

    dglViewport(0, 0, ViewWidth, ViewHeight);
    dglClearDepth(1.0f);
    dglDisable(GL_TEXTURE_2D);
    dglEnable(GL_CULL_FACE);
    dglCullFace(GL_FRONT);
    dglShadeModel(GL_SMOOTH);
    dglHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
    dglDepthFunc(GL_LEQUAL);
    dglAlphaFunc(GL_GEQUAL, ALPHACLEARGLOBAL);
    dglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    dglFogi(GL_FOG_MODE, GL_LINEAR);
    dglHint(GL_FOG_HINT, GL_NICEST);
    dglEnable(GL_SCISSOR_TEST);
    dglEnable(GL_DITHER);

    GL_SetTextureFilter();
    GL_SetDefaultCombiner();
    GL_SetColorScale();

    r_fillmode.value = 1.0f;

#ifdef ANDROID
    if (I_GLES_IsActive()) {
        /* The native OpenGL ES backend emulates multitexturing and the texture
           combiners, the way GL4ES reports them. */
        has_GL_ARB_multitexture = true;
        has_GL_ARB_texture_env_combine = true;
        has_GL_EXT_texture_env_combine = true;
        GL_EXT_texture_filter_anisotropic_Init();
    } else
#endif
    {
        GL_ARB_multitexture_Init();
        GL_ARB_texture_env_combine_Init();
        GL_EXT_texture_env_combine_Init();
        GL_EXT_texture_filter_anisotropic_Init();
    }

    if(!has_GL_ARB_multitexture) {
        CON_Warnf("GL_ARB_multitexture not supported...\n");
    }

    gl_has_combiner = (has_GL_ARB_texture_env_combine | has_GL_EXT_texture_env_combine);

    if(!gl_has_combiner) {
        CON_Warnf("Texture combiners not supported...\n");
        CON_Warnf("Setting r_texturecombiner to 0\n");
        CON_CvarSetValue(r_texturecombiner.name, 0.0f);
    }

    dglEnableClientState(GL_VERTEX_ARRAY);
    dglEnableClientState(GL_TEXTURE_COORD_ARRAY);
    dglEnableClientState(GL_COLOR_ARRAY);


    glScaleFactor = 1.0f;

    if(has_GL_EXT_texture_filter_anisotropic) {
        dglGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_anisotropic);
#ifdef ANDROID
        GL_TakeRequestedAnisotropy();   // (a value set before the renderer started; GL's maximum caps it below)
        dglGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_anisotropic);
        if (max_anisotropic > maxAllowedAnisotropyValue){
            max_anisotropic = maxAllowedAnisotropyValue;
        }
#endif
    }

    usingGL = true;

    G_AddCommand("dumpglext", CMD_DumpGLExtensions, 0);
#ifdef ANDROID
    G_AddCommand("passtrace", CMD_PassTrace, (int64_t)(intptr_t)"passtrace");
    G_AddCommand("passtrace_angle", CMD_PassTrace, (int64_t)(intptr_t)"passtrace_angle");
    G_AddCommand("anglecounters", CMD_PassTrace, (int64_t)(intptr_t)"anglecounters");
#endif

    // atsb: initialise the glue!!!
    I_SectorCombiner_Init();

#ifdef DOOM64_ASTC
    // the PNG textures as ASTC (core in OpenGL ES 3.2)
    GL_AstcInit();
#endif
}

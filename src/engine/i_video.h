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

#ifndef __I_VIDEO_H__
#define __I_VIDEO_H__

#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_video.h>


////////////Video///////////////

extern SDL_Surface* screen;
extern SDL_Window* window;
void I_InitVideo(void);
void I_InitScreen(void);
void I_ShutdownVideo(void);
void I_SetMenuCursorMouseRect();
void I_ToggleFullscreen(void);
void V_RegisterCvars();

/* Returns 2/3 for native Android GLES, or 0 for desktop / GL4ES compatibility. */
int I_GetGLESVersion(void);

extern float display_scale;
extern int win_px_w, win_px_h;


#ifdef ANDROID
// Whether the OpenGL ES 2.0 path renders (the launcher's choice); else the OpenGL ES 3.2 one
int I_VideoUsesGLES2_0(void);
#endif

#endif

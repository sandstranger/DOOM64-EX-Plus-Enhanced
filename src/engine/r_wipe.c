// Emacs style mode select   -*- C -*-
//-----------------------------------------------------------------------------
//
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
// DESCRIPTION: Endlevel wipe FX.
//
//-----------------------------------------------------------------------------

#include "r_wipe.h"
#include "doomdef.h"
#include "i_system.h"
#include "gl_texture.h"
#include "doomstat.h"
#include "dgl.h"
#include "m_menu.h"
#include "i_shaders.h"

static dtexture wipeMeltTexture = 0;
static dtexture wipeStartTexture = 0;	// WIPE_CaptureScreen's, for the next wipe
static int wipeFadeAlpha = 0;

//
// WIPE_CaptureScreen
//

void WIPE_CaptureScreen(void) {
	GL_UnloadTexture(&wipeStartTexture);
	wipeStartTexture = GL_ScreenToTexture();
	curtexture = cursprite = curgfx = -1;	// (it's bound now, not whatever those say)
}

//
// WIPE_CaptureDrawer
//

void WIPE_CaptureDrawer(void (*draw)(void)) {
	if (!draw) {
		return;
	}
#ifdef ANDROID
	// drawn into the texture itself: a copy out of the window would end its render pass
	GL_UnloadTexture(&wipeStartTexture);
	wipeStartTexture = GL_BeginScreenTexture();
	I_ShaderBind();
	draw();
	I_ShaderUnBind();
	GL_EndScreenTexture();
	curtexture = cursprite = curgfx = -1;
#else
	I_ShaderBind();
	draw();
	I_ShaderUnBind();
	WIPE_CaptureScreen();
#endif
}

//
// WIPE_DiscardCapture
//

void WIPE_DiscardCapture(void) {
	GL_UnloadTexture(&wipeStartTexture);
}

// the captured screen if there's one, else what's in the back buffer now (as it always was)
static dtexture WIPE_StartTexture(void) {
	dtexture texture = wipeStartTexture;

	wipeStartTexture = 0;
	if (!texture) {
		texture = GL_ScreenToTexture();
	}
	curtexture = cursprite = curgfx = -1;
	return texture;
}

//
// WIPE_DisplayScreen
//

static void WIPE_RefreshDelay(void) {
	int starttime = I_GetTime();
	int tics = 0;

	do {
		tics = I_GetTime() - starttime;
		//
		// don't bash the CPU
		//
		I_Sleep(1);
	} while (!tics);
}

//
// WIPE_FadeScreen
//

static void WIPE_FadeTexture(int fadetics) {
	int padw, padh;
	vtx_t v[4];
	float left, right, top, bottom;

	wipeFadeAlpha = 0xff;

	GL_ScreenTextureSize(&padw, &padh);

	GL_SetState(GLSTATE_BLEND, 1);
	dglEnable(GL_TEXTURE_2D);

	//
	// setup vertex coordinates for plane
	//
	left = (float)(ViewWindowX * ViewWidth / video_width);
	right = left + (SCREENWIDTH * ViewWidth / video_width);
	top = (float)(ViewWindowY * ViewHeight / video_height);
	bottom = top + (SCREENHEIGHT * ViewHeight / video_height);

	v[0].x = v[2].x = left;
	v[1].x = v[3].x = right;
	v[0].y = v[1].y = top;
	v[2].y = v[3].y = bottom;

	v[0].z = v[1].z = v[2].z = v[3].z = 0.0f;

	v[0].tu = v[2].tu = 0.0f;
	v[1].tu = v[3].tu = (float)video_width / (float)padw;
	v[0].tv = v[1].tv = (float)video_height / (float)padh;
	v[2].tv = v[3].tv = 0.0f;

	dglBindTexture(GL_TEXTURE_2D, wipeMeltTexture);

	//
	// begin fade out
	//
	while (wipeFadeAlpha > 0) {
		rcolor color;

		//
		// clear frame
		//
		GL_ClearView(0xFF000000);

		if (wipeFadeAlpha < 0) {
			wipeFadeAlpha = 0;
		}

		//
		// display screen overlay
		//
		color = D_RGBA(wipeFadeAlpha, wipeFadeAlpha, wipeFadeAlpha, 0xff);

		dglSetVertexColor(v, color, 4);
		GL_Draw2DQuad(v, 1);

		GL_SwapBuffers();

		WIPE_RefreshDelay();

		wipeFadeAlpha -= fadetics;
	}

	GL_SetState(GLSTATE_BLEND, 0);
	GL_UnloadTexture(&wipeMeltTexture);
}

void WIPE_FadeScreen(int fadetics) {
	I_ShaderUnBind();

	allowmenu = false;

	wipeMeltTexture = WIPE_StartTexture();
	WIPE_FadeTexture(fadetics);

	allowmenu = true;

	I_ShaderBind();
}

//
// WIPE_MeltScreen
//

void WIPE_MeltScreen(void) {
	int padw, padh;
	vtx_t v[4];
	vtx_t v2[4];
	float left, right, top, bottom;
	int i = 0;

	I_ShaderUnBind();

	M_ClearMenus();
	allowmenu = false;

	wipeMeltTexture = WIPE_StartTexture();

	GL_ScreenTextureSize(&padw, &padh);

	GL_SetState(GLSTATE_BLEND, 1);
	dglEnable(GL_TEXTURE_2D);

	//
	// setup vertex coordinates for plane
	//
	left = (float)(ViewWindowX * ViewWidth / video_width);
	right = left + (SCREENWIDTH * ViewWidth / video_width);
	top = (float)(ViewWindowY * ViewHeight / video_height);
	bottom = top + (SCREENHEIGHT * ViewHeight / video_height);

	v[0].x = v[2].x = left;
	v[1].x = v[3].x = right;
	v[0].y = v[1].y = top;
	v[2].y = v[3].y = bottom;

	v[0].z = v[1].z = v[2].z = v[3].z = 0.0f;

	v[0].tu = v[2].tu = 0.0f;
	v[1].tu = v[3].tu = (float)video_width / (float)padw;
	v[0].tv = v[1].tv = (float)video_height / (float)padh;
	v[2].tv = v[3].tv = 0.0f;

	dmemcpy(v2, v, sizeof(vtx_t) * 4);

	dglBindTexture(GL_TEXTURE_2D, wipeMeltTexture);
	GL_SetTextureMode(GL_ADD);

	for (i = 0; i < 160; i += 2) {
		int j;

		GL_ClearView(0xFF000000);

		dglSetVertexColor(v2, D_RGBA(1, 0, 0, 0xff), 4);
		GL_Draw2DQuad(v2, 1);

		dglSetVertexColor(v, D_RGBA(0, 0, 0, 0x10), 4);
		GL_Draw2DQuad(v, 1);

		//
		// move screen down. without clearing the frame, we should
		// get a nice melt effect using the HOM effect
		//
		for (j = 0; j < 4; j++) {
			v[j].y += 0.5f;
		}

		//
		// update screen buffer: the screen's own pixels, the corner the quads draw (GL_ScreenToTexture)
		//
		dglCopyTexSubImage2D(
			GL_TEXTURE_2D,
			0,
			0,
			0,
			0,
			0,
			video_width,
			video_height
		);

		GL_SwapBuffers();

		WIPE_RefreshDelay();
	}

	//
	// reset combiners and blending
	//
	GL_SetTextureMode(GL_MODULATE);
	GL_SetDefaultCombiner();
	GL_SetState(GLSTATE_BLEND, 0);

	//
	// fade screen out: from the melt's last frame, which the texture holds (it was read back again after the
	// swap)
	//
	WIPE_FadeTexture(6);

	allowmenu = true;

	I_ShaderBind();
}

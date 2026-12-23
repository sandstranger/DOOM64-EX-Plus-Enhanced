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
// DESCRIPTION:
//    SDL Stuff
//
//-----------------------------------------------------------------------------

#include <stdio.h>
#ifndef ANDROID
#include <SDL3/SDL_opengl.h>
#else
#include "glad.h"
#include "AngleShaderCache.h"
#include "SwappyController.h"
#include "dgl_gles.h"
#include "gl_passtrace.h"
#endif

#ifdef SDL_PLATFORM_WIN32
#include <nvapi/nvapi.h>
#include <nvapi/NvApiDriverSettings.h>

#endif
#include "i_video.h"
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "i_sdlinput.h"
#include "gl_main.h"
#include "con_cvar.h"

#ifdef ANDROID
#include <stdlib.h>
#endif

SDL_Window* window = NULL;
SDL_GLContext   glContext = NULL;
static bool gladWasLoaded = false;

CVAR(r_trishader, 1);
CVAR(v_checkratio, 0);
//
// styd: on-screen framerate counter.
// The engine already computes one in ST_DrawFPS, but until now it was only
// reachable through -devparm, which floods the screen with developer stats.
// This exposes just the counter.
//
CVAR(v_showfps, 0);

CVAR_CMD(v_maxfps, 500) {

    /*
     This max fps limit is only enforced with vsync off and interpolation enabled

     The default picked is 500 because it handles the case of maximizing fps on a 480Hz monitor
     and it is not too CPU/GPU intensive when it can be reached

	 limit max fps to 1000 because:

	- more than 1000 is not really needed (until monitors reach that some day)
	- very high refresh rates cause higher GPU/CPU wattage and more importantly
	  can cause nasty GPU coil whine at 1500+ fps.
	  A RTX 4080S can reach > 2000 fps, producing heavy coil whine and not good for the GPU
	- RTSS, a well known external framerate limiter, cap max fps to 1000

	*/

	v_maxfps.value = SDL_clamp(v_maxfps.value, 60, 1000);
}
CVAR(v_fullscreen, 0);
CVAR_EXTERNAL(m_menumouse);
CVAR_CMD(v_vsync, 1) {
#ifdef ANDROID
    // Swappy paces every frame (SwappySwapBuffers, the launcher's target frame rate): the swap interval stays 1,
    // whatever vsync is set to (0 let the surface present at once, past Swappy's pacing)
    SDL_GL_SetSwapInterval(1);
#else
    SDL_GL_SetSwapInterval((int)v_vsync.value);
#endif
}

float display_scale = 1.0f;
SDL_Surface* screen;
int video_width;
int video_height;
float video_ratio;
boolean window_focused = true;

float mouse_x = 0.0f;
float mouse_y = 0.0f;

int win_px_w = 0;
int win_px_h = 0;

#if ANDROID
static int g_screenWidth = -1;
static int g_screenHeight = -1;
static bool g_useGLES2_0 = false;

// (both set on the java side's thread, read on the game's: atomically)
__attribute__((used)) __attribute__((visibility("default")))
void setScreenResolution (const int screenWidth, const int screenHeight){
    __atomic_store_n(&g_screenWidth, screenWidth, __ATOMIC_RELAXED);
    __atomic_store_n(&g_screenHeight, screenHeight, __ATOMIC_RELAXED);
}
__attribute__((used)) __attribute__((visibility("default")))
void setUseGLES2_0State (const int useGLES2_0){    // (an int: JNA passes a java 'boolean' as a 32 bit int)
    __atomic_store_n(&g_useGLES2_0, useGLES2_0 != 0, __ATOMIC_RELAXED);
}

// Whether the OpenGL ES 2.0 path renders (the legacy gl4es): it keeps the PNG textures uncompressed, the OpenGL ES 3.2
// one (NG-GL4ES) has them as ASTC (gl_astc.cpp)
int I_VideoUsesGLES2_0(void) {
    return __atomic_load_n(&g_useGLES2_0, __ATOMIC_RELAXED) ? 1 : 0;
}
#endif

int I_GetGLESVersion(void) {
#ifdef ANDROID
    /* Decided once when the context is created, never queried per call. */
    return I_GLES_FeatureLevel();
#else
    return 0;
#endif
}

void GL_OnResize(int w, int h);

static void GetNativeDisplayPixels(int* out_w, int* out_h, SDL_Window* window) {
    *out_w = 0; *out_h = 0;

    SDL_DisplayID display = 0;
    if (window) {
        display = SDL_GetDisplayForWindow(window);
        if (!display) {
            I_Printf("SDL3: SDL_GetDisplayForWindow failed (%s)", SDL_GetError());
        }
    }
    if (!display) {
        display = SDL_GetPrimaryDisplay();
        if (!display) {
            I_Printf("SDL3: SDL_GetPrimaryDisplay failed (%s)", SDL_GetError());
        }
    }

    const SDL_DisplayMode* dm = NULL;
    if (display) {
        dm = SDL_GetDesktopDisplayMode(display);
        if (!dm) {
            I_Printf("SDL3: SDL_GetDesktopDisplayMode failed (%s)", SDL_GetError());
            dm = SDL_GetCurrentDisplayMode(display);
            if (!dm) {
                I_Printf("SDL3: SDL_GetCurrentDisplayMode failed (%s)", SDL_GetError());
            }
        }
    }

    if (dm) {
        *out_w = dm->w;
        *out_h = dm->h;
        return;
    }

    *out_w = 1920;
    *out_h = 1080;
    I_Printf("SDL3: SDL_DisplayMode falling back to %dx%d", *out_w, *out_h);
}

#ifdef SDL_PLATFORM_WIN32

// returns true on error
static boolean NVAPI_IS_ERROR(NvAPI_Status status)
{
    if (status == NVAPI_OK) return false;

    if (status != NVAPI_LIBRARY_NOT_FOUND) {
        NvAPI_ShortString szDesc = { 0 };
        NvAPI_GetErrorMessage(status, szDesc);
        I_Printf("NVAPI error: %s\n", szDesc);
    } // else not a NVIDIA system, do not log error
    return true;
}

// set the NVIDIA Control Panel "Vulkan/OpenGL present method" setting for custom profile "DOOM64EX+" 
// to "Prefer layered on DXGI Swapchain" if "use" is true, or to "Prefer native" otherwise
// "Prefer layered on DXGI Swapchain" is necessary for proper borderless
// "Prefer native" (or "Auto" which is the default) is necessary for proper exclusive fullscreen
static void setUseDXGISwapChainNVIDIA(boolean use) {

    NvAPI_Status status, createAppStatus;
    NvDRSProfileHandle hProfile = 0;
    NvDRSSessionHandle hSession = 0;
    NVDRS_PROFILE profile = { 0 };
    NVDRS_APPLICATION app = { 0 };
    NVDRS_SETTING setting = { 0 };

    if(NVAPI_IS_ERROR(NvAPI_Initialize()) ||
        NVAPI_IS_ERROR(NvAPI_DRS_CreateSession(&hSession)) ||
        NVAPI_IS_ERROR(NvAPI_DRS_LoadSettings(hSession))) goto cleanup;

    profile.version = NVDRS_PROFILE_VER;
    wmemcpy_s(profile.profileName, NVAPI_UNICODE_STRING_MAX, L"DOOM64EX+", 10);
    app.version = NVDRS_APPLICATION_VER;

    status = NvAPI_DRS_FindProfileByName(hSession, profile.profileName, &hProfile);

	switch (status) {
	case NVAPI_OK:
		break;
	case NVAPI_PROFILE_NOT_FOUND:
		if (NVAPI_IS_ERROR(NvAPI_DRS_CreateProfile(hSession, &profile, &hProfile))) goto cleanup;
		break;
	default:
		NVAPI_IS_ERROR(status);
        goto cleanup;
	}

    if (!GetModuleFileNameW(NULL, app.appName, NVAPI_UNICODE_STRING_MAX)) {
        printf("GetModuleFileNameW error: %d\n", GetLastError());
        goto cleanup;
    }

    // try recreate app in case executable has moved to a new location
    // all executable share the same "DOOM64Ex+" profile
    // useful for Release, Debug not in the same location
    createAppStatus = NvAPI_DRS_CreateApplication(hSession, hProfile, &app);
    if (createAppStatus != NVAPI_OK && status == NVAPI_PROFILE_NOT_FOUND) {
        NVAPI_IS_ERROR(createAppStatus);
        goto cleanup;
    } // else app already exist, not an error

    setting.version = NVDRS_SETTING_VER;
    setting.settingId = OGL_CPL_PREFER_DXPRESENT_ID;
    setting.settingType = NVDRS_DWORD_TYPE;
    setting.u32CurrentValue = use ? OGL_CPL_PREFER_DXPRESENT_PREFER_ENABLED : OGL_CPL_PREFER_DXPRESENT_PREFER_DISABLED;

    if(NVAPI_IS_ERROR(NvAPI_DRS_SetSetting(hSession, hProfile, &setting))) goto cleanup;

    NVAPI_IS_ERROR(NvAPI_DRS_SaveSettings(hSession));

cleanup:
    if (hSession) {
        NVAPI_IS_ERROR(NvAPI_DRS_DestroySession(hSession));
    }
}


#endif

//
// I_InitScreen
//

void I_InitScreen(void) {
    unsigned int  flags = 0;
    char          title[256];
    const char* video_driver;
    int initial_w, initial_h;

    int native_w = 0, native_h = 0;

#ifdef ANDROID
    v_fullscreen.value = 1;
    const int screenWidth = __atomic_load_n(&g_screenWidth, __ATOMIC_RELAXED);
    const int screenHeight = __atomic_load_n(&g_screenHeight, __ATOMIC_RELAXED);
    if (screenWidth > 0 && screenHeight >0){
        native_w = screenWidth;
        native_h = screenHeight;
    } else{
        GetNativeDisplayPixels(&native_w, &native_h, window);
    }
#else
    GetNativeDisplayPixels(&native_w, &native_h, window);
#endif

    if ((int)v_fullscreen.value) {
        initial_w = native_w;
        initial_h = native_h;
    }
    else {
        initial_w = (int)(native_w * 0.8f);
        initial_h = (int)(native_h * 0.8f);
    }

    video_width = initial_w;
    video_height = initial_h;
    video_ratio = (float)video_width / (float)video_height;

    usingGL = false;

#ifndef ANDROID
    // GL context attributes
	video_driver = SDL_GetCurrentVideoDriver();
	if(!video_driver || !dstreq(video_driver, "wayland")) {
		// do not set these on Wayland as they do not work (bunch of missing extensions)
		// with at least Intel integrated UHD graphics
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
	}
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
#else
    const bool useGLES2_0 = __atomic_load_n(&g_useGLES2_0, __ATOMIC_RELAXED);
    SDL_Log(useGLES2_0 ? "Legacy OpenGL ES 2.0 is using for rendering" :
            "OpenGL ES 3.2 is using for rendering");
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, useGLES2_0 ? 2 : 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, useGLES2_0 ? 0 : 2);				
#endif

    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_RED_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_GREEN_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_BLUE_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_ALPHA_SIZE, 0);

    // GL context attributes (same as before)
    video_driver = SDL_GetCurrentVideoDriver();
#ifndef ANDROID
    if (!video_driver || !dstreq(video_driver, "wayland")) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
#endif
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;

#ifndef ANDROID
#ifdef HAS_FULLSCREEN_BORDERLESS
    flags |= (int)v_fullscreen.value ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_BORDERLESS;
#else
    flags |= SDL_WINDOW_FULLSCREEN;
    if ((int)v_fullscreen.value) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }
    else {
        flags |= SDL_WINDOW_RESIZABLE;
    }
#endif
#else
    flags |= SDL_WINDOW_FULLSCREEN;
#endif

#ifdef SDL_PLATFORM_WIN32
    setUseDXGISwapChainNVIDIA(flags & SDL_WINDOW_RESIZABLE);
#endif

    if (glContext) { SDL_GL_DestroyContext(glContext); glContext = NULL; }
    if (window) { SDL_DestroyWindow(window); window = NULL; }

    sprintf(title, "Doom64EX-Plus-Enhanced compiled on: %s", version_date);

#ifdef ANDROID
    window = SDL_CreateWindow(title, 0, 0, flags);
#else
    window = SDL_CreateWindow(title, initial_w, initial_h, flags);
#endif
    if (!window) {
        I_Error("I_InitScreen: Failed to create window");
        return;
    }

    if (!(flags & SDL_WINDOW_FULLSCREEN)) {
        SDL_SetWindowBordered(window, true);
    }

    if (flags & SDL_WINDOW_FULLSCREEN) {
        SDL_DisplayID displayid = SDL_GetDisplayForWindow(window);
        if (!displayid) displayid = SDL_GetPrimaryDisplay();

        const SDL_DisplayMode* desk = displayid ? SDL_GetDesktopDisplayMode(displayid) : NULL;
        SDL_DisplayMode disp_mode = { 0 };
        if (desk) {
            if (!SDL_GetClosestFullscreenDisplayMode(displayid, desk->w, desk->h, 0.0f, false, &disp_mode)) {
                disp_mode.displayID = displayid;
                disp_mode.w = native_w;
                disp_mode.h = native_h;
                disp_mode.refresh_rate = 0.0f;
            }
        }
        else {
            disp_mode.displayID = displayid;
            disp_mode.w = native_w;
            disp_mode.h = native_h;
            disp_mode.refresh_rate = 0.0f;
        }

        SDL_SetWindowFullscreenMode(window, &disp_mode);
        SDL_SetWindowFullscreen(window, true);
        SDL_SyncWindow(window);
    }

    I_SetMenuCursorMouseRect();

#ifdef SDL_PLATFORM_LINUX
    SDL_Environment* env = SDL_GetEnvironment();
    if (env) {
        SDL_SetEnvironmentVariable(env, "__GL_MaxFramesAllowed", "1", false);
    }
#endif

    glContext = SDL_GL_CreateContext(window);
    if (!glContext) {
        I_Error("I_InitScreen: Failed to create OpenGL context");
        return;
    }
    if (!SDL_GL_MakeCurrent(window, glContext)) {
        I_Error("I_InitScreen: Failed to make OpenGL context current");
        I_ShutdownVideo();
        return;
    }

#if ANDROID
    angle_blobcache_install("doom64_ex_plus_enhanced");
    if (!gladLoadGLES2Loader((GLADloadproc)SDL_GL_GetProcAddress)) {
        SDL_Log("I_InitScreen: failed to load OpenGL ES 2.0/3.0 entry points");
        I_ShutdownVideo();
        return;
    }
    gladWasLoaded = true;
    GL_PassTraceContextReady();	// (a trace that is on hooks glad's new entry points at once)
    /* The OpenGL ES 2.0 mode stays a strict OpenGL ES 2.0 renderer even when the
       driver hands out a newer context. */
    const int requiredGLESVersion = g_useGLES2_0 ? 2 : 3;
    if (GLVersion.major < requiredGLESVersion ||
        !GLAD_GL_ES_VERSION_2_0 ||
        (requiredGLESVersion >= 3 && !GLAD_GL_ES_VERSION_3_0)) {
        SDL_Log("I_InitScreen: requested GLES %d.0 but context reports GLES %d.%d",
                requiredGLESVersion, GLVersion.major, GLVersion.minor);
        I_ShutdownVideo();
        return;
    }
    if (!I_GLES_Initialize(requiredGLESVersion)) {
        SDL_Log("I_InitScreen: native GLES backend initialization failed");
        I_ShutdownVideo();
        return;
    }
#endif

    SDL_GetWindowSizeInPixels(window, &win_px_w, &win_px_h);
    GL_OnResize(win_px_w, win_px_h);
    SDL_DisplayID displayid = SDL_GetDisplayForWindow(window);
    if (displayid) {
        float f = SDL_GetDisplayContentScale(displayid);
        if (f != 0) display_scale = f;
    }

#ifdef ANDROID
    SDL_GL_SetSwapInterval(1);	// (Swappy's pacing, whatever vsync is set to: see v_vsync)
#else
    SDL_GL_SetSwapInterval((int)v_vsync.value);
#endif
    glViewport(0, 0, win_px_w, win_px_h);
    glScissor(0, 0, win_px_w, win_px_h);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    SDL_ShowWindow(window);
#ifdef ANDROID
    if (!SwappySwapBuffers()){
        SDL_GL_SwapWindow(window);
    }
#else
    SDL_GL_SwapWindow(window);
#endif
    SDL_HideCursor();
}

void RecalculateScreenResolution (int native_w, int native_h){
    if (!window || !gladWasLoaded) return;
#if ANDROID
    video_width = native_w;
    video_height = native_h;
#else
    if ((int)v_fullscreen.value) {
        SDL_DisplayID displayid = SDL_GetDisplayForWindow(window);
        if (!displayid) displayid = SDL_GetPrimaryDisplay();

        const SDL_DisplayMode* desk = displayid ? SDL_GetDesktopDisplayMode(displayid) : NULL;
        SDL_DisplayMode disp_mode = { 0 };

        if (desk) {
            if (!SDL_GetClosestFullscreenDisplayMode(displayid, desk->w, desk->h, 0.0f, false, &disp_mode)) {
                disp_mode.displayID = displayid;
                disp_mode.w = native_w;
                disp_mode.h = native_h;
                disp_mode.refresh_rate = 0.0f;
            }
        }
        else {
            disp_mode.displayID = displayid;
            disp_mode.w = native_w;
            disp_mode.h = native_h;
            disp_mode.refresh_rate = 0.0f;
        }

        SDL_SetWindowFullscreenMode(window, &disp_mode);
        SDL_SetWindowFullscreen(window, true);
        SDL_SyncWindow(window);

        video_width = native_w;
        video_height = native_h;

#ifdef SDL_PLATFORM_WIN32
        setUseDXGISwapChainNVIDIA(false);
#endif
    }
    else {
        SDL_SetWindowFullscreen(window, false);
        SDL_SetWindowBordered(window, true);

        int windowed_w = (int)(native_w * 0.8f);
        int windowed_h = (int)(native_h * 0.8f);

        SDL_SetWindowSize(window, windowed_w, windowed_h);
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

        video_width = windowed_w;
        video_height = windowed_h;

#ifdef SDL_PLATFORM_WIN32
        setUseDXGISwapChainNVIDIA(true);
#endif
    }
#endif
    video_ratio = (float)video_width / (float)video_height;

    SDL_GetWindowSizeInPixels(window, &win_px_w, &win_px_h);
    GL_OnResize(win_px_w, win_px_h);

    I_SetMenuCursorMouseRect();
}

void I_SetMenuCursorMouseRect() {
    if (!window) return;
    if (m_menumouse.value) {
        // confine mouse positions to 4/3 portion of the window, taking into account max menu cursor width on the right side
        // that's to prevent the cursor to disappear on the right side
        SDL_Rect rect = { 0, 0, (video_width * SCREENHEIGHT) / SCREENWIDTH - 96, video_height };
        SDL_SetWindowMouseRect(window, &rect);
    }
    else {
        SDL_SetWindowMouseRect(window, NULL);
    }
}

#ifdef ANDROID
extern void FMOD_PauseAll();
extern void FMOD_ResumeAll();

static bool AndroidLifeCycleEventFilter(void*, SDL_Event* event){
    switch (event->type)
    {
        // (SDL calls this on the java side's thread: only the sound is paused here, through FMOD, which is thread safe;
        // window_focused is the game's and follows the same events on the game's thread, see I_GetEvent)
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            FMOD_PauseAll();
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            FMOD_ResumeAll();
            break;
    }
    return true;
}
#endif

//
// I_ShutdownVideo
//

void I_ShutdownVideo(void) {
#ifdef ANDROID
    I_GLES_Shutdown();
    gladWasLoaded = false;
#endif
    if (glContext) {
        SDL_GL_DestroyContext(glContext);
        glContext = NULL;
    }

    if (window) {
        SDL_DestroyWindow(window);
        window = NULL;
    }

    SDL_Quit();
}

//
// I_InitVideo
//

void I_InitVideo(void) {

#ifdef SDL_PLATFORM_LINUX

	/*
	  On Wayland, this hint is needed for proper expected window size and scaling.
	  Without this hint, on a 4K display with 2x desktop scaling, reported fullscreen window size
	  would be 1920x1080 with SDL_GetDisplayContentScale() = 1 (instead of expected 3840x2160, SDL_GetDisplayContentScale() = 2
	  Must be done before SDL_Init()
	*/
	
	SDL_SetHintWithPriority(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY, "1", SDL_HINT_OVERRIDE);

#endif

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        I_Error("ERROR - Failed to initialize SDL");
        return;
    }
#ifdef ANDROID
    SDL_AddEventWatch(AndroidLifeCycleEventFilter, nullptr);
#endif
    I_StartTic();
    I_InitScreen();
}

//
// I_ToggleFullscreen
//

void I_ToggleFullscreen(void) {
#ifndef ANDROID
    if (!window) return;

    int native_w = 0, native_h = 0;
    GetNativeDisplayPixels(&native_w, &native_h, window);

    v_fullscreen.value = v_fullscreen.value ? 0 : 1;

    if ((int)v_fullscreen.value) {
        SDL_DisplayID displayid = SDL_GetDisplayForWindow(window);
        if (!displayid) displayid = SDL_GetPrimaryDisplay();

        const SDL_DisplayMode* desk = displayid ? SDL_GetDesktopDisplayMode(displayid) : NULL;
        SDL_DisplayMode disp_mode = { 0 };

        if (desk) {
            if (!SDL_GetClosestFullscreenDisplayMode(displayid, desk->w, desk->h, 0.0f, false, &disp_mode)) {
                disp_mode.displayID = displayid;
                disp_mode.w = native_w;
                disp_mode.h = native_h;
                disp_mode.refresh_rate = 0.0f;
            }
        }
        else {
            disp_mode.displayID = displayid;
            disp_mode.w = native_w;
            disp_mode.h = native_h;
            disp_mode.refresh_rate = 0.0f;
        }

        SDL_SetWindowFullscreenMode(window, &disp_mode);
        SDL_SetWindowFullscreen(window, true);
        SDL_SyncWindow(window);

        video_width = native_w;
        video_height = native_h;

#ifdef SDL_PLATFORM_WIN32
        setUseDXGISwapChainNVIDIA(false);
#endif
    }
    else {
        SDL_SetWindowFullscreen(window, false);
        SDL_SetWindowBordered(window, true);

        int windowed_w = (int)(native_w * 0.8f);
        int windowed_h = (int)(native_h * 0.8f);

        SDL_SetWindowSize(window, windowed_w, windowed_h);
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

        video_width = windowed_w;
        video_height = windowed_h;

#ifdef SDL_PLATFORM_WIN32
        setUseDXGISwapChainNVIDIA(true);
#endif
    }

    video_ratio = (float)video_width / (float)video_height;

    SDL_GetWindowSizeInPixels(window, &win_px_w, &win_px_h);
    GL_OnResize(win_px_w, win_px_h);

    I_SetMenuCursorMouseRect();
#endif
}

//
// V_RegisterCvars
//


void V_RegisterCvars(void) {
    CON_CvarRegister(&r_trishader);
    CON_CvarRegister(&v_checkratio);
    CON_CvarRegister(&v_vsync);
    CON_CvarRegister(&v_maxfps);
    CON_CvarRegister(&v_showfps);
    CON_CvarRegister(&v_fullscreen);
}


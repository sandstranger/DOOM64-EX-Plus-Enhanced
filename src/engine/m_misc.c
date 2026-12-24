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
// DESCRIPTION:
//      Main loop menu stuff.
//      Default Config File.
//        Executable arguments
//        BBox stuff
//
//-----------------------------------------------------------------------------

#include <stdbool.h>
#include <limits.h>
#include <stdlib.h>
#include <errno.h>
#include <SDL3/SDL_platform_defines.h>
#include <SDL3/SDL_stdinc.h>
#include <fcntl.h>

// for mkdir/_mkdir
#ifdef SDL_PLATFORM_WIN32
#include <direct.h> 
#else 
#include <sys/stat.h>
#endif

#include "m_misc.h"
#include "doomstat.h"
#include "z_zone.h"
#include "i_png.h"
#include "i_system.h"
#include "p_saveg.h"
#include "g_actions.h"
#include "g_settings.h"
#include "gl_main.h"
#include "doomdef.h"
#include "i_system_io.h"


int      myargc;
char**   myargv;

//
// M_CheckParm
// Checks for the given parameter
// in the program's command line arguments.
// Returns the argument number (1 to argc-1)
// or 0 if not present

int M_CheckParm(const char* check) {
	int        i;

	for (i = 1; i < myargc; i++) {
		if (!dstricmp(check, myargv[i])) { //strcasecmp
			return i;
		}
	}

	return 0;
}

// NULL-safe
char* M_StringDuplicate(char* s)
{
	if (!s) return NULL;
#ifdef _MSC_VER
	return _strdup(s);
#else
	// don't use strdup because it requires > C 2011
	// don't use SDL_strdup() because it must be free'd with SDL_Free() (not interchangeable with free()), which is confusing

	size_t len = strlen(s) + 1; // include terminal NULL
	char* dup = malloc(len);
	memcpy(dup, s, len); 
	return dup;
#endif
}

//
// M_ClearBox
//

void M_ClearBox(fixed_t* box) {
	box[BOXTOP] = box[BOXRIGHT] = INT_MIN;
	box[BOXBOTTOM] = box[BOXLEFT] = INT_MAX;
}

//
// M_AddToBox
//

void M_AddToBox(fixed_t* box, fixed_t x, fixed_t y) {
	if (x < box[BOXLEFT]) {
		box[BOXLEFT] = x;
	}
	else if (x > box[BOXRIGHT]) {
		box[BOXRIGHT] = x;
	}
	if (y < box[BOXBOTTOM]) {
		box[BOXBOTTOM] = y;
	}
	else if (y > box[BOXTOP]) {
		box[BOXTOP] = y;
	}
}

//
// M_WriteFile
//

boolean M_WriteFile(char* filepath, void* source, int length) {
	FILE* fp;
	boolean result;

	if (!(fp = fopen(filepath, "wb"))) {
		return 0;
	}

	I_BeginRead();
	result = (fwrite(source, 1, length, fp) == length);
	fclose(fp);

	if (!result) {
		M_RemoveFile(filepath);
	}

	return result;
}

//
// M_WriteTextFile
//

boolean M_WriteTextFile(char* filepath, char* source, int length) {
	int handle;
	int count;
	handle = open(filepath, O_WRONLY | O_CREAT | O_TRUNC, 0666);

	if (handle == -1) {
		return false;
	}
	count = write(handle, source, length);
	close(handle);

	if (count < length) {
		return false;
	}

	return true;
}

//
// M_ReadFile
//


int M_ReadFileEx(char* filepath, byte** buffer, boolean use_malloc) {
	FILE* fp;
	int length = M_FileLengthFromPath(filepath);

	*buffer = NULL;

	if (length == -1) return -1;

	fp = fopen(filepath, "rb");
	if (!fp) return -1;

	*buffer = use_malloc ? malloc(length) : Z_Malloc(length, PU_STATIC, 0);
	if (*buffer) {

		I_BeginRead();

		if (fread(*buffer, 1, length, fp) != length) {
			length = -1;

			if (use_malloc) {
				free(*buffer);
			}
			else {
				Z_Free(*buffer);
			}
			*buffer = NULL;
		}
	}
	else {
		length = -1;
	}

	fclose(fp);

	return length;
}

// move filename in src_dirpath to dst_dirpath
// return false if file already exists or other error, true on success
boolean M_MoveFile(char* filename, char* src_dirpath, char* dst_dirpath) {

	filepath_t src_filepath, dst_filepath;
	byte* data;
	int data_len;
	boolean ret;

	SDL_snprintf(dst_filepath, MAX_PATH, "%s%s", dst_dirpath, filename);

	if (M_FileExists(dst_filepath)) {
		return false;
	}

	SDL_snprintf(src_filepath, MAX_PATH, "%s%s", src_dirpath, filename);

	if ((data_len = M_ReadFileEx(src_filepath, &data, true)) == -1) {
		return false;
	}
	
	if ((ret = M_WriteFile(dst_filepath, data, data_len))) {
		M_RemoveFile(src_filepath);
	}

	free(data);

	return ret;

}


int M_ReadFile(char* name, byte** buffer) {
	return M_ReadFileEx(name, buffer, false);
}

long M_FileLengthFromPath(char* filepath) {
	struct stat st;
	return stat(filepath, &st) == 0 ? st.st_size : -1;
}

//
// M_FileLength
//

boolean M_RemoveFile(char* filepath) {
	return remove(filepath) == 0;
}

long M_FileLength(FILE* handle) {
	long savedpos;
	long length;

	// save the current position in the file
	savedpos = ftell(handle);

	// jump to the end and find the length
	fseek(handle, 0, SEEK_END);
	length = ftell(handle);

	// go back to the old location
	fseek(handle, savedpos, SEEK_SET);

	return length;
}


boolean M_CreateDir(char* dirpath) {
	int ret;
#ifdef SDL_PLATFORM_WIN32
	ret = _mkdir(dirpath);
#else 
	ret = mkdir(dirpath, S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
#endif
	return !ret;
}

// return true if path is non-NULL and a regular file that exists
boolean M_FileExists(const char* path)
{
	struct stat st;
	return path && !stat(path, &st) && S_ISREG(st.st_mode);
}


// return true if path is non-NULL and a directory that exists
boolean M_DirExists(const char* path)
{
	struct stat st;
	return path && !stat(path, &st) && S_ISDIR(st.st_mode);
}

// Returns full path to filename if filename (as a file or dir) exists within dir
// Returns NULL if dirpath is NULL or empty string
// Must be freed by caller
char* M_FileOrDirExistsInDirectory(char* dirpath, char* filename, boolean log) {

	filepath_t path;

	if (!dstrisempty(dirpath)) {
		// not strictly necessary but avoid funky looking paths in the console
		char last_char = dirpath[dstrlen(dirpath) - 1];
		char* separator = last_char == '/' || last_char == '\\' ? "" : "/";

		SDL_snprintf(path, MAX_PATH, "%s%s%s", dirpath, separator, filename);
		if (M_FileExists(path) || M_DirExists(path)) {
			if (log) {
				I_Printf("Found %s\n", path);
			}
			return M_StringDuplicate(path);
		}
	}

	return NULL;
}


//
// M_SaveDefaults
//

void M_SaveDefaults(void) {
	FILE* fh;

	fh = fopen(G_GetConfigFileName(), "wt");
	if (fh) {
        G_OutputBindings(fh);
		fclose(fh);
	}
}

//
// M_LoadDefaults
//

void M_LoadDefaults(void) {
	G_LoadSettings();
}

//
// M_ScreenShot
//

#

static void M_WriteScreenShot(byte* buff, int width, int height) {
	filepath_t name;
	byte* png;
	int size = 0;

	for (int i = 0; ; i++) {
		if (i == 1000) {
			Z_Free(buff);
			return;
		}
		SDL_snprintf(name, MAX_PATH, "%ssshot%03d.png", I_GetUserDir(), i);
		if (!M_FileExists(name)) break;
	}

	png = I_PNGCreate(width, height, buff, &size); // buff is freed by I_PNGCreate

	if (png && M_WriteFile(name, png, size)) {
		I_Printf("Saved screenshot: %s\n", name);
		players[consoleplayer].message = "Saved screenshot";
	} else {
		players[consoleplayer].message = "Failed to create screenshot";
	}

	Z_Free(png);
	
}

#ifdef ANDROID
// The native renderer reads the screen at the end of a frame (M_ThumbnailFrameEnd polls): a screenshot is called
// between frames, where the window, past its swap, holds nothing defined on a tile-based GPU. One read at a time:
// a save thumbnail's goes first, the screenshot asks again after it.
static enum { SHOT_NONE, SHOT_WANTED, SHOT_READING } screenshot_state = SHOT_NONE;
static boolean thumbnail_this_frame;
static boolean thumbnail_pending;

void M_ScreenShot(void) {
	if (screenshot_state == SHOT_NONE) {
		screenshot_state = SHOT_WANTED;
	}
}

static void M_PollScreenShot(void) {
	if (thumbnail_this_frame || thumbnail_pending) {
		if (screenshot_state == SHOT_READING) {
			screenshot_state = SHOT_WANTED;	// (the thumbnail's read took its place)
		}
		return;
	}
	if (screenshot_state == SHOT_WANTED) {
		GL_RequestThumbnail();		// (the next frame that draws, read at its end)
		screenshot_state = SHOT_READING;
	}
	else if (screenshot_state == SHOT_READING) {
		int width = 0, height = 0;
		byte* buff = GL_TakeScreenRead(false, &width, &height);

		if (buff) {
			screenshot_state = SHOT_NONE;
			M_WriteScreenShot(buff, width, height);
		}
	}
}
#else
void M_ScreenShot(void) {
	M_WriteScreenShot(GL_GetScreenBuffer(0, 0, video_width, video_height), video_width, video_height);
}
#endif

//
// M_CaptureThumbnail
// The view as the frame being drawn has it, before the menus and console go over it (the frame loop calls this
// between them): the next save's thumbnail. Saving itself happens between frames, after the swap, where reading
// the screen back gets nothing worth having (and gluScaleImage, which scaled it, went with GLU: the thumbnails were
// left all zeroes).
//

static byte thumbnail_capture[SAVEGAMETBSIZE];
static boolean thumbnail_captured = false;

#ifdef ANDROID
// The native renderer reads the screen back only at the end of a frame (a read in the middle of one would split its
// render pass and load the screen again for the menus): the frame that captures leaves the menus and the console out
// (M_ThumbnailCapturing, one frame later on screen) and the picture is taken once the GPU is done with it
static boolean thumbnail_this_frame = false;   // this frame is the thumbnail
static boolean thumbnail_pending = false;      // read, not taken yet (both declared with M_ScreenShot)

boolean M_ThumbnailCapturing(void) {
	return thumbnail_this_frame;
}

void M_ThumbnailFrameEnd(void) {
	if (thumbnail_this_frame) {
		thumbnail_this_frame = false;
		thumbnail_pending = true;
	}
	M_PollScreenShot();
}

static void M_TakeThumbnail(boolean wait) {
	if (!thumbnail_pending) {
		return;
	}
	if (GL_TakeThumbnail(thumbnail_capture, SAVEGAMETBTEXSIZE, wait)) {
		thumbnail_pending = false;
		thumbnail_captured = true;
	}
	else if (!GL_ThumbnailPending()) {
		thumbnail_pending = false;	// (the read failed: no picture, and nobody waits for one)
	}
}

void M_PollThumbnail(void) {
	M_TakeThumbnail(false);
}

boolean M_ThumbnailReading(void) {
	return thumbnail_this_frame || thumbnail_pending;
}
#endif

void M_CaptureThumbnail(void) {
#ifdef ANDROID
	GL_RequestThumbnail();
	thumbnail_this_frame = true;
#else
	if (GL_GetThumbnail(thumbnail_capture, SAVEGAMETBTEXSIZE)) {
		thumbnail_captured = true;
	}
#endif
}

//
// M_CacheThumbNail
// Thumbnails are assumed they are
// uncompressed 128x128 RGB textures
//

int M_CacheThumbNail(byte** data) {
	byte* tbn;

	tbn = Z_Calloc(SAVEGAMETBSIZE, PU_STATIC, 0);
#ifdef ANDROID
	// (a save in the very frames after the capture takes the picture now; the menu's saves come long after
	// it and the quick save comes back for it, M_ThumbnailFrame: both find it taken)
	M_TakeThumbnail(true);
#endif
	if (thumbnail_captured) {
		SDL_memcpy(tbn, thumbnail_capture, SAVEGAMETBSIZE);
	}

	*data = tbn;
	return SAVEGAMETBSIZE;
}


unsigned int M_StringHash(char* str) {
	unsigned int hash = 1315423911;

	for ( ; *str != '\0'; str++) {
		hash ^= ((hash << 5) + SDL_toupper((int)*str) + (hash >> 2));
	}

	return hash;
}

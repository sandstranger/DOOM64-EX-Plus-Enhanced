// Emacs style mode select   -*- C -*-
//-----------------------------------------------------------------------------
//
// DESCRIPTION:
//      The pass tracer of the native OpenGL ES renderer (gl_passtrace.cpp)
//
// passtrace N (Android and the Linux stand, OpenGL ES): the render passes a tile based GPU runs for a frame's GL
// calls, on the phone and with any driver, and the uploads of the frame.
//
// While it is on, glad's entry points are the tracer's, which counts what each pass loads into the tiles and stores
// from them: a pass begins with the first draw or clear after a framebuffer is bound; an attachment its framebuffer
// does not clear (whole, before any draw) and that was not invalidated since its last pass is loaded; the pass ends
// at the next bind of another framebuffer, a blit, a copy, a read back, a flush or the swap. That is what a tiler's
// driver has to do for those calls (the counting of the other engines' tracers and of the desktop stands'); a
// driver may do worse, never better. It also counts the uploads (buffer data, sub data, maps, unmaps, explicit
// flushes, fence waits that waited and the waits with the flush bit, buffer copies, texture images, storage,
// mipmaps: calls and MB, with their call sites) and the draw calls, and how many of them follow a draw with the
// same state. Under ANGLE the report also has ANGLE's own counters of the frame (GL_AMD_performance_monitor: its
// render passes, attachment loads and stores, unresolves of its emulated multisampled render-to-texture).
//
// Every N frames lines in the log: the passes and loads of a frame (lowest..highest over the N frames), the MB
// loaded, stored and copied, the draw calls, a line of the uploads and one of their busiest call sites, then the
// passes of the frame with the most loads when there were any, else of the frame with the most passes when the
// frames differ, or of a frame when its passes changed since the last report. 0: glad's pointers are the renderer's
// own again, nothing is counted.
//
// passtrace_angle 1 (ANGLE): its counters are read around every traced call, and the listing of a frame says
// where ANGLE began a render pass or loaded an attachment ("in" the call, or "before" it). Slow.
//
// anglecounters N (ANGLE): every N frames each of ANGLE's counters, its mean a frame over the N frames and its
// value now. Without passtrace too.
//
// The settings: the environment (D64_PASSTRACE, D64_PASSTRACE_ANGLE, D64_ANGLECOUNTERS) at the start, then the
// console commands "passtrace N", "passtrace_angle 0|1" and "anglecounters N" (no value: the setting is shown).
//
//-----------------------------------------------------------------------------

#ifndef __GL_PASSTRACE_H__
#define __GL_PASSTRACE_H__

#ifdef __cplusplus
extern "C" {
#endif

// A new context, its entry points just loaded by glad: the hooks of a trace that is on go in at once.
void GL_PassTraceContextReady(void);

// Right before each swap: the frame's last pass ends, every N frames the report; the hooks go in and out with the
// settings between frames.
void GL_PassTraceEndFrame(void);

// The console's "passtrace", "passtrace_angle" and "anglecounters" with their value (NULL or "": shown).
void GL_PassTraceCommand(const char* name, const char* value);

// passtrace's N (0: off): the renderer's own counters report at the same pace (dgl_gles.c)
int GL_PassTraceFrames(void);

#ifdef __cplusplus
}
#endif

#endif

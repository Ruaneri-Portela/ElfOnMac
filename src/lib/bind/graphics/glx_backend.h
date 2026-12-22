#ifndef EOM_GLX_BACKEND_H
#define EOM_GLX_BACKEND_H

#include <X11/Xlib.h>
#include <stdint.h>

/* Native GLX backend on the stock XQuartz server.
 *
 * The ElfOnMac GL bridge normally renders into an offscreen CGL FBO and
 * presents by reading the pixels back to the CPU. GLX on XQuartz is a
 * hardware-accelerated direct context whose swap presents the drawable
 * without any ElfOnMac readback. AppleGL and OpenGL.framework do not share
 * dispatch for a GLX context (verified: framework entry points do not
 * render into a GLX drawable), so while this backend is current every GL
 * entry point must be resolved from the GLX library. opengl.c does that
 * through gl_dispatch_aliases.h; this module owns the library handle,
 * contexts and drawables.
 *
 * The XQuartz installation is never modified: only the client library is
 * used, exactly like any other X11 application.
 *
 * Environment:
 *   EOM_GLX_NATIVE=1|0   force/disable (unset = auto)
 *   EOM_GLX_LIBRARY     explicit libGL path
 */

enum { EOM_GLX_AUTO = 0, EOM_GLX_OFF = 1, EOM_GLX_ON = 2 };

/* Loads the XQuartz GLX library and checks the server extension. Returns 0
 * when GLX is unavailable. Never touches the server configuration. */
int eom_glx_init(Display *dpy);

/* Creates (or reuses) a context for the drawable and makes it current on the
 * calling thread. core_request selects an OpenGL 3.2+/4.1 core profile.
 * Returns 1 on success; on failure the previous context is left current and
 * a reason is available through eom_glx_last_error(). */
int eom_glx_make_current(Display *dpy, Window win, int core_request);

/* Same, with the visual id the guest shim selected. Used when the guest's
 * window creation has not reached the server yet. */
int eom_glx_make_current_visual(Display *dpy, Window win, int core_request,
                               unsigned long visual_hint);

/* Releases the calling thread's current context (keeps it alive for reuse). */
void eom_glx_release_current(void);

/* Swaps the drawable of the calling thread's current context. Returns 1 when
 * a GLX swap was issued. */
int eom_glx_swap(void);

/* Applies the swap interval to the current GLX drawable through
 * GLX_EXT_swap_control, GLX_MESA_swap_control or GLX_SGI_swap_control.
 * Without a current context the value is kept for the next one.
 * Returns 1 when the backend applied it. */
int eom_glx_swap_interval(int interval);

/* 1 when the calling thread has a native GLX context current. */
int eom_glx_is_current(void);

/* Number of GLX swaps issued since process start. The regression pairs it
 * with the WindowServer capture to separate "the client swapped" from "the
 * server displayed it". */
uint64_t eom_glx_swap_count(void);

/* Resolves a GL or GLX entry point from the GLX library. Returns NULL when
 * the library is not loaded or the name is unknown. */
void *eom_glx_resolve(const char *name);

/* Renderer/version strings of the current GLX context (may be NULL). */
const char *eom_glx_renderer(void);
const char *eom_glx_version(void);

/* Human-readable reason for the last make-current failure. */
const char *eom_glx_last_error(void);

/* The dedicated GLX connection (opened with the XQuartz libX11). Drawables
 * passed to the backend must belong to this Xlib image. Exposed for tests
 * and for callers that own their window creation. */
Display *eom_glx_display(void);

/* Creates/destroys a plain X11 window on the GLX connection (same Xlib image
 * as the context). For tests and callers that own their window creation. */
Window eom_glx_create_window(unsigned width, unsigned height);
void eom_glx_destroy_window(Window win);

/* Destroys every cached context. Call after the display is closed or at
 * process shutdown; contexts still current are released first. */
void eom_glx_shutdown(void);

#endif

#!/usr/bin/env python3
"""Guest-side EGL window-surface semantics probe (runs *inside* ElfOnMac).

    ./build/eom --root assets/eom-alpine --x11 --gpu \
        --bind tests:/mnt/eom-tests /usr/bin/python3 \
        /mnt/eom-tests/egl_glx_semantics_guest.py

Run it once with the default CGL/FBO backend and once with
EOM_PRESENT=glx to compare the EGL semantics on both backends:

- egQuerySurface(EGL_WIDTH/HEIGHT) before and after an X11 resize;
- eglSwapInterval acceptance and the GLX swap-control extensions;
- EGL_SWAP_BEHAVIOR query/attribute and EGL_BUFFER_AGE_KHR when advertised;
- context sharing (handles returned by eglCreateContext with a share list).

Exits 77 without an X display. Prints every measured value; the requested
window size after the resize is the only hard assertion. The optional
argument names the expected backend because the guest environment is isolated.
"""
import ctypes
import sys
import time

WIDTH, HEIGHT = 200, 150
NEW_WIDTH, NEW_HEIGHT = 260, 190
EGL_NONE = 0x3038
EGL_WINDOW_BIT = 0x4
EGL_OPENGL_ES2_BIT = 0x4
EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE = 0x3024, 0x3023, 0x3022
EGL_SURFACE_TYPE, EGL_RENDERABLE_TYPE = 0x3033, 0x3040
EGL_WIDTH, EGL_HEIGHT = 0x3057, 0x3056
EGL_SWAP_BEHAVIOR = 0x3093
EGL_BUFFER_PRESERVED, EGL_BUFFER_DESTROYED = 0x3094, 0x3095
EGL_BUFFER_AGE_KHR = 0x3134
EGL_CONTEXT_CLIENT_VERSION = 0x3098

failures = 0


def check(what, ok):
    global failures
    print("[EGL-SEM] %-56s %s" % (what, "PASS" if ok else "FAIL"))
    if not ok:
        failures += 1


def note(what, value):
    print("[EGL-SEM] %-56s %s" % (what, value))


def main():
    backend = sys.argv[1] if len(sys.argv) > 1 else "cgl"
    if backend not in ("cgl", "glx"):
        print("[EGL-SEM] expected backend must be 'cgl' or 'glx'")
        return 2

    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    dpy = x11.XOpenDisplay(None)
    if not dpy:
        print("[EGL-SEM] SKIP: no X display")
        return 77
    x11.XDefaultScreen.restype = ctypes.c_int
    x11.XDefaultScreen.argtypes = [ctypes.c_void_p]
    screen = x11.XDefaultScreen(dpy)
    x11.XRootWindow.restype = ctypes.c_ulong
    x11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
    x11.XCreateSimpleWindow.restype = ctypes.c_ulong
    x11.XCreateSimpleWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                                       ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
                                       ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong]
    win = x11.XCreateSimpleWindow(dpy, x11.XRootWindow(dpy, screen), 40, 40, WIDTH, HEIGHT,
                                 0, 0, 0)
    x11.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    x11.XMapWindow(dpy, win)
    x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
    x11.XSync(dpy, 0)
    time.sleep(0.2)
    check("X11 window created", win != 0)

    egl = ctypes.CDLL("libEGL.so.1")
    egl.eglGetDisplay.restype = ctypes.c_void_p
    egl.eglGetDisplay.argtypes = [ctypes.c_void_p]
    egl.eglInitialize.restype = ctypes.c_uint
    egl.eglInitialize.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                 ctypes.POINTER(ctypes.c_int)]
    egl.eglChooseConfig.restype = ctypes.c_uint
    egl.eglChooseConfig.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                   ctypes.POINTER(ctypes.c_void_p), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int)]
    egl.eglCreateWindowSurface.restype = ctypes.c_void_p
    egl.eglCreateWindowSurface.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong,
                                          ctypes.POINTER(ctypes.c_int)]
    egl.eglCreateContext.restype = ctypes.c_void_p
    egl.eglCreateContext.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                    ctypes.POINTER(ctypes.c_int)]
    egl.eglMakeCurrent.restype = ctypes.c_uint
    egl.eglMakeCurrent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]
    egl.eglQuerySurface.restype = ctypes.c_uint
    egl.eglQuerySurface.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int)]
    egl.eglSwapInterval.restype = ctypes.c_uint
    egl.eglSwapInterval.argtypes = [ctypes.c_void_p, ctypes.c_int]
    egl.eglSurfaceAttrib.restype = ctypes.c_uint
    egl.eglSurfaceAttrib.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
                                    ctypes.c_int]
    egl.eglQueryString.restype = ctypes.c_char_p
    egl.eglQueryString.argtypes = [ctypes.c_void_p, ctypes.c_int]

    display = egl.eglGetDisplay(dpy)
    major, minor = ctypes.c_int(), ctypes.c_int()
    ok = display and egl.eglInitialize(display, ctypes.byref(major), ctypes.byref(minor))
    check("eglInitialize (%d.%d)" % (major.value, minor.value), bool(ok))
    if not ok:
        return 1
    attrs = (ctypes.c_int * 11)(EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                               EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                               EGL_BLUE_SIZE, 8, EGL_NONE)
    config = ctypes.c_void_p()
    count = ctypes.c_int()
    ok = egl.eglChooseConfig(display, attrs, ctypes.byref(config), 1, ctypes.byref(count))
    check("eglChooseConfig", bool(ok) and count.value > 0)
    if not ok or not count.value:
        return 1
    surface = egl.eglCreateWindowSurface(display, config, win, None)
    check("eglCreateWindowSurface", bool(surface))
    ctx_attrs = (ctypes.c_int * 3)(EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE)
    context = egl.eglCreateContext(display, config, None, ctx_attrs)
    check("eglCreateContext(ES2)", bool(context))
    ok = context and egl.eglMakeCurrent(display, surface, surface, context)
    check("eglMakeCurrent(window)", bool(ok))
    if not ok:
        return 1

    def query(attr):
        value = ctypes.c_int(-1)
        good = egl.eglQuerySurface(display, surface, attr, ctypes.byref(value))
        return (bool(good), value.value)

    # ---- A. surface geometry, before and after an X11 resize ----
    good, w = query(EGL_WIDTH)
    _, h = query(EGL_HEIGHT)
    note("EGL_WIDTH/HEIGHT before resize", "%d x %d (window %d x %d)" % (w, h, WIDTH, HEIGHT))
    check("geometry matches the mapped window before resize", good and (w, h) == (WIDTH, HEIGHT))
    x11.XResizeWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_uint,
                                  ctypes.c_uint]
    x11.XResizeWindow(dpy, win, NEW_WIDTH, NEW_HEIGHT)
    x11.XSync(dpy, 0)
    time.sleep(0.2)
    good, w2 = query(EGL_WIDTH)
    _, h2 = query(EGL_HEIGHT)
    note("EGL_WIDTH/HEIGHT after resize", "%d x %d (window %d x %d)" % (w2, h2, NEW_WIDTH,
                                                                      NEW_HEIGHT))
    check("geometry follows the X11 resize",
          good and (w2, h2) == (NEW_WIDTH, NEW_HEIGHT))

    # ---- B. swap interval ----
    extensions = (egl.eglQueryString(display, 0x3055) or b"").decode("latin-1")
    note("EGL_KHR_buffer_age advertised", str("EGL_KHR_buffer_age" in extensions))
    note("EGL_EXT_buffer_age advertised", str("EGL_EXT_buffer_age" in extensions))
    note("eglSwapInterval(1)", str(egl.eglSwapInterval(display, 1)))
    note("eglSwapInterval(0)", str(egl.eglSwapInterval(display, 0)))
    egl.eglSwapBuffers.restype = ctypes.c_uint
    egl.eglSwapBuffers.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

    def swap_median(interval, frames=30):
        egl.eglSwapInterval(display, interval)
        for _ in range(3):
            egl.eglSwapBuffers(display, surface)
        samples = []
        for _ in range(frames):
            t = time.monotonic()
            egl.eglSwapBuffers(display, surface)
            samples.append(time.monotonic() - t)
        samples.sort()
        return samples[len(samples) // 2]

    pace0 = swap_median(0)
    pace1 = swap_median(1)
    note("swap median ms interval=0", "%.3f" % (pace0 * 1000))
    note("swap median ms interval=1", "%.3f" % (pace1 * 1000))
    if backend == "glx":
        # GLX swap control is applied to the overlay drawable; the CGL present
        # path never waits for vsync, so the assertion only makes sense here.
        check("interval 1 paces swaps on GLX", pace1 > pace0 * 1.2)
    else:
        note("interval pacing on the CGL path", "no vsync wait (pixel present)")

    # ---- buffer age of the presented back buffer ----
    egl.eglSwapInterval(display, 0)
    egl.eglSwapBuffers(display, surface)
    good, age = query(EGL_BUFFER_AGE_KHR)
    note("EGL_BUFFER_AGE_KHR after a swap", "ok=%d value=%d" % (good, age))
    if backend == "glx":
        check("GLX back buffer age is undefined (0)", good and age == 0)
    else:
        check("CGL back buffer age is 1 after a present", good and age == 1)
        # A resize reallocates the FBO: the age must drop to 0 and only the
        # next present makes the new buffer reusable again.
        x11.XResizeWindow(dpy, win, NEW_WIDTH + 20, NEW_HEIGHT + 20)
        x11.XSync(dpy, 0)
        time.sleep(0.2)
        egl.eglSwapBuffers(display, surface)
        _, age_resized = query(EGL_BUFFER_AGE_KHR)
        egl.eglSwapBuffers(display, surface)
        _, age_next = query(EGL_BUFFER_AGE_KHR)
        note("age after a resizing swap / next swap", "%d / %d" % (age_resized, age_next))
        check("resize invalidates the buffer age", age_resized == 0 and age_next == 1)

    # ---- C. swap behaviour ----
    good, behavior = query(EGL_SWAP_BEHAVIOR)
    note("EGL_SWAP_BEHAVIOR query", "ok=%d value=%#x" % (good, behavior))
    check("EGL_SWAP_BEHAVIOR is a valid value",
          good and behavior in (EGL_BUFFER_PRESERVED, EGL_BUFFER_DESTROYED))
    note("set EGL_SWAP_BEHAVIOR=PRESERVED",
         str(egl.eglSurfaceAttrib(display, surface, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED)))
    good, behavior2 = query(EGL_SWAP_BEHAVIOR)
    note("EGL_SWAP_BEHAVIOR after set", "ok=%d value=%#x" % (good, behavior2))
    check("a refused preserve does not pretend to be preserved",
          not good or behavior2 != EGL_BUFFER_PRESERVED)

    # ---- D. context sharing ----
    context2 = egl.eglCreateContext(display, config, context, ctx_attrs)
    note("eglCreateContext(share=ctx1) handle", hex(context2 or 0))
    note("ctx1 handle", hex(context or 0))
    check("second context created", bool(context2))
    ok = egl.eglMakeCurrent(display, surface, surface, context2)
    check("second context made current", bool(ok))
    context3 = egl.eglCreateContext(display, config, None, ctx_attrs)
    note("eglCreateContext(share=None) handle", hex(context3 or 0))
    note("distinct handles per share group", str(context3 != context))

    # Real share-group semantics: an object made in ctx1 must be visible in
    # the sharing ctx2 and invisible in the independent ctx3.
    gles = ctypes.CDLL("libGLESv2.so.2")
    gles.glCreateShader.restype = ctypes.c_uint
    gles.glCreateShader.argtypes = [ctypes.c_uint]
    gles.glIsShader.restype = ctypes.c_ubyte
    gles.glIsShader.argtypes = [ctypes.c_uint]
    egl.eglMakeCurrent(display, surface, surface, context)
    shader = gles.glCreateShader(0x8B31)  # GL_VERTEX_SHADER
    check("shader created in ctx1", shader != 0)
    egl.eglMakeCurrent(display, surface, surface, context2)
    check("ctx2 (share=ctx1) sees the shader", gles.glIsShader(shader) == 1)
    egl.eglMakeCurrent(display, surface, surface, context3)
    check("ctx3 (share=None) is isolated", gles.glIsShader(shader) == 0)
    egl.eglMakeCurrent(display, surface, surface, context)
    check("ctx1 still owns its shader", gles.glIsShader(shader) == 1)

    print("[EGL-SEM] %s (%d failures)" % ("PASS" if not failures else "FAIL", failures))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())

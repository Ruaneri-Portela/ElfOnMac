#!/usr/bin/env python3
"""Guest-side EGL pbuffer probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --x11 --gpu \
        --bind tests:/mnt/eom-tests /usr/bin/python3 \
        /mnt/eom-tests/egl_pbuffer_guest.py

Makes an EGL pbuffer surface current. Pbuffer handles are EGL sentinels, not
X11 window ids: the driver must render offscreen and must never query them
with XGetWindowAttributes (VLC's OpenGL probe used to abort with BadWindow).
The probe clears the pbuffer, reads the pixel back and swaps (a no-op).
Exit code 0 means every check passed, 77 means no X display.
"""
import ctypes
import sys

EGL_NONE = 0x3038
EGL_WIDTH = 0x3057
EGL_HEIGHT = 0x3056

GL_COLOR_BUFFER_BIT = 0x4000
GL_RGBA = 0x1908
GL_UNSIGNED_BYTE = 0x1401

failures = 0


def check(what, ok):
    global failures
    print("[EGL-PBUF] %-46s %s" % (what, "PASS" if ok else "FAIL"))
    if not ok:
        failures += 1


def main():
    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    xdpy = x11.XOpenDisplay(None)
    if not xdpy:
        print("[EGL-PBUF] SKIP: no X display")
        return 77
    check("XOpenDisplay", True)

    egl = ctypes.CDLL("libEGL.so.1")
    egl.eglGetDisplay.restype = ctypes.c_void_p
    egl.eglGetDisplay.argtypes = [ctypes.c_void_p]
    edpy = egl.eglGetDisplay(xdpy)
    check("eglGetDisplay", bool(edpy))
    if not edpy:
        return 1
    egl.eglInitialize.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                 ctypes.POINTER(ctypes.c_int)]
    major, minor = ctypes.c_int(), ctypes.c_int()
    check("eglInitialize", egl.eglInitialize(edpy, ctypes.byref(major),
                                             ctypes.byref(minor)) == 1)
    egl.eglChooseConfig.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                   ctypes.POINTER(ctypes.c_void_p), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int)]
    cfg = ctypes.c_void_p()
    count = ctypes.c_int()
    check("eglChooseConfig", egl.eglChooseConfig(edpy, None, ctypes.byref(cfg), 1,
                                                 ctypes.byref(count)) == 1)
    egl.eglCreatePbufferSurface.restype = ctypes.c_void_p
    egl.eglCreatePbufferSurface.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                           ctypes.POINTER(ctypes.c_int)]
    attrib = (ctypes.c_int * 5)(EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE)
    surf = egl.eglCreatePbufferSurface(edpy, cfg, attrib)
    check("eglCreatePbufferSurface", bool(surf))
    if not surf:
        return 1
    egl.eglCreateContext.restype = ctypes.c_void_p
    egl.eglCreateContext.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                    ctypes.POINTER(ctypes.c_int)]
    ctx = egl.eglCreateContext(edpy, cfg, None, None)
    check("eglCreateContext", bool(ctx))
    egl.eglMakeCurrent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]
    check("eglMakeCurrent(pbuffer)", egl.eglMakeCurrent(edpy, surf, surf, ctx) == 1)

    gl = ctypes.CDLL("libGL.so.1")
    gl.glClearColor.argtypes = [ctypes.c_float, ctypes.c_float, ctypes.c_float,
                               ctypes.c_float]
    gl.glClear.argtypes = [ctypes.c_uint]
    gl.glReadPixels.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                               ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p]
    gl.glGetError.restype = ctypes.c_uint
    gl.glClearColor(1.0, 0.0, 0.0, 1.0)
    gl.glClear(GL_COLOR_BUFFER_BIT)
    check("glClear on pbuffer", gl.glGetError() == 0)
    pixel = (ctypes.c_ubyte * 4)()
    gl.glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, ctypes.byref(pixel))
    check("glReadPixels red (got %d,%d,%d)" % (pixel[0], pixel[1], pixel[2]),
          pixel[0] > 250 and pixel[1] < 5 and pixel[2] < 5)
    egl.eglSwapBuffers.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    check("eglSwapBuffers(pbuffer) does not touch an X window",
          egl.eglSwapBuffers(edpy, surf) == 1)
    check("eglMakeCurrent(release)", egl.eglMakeCurrent(edpy, None, None, None) == 1)
    egl.eglDestroySurface.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    check("eglDestroySurface", egl.eglDestroySurface(edpy, surf) == 1)
    egl.eglTerminate.argtypes = [ctypes.c_void_p]
    egl.eglTerminate(edpy)
    print("[EGL-PBUF] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

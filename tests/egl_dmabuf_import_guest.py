#!/usr/bin/env python3
"""Guest-side EGL DMA-BUF import probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --gpu --vaapi \
        --bind tests:/mnt/eom-tests /usr/bin/python3 \
        /mnt/eom-tests/egl_dmabuf_import_guest.py

Creates a VA-API surface, exports it with vaExportSurfaceHandle(), imports both
NV12 planes with eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT) and binds them with
glEGLImageTargetTexture2DOES(). It then checks the GL texture dimensions
through glGetTexLevelParameteriv.
"""
import ctypes
import os
import sys

VA_RT_FORMAT_YUV420 = 1
VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 = 0x40000000
VA_EXPORT_SURFACE_READ_ONLY = 1
VA_EXPORT_SURFACE_SEPARATE_LAYERS = 4

EGL_NONE = 0x3038
EGL_WIDTH = 0x3057
EGL_HEIGHT = 0x3056
EGL_LINUX_DRM_FOURCC_EXT = 0x3271
EGL_LINUX_DMA_BUF_EXT = 0x3270
PLANE0_FD, PLANE0_OFFSET, PLANE0_PITCH = 0x3272, 0x3273, 0x3274
PLANE1_FD, PLANE1_OFFSET, PLANE1_PITCH = 0x3275, 0x3276, 0x3277

GL_TEXTURE_2D = 0x0DE1
GL_TEXTURE_WIDTH = 0x1000
GL_TEXTURE_HEIGHT = 0x1001
GL_TEXTURE_BINDING_2D = 0x8069

failures = 0


def check(what, ok):
    global failures
    print("[EGL-DMABUF] %-44s %s" % (what, "PASS" if ok else "FAIL"))
    if not ok:
        failures += 1


class Object(ctypes.Structure):
    _fields_ = [("fd", ctypes.c_int), ("size", ctypes.c_uint32),
                ("modifier", ctypes.c_uint64)]


class Layer(ctypes.Structure):
    _fields_ = [("drm_format", ctypes.c_uint32), ("num_planes", ctypes.c_uint32),
                ("object_index", ctypes.c_uint32 * 4), ("offset", ctypes.c_uint32 * 4),
                ("pitch", ctypes.c_uint32 * 4)]


class Descriptor(ctypes.Structure):
    _fields_ = [("fourcc", ctypes.c_uint32), ("width", ctypes.c_uint32),
                ("height", ctypes.c_uint32), ("num_objects", ctypes.c_uint32),
                ("objects", Object * 4), ("num_layers", ctypes.c_uint32),
                ("layers", Layer * 4)]


def main():
    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XDefaultRootWindow.restype = ctypes.c_ulong
    x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
    x11.XCreateSimpleWindow.restype = ctypes.c_ulong
    x11.XCreateSimpleWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                                       ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
                                       ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong]
    x11.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    x11.XFlush.argtypes = [ctypes.c_void_p]
    xdpy = x11.XOpenDisplay(None)
    check("XOpenDisplay", bool(xdpy))
    if not xdpy:
        print("[EGL-DMABUF] SKIP: no X display")
        return 77
    root = x11.XDefaultRootWindow(xdpy)
    win = x11.XCreateSimpleWindow(xdpy, root, 0, 0, 64, 64, 0, 0, 0)
    x11.XMapWindow(xdpy, win)
    x11.XFlush(xdpy)

    egl = ctypes.CDLL("libEGL.so.1")
    egl.eglGetDisplay.restype = ctypes.c_void_p
    egl.eglGetDisplay.argtypes = [ctypes.c_void_p]
    edpy = egl.eglGetDisplay(xdpy)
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
    egl.eglCreateWindowSurface.restype = ctypes.c_void_p
    egl.eglCreateWindowSurface.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                          ctypes.c_ulong, ctypes.POINTER(ctypes.c_int)]
    surf = egl.eglCreateWindowSurface(edpy, cfg, win, None)
    check("eglCreateWindowSurface", bool(surf))
    egl.eglCreateContext.restype = ctypes.c_void_p
    egl.eglCreateContext.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                    ctypes.POINTER(ctypes.c_int)]
    ctx = egl.eglCreateContext(edpy, cfg, None, None)
    egl.eglMakeCurrent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]
    check("eglMakeCurrent", egl.eglMakeCurrent(edpy, surf, surf, ctx) == 1)

    fd = os.open("/dev/dri/renderD128", os.O_RDWR)
    va = ctypes.CDLL("libva.so.2")
    va_drm = ctypes.CDLL("libva-drm.so.2")
    va_drm.vaGetDisplayDRM.restype = ctypes.c_void_p
    va_drm.vaGetDisplayDRM.argtypes = [ctypes.c_int]
    display = va_drm.vaGetDisplayDRM(fd)
    va.vaInitialize.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                ctypes.POINTER(ctypes.c_int)]
    check("vaInitialize", va.vaInitialize(display, ctypes.byref(major),
                                          ctypes.byref(minor)) == 0)
    surface = ctypes.c_uint32()
    va.vaCreateSurfaces.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint,
                                    ctypes.c_uint, ctypes.POINTER(ctypes.c_uint32),
                                    ctypes.c_uint, ctypes.c_void_p, ctypes.c_uint]
    check("vaCreateSurfaces",
          va.vaCreateSurfaces(display, VA_RT_FORMAT_YUV420, 64, 64,
                              ctypes.byref(surface), 1, None, 0) == 0)
    desc = Descriptor()
    va.vaExportSurfaceHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32,
                                         ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    status = va.vaExportSurfaceHandle(
        display, surface.value, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
        ctypes.byref(desc))
    check("vaExportSurfaceHandle", status == 0)

    egl.eglCreateImageKHR.restype = ctypes.c_void_p
    egl.eglCreateImageKHR.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint,
                                     ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
    gl = ctypes.CDLL("libGL.so.1")
    egl.eglGetProcAddress.restype = ctypes.c_void_p
    egl.eglGetProcAddress.argtypes = [ctypes.c_char_p]
    bind_image_ptr = egl.eglGetProcAddress(b"glEGLImageTargetTexture2DOES")
    check("glEGLImageTargetTexture2DOES resolved", bool(bind_image_ptr))
    if not bind_image_ptr:
        return 1
    bind_image = ctypes.CFUNCTYPE(None, ctypes.c_uint, ctypes.c_void_p)(bind_image_ptr)
    gl.glGetIntegerv.argtypes = [ctypes.c_uint, ctypes.POINTER(ctypes.c_int)]
    gl.glXGetProcAddressARB.restype = ctypes.c_void_p
    gl.glXGetProcAddressARB.argtypes = [ctypes.c_char_p]
    level_ptr = gl.glXGetProcAddressARB(b"glGetTexLevelParameteriv")
    check("glGetTexLevelParameteriv resolved", bool(level_ptr))
    if not level_ptr:
        return 1
    level_param = ctypes.CFUNCTYPE(None, ctypes.c_uint, ctypes.c_int, ctypes.c_uint,
                                  ctypes.POINTER(ctypes.c_int))(level_ptr)
    gl.glGetError.restype = ctypes.c_uint

    export_fd = desc.objects[0].fd
    for plane, (fd_attr, off_attr, pitch_attr, want_w, want_h) in enumerate([
            (PLANE0_FD, PLANE0_OFFSET, PLANE0_PITCH, 64, 64),
            (PLANE1_FD, PLANE1_OFFSET, PLANE1_PITCH, 32, 32)]):
        attrib = (ctypes.c_int * 14)(
            EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_LINUX_DRM_FOURCC_EXT,
            desc.layers[plane].drm_format, fd_attr, export_fd,
            off_attr, desc.layers[plane].offset[0],
            pitch_attr, desc.layers[plane].pitch[0], EGL_NONE, 0)
        image = egl.eglCreateImageKHR(edpy, None, EGL_LINUX_DMA_BUF_EXT, None, attrib)
        check("eglCreateImageKHR plane %d" % plane, bool(image))
        if not image:
            continue
        texname = ctypes.c_uint()
        gl.glGenTextures(1, ctypes.byref(texname))
        gl.glBindTexture(GL_TEXTURE_2D, texname)
        bind_image(GL_TEXTURE_2D, image)
        check("glEGLImageTargetTexture2DOES plane %d" % plane, gl.glGetError() == 0)
        tex = ctypes.c_int(texname.value)
        gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, ctypes.byref(tex))
        width, height = ctypes.c_int(), ctypes.c_int()
        level_param(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, ctypes.byref(width))
        level_param(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, ctypes.byref(height))
        check("texture plane %d is %dx%d (got %dx%d)" % (plane, want_w, want_h, width.value,
                                                         height.value),
              tex.value != 0 and width.value == want_w and height.value == want_h)
    os.close(export_fd)
    os.close(fd)
    print("[EGL-DMABUF] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

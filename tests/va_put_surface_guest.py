#!/usr/bin/env python3
"""Guest-side VA-API vaPutSurface probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --x11 --vaapi \
        --bind tests:/mnt/eom-tests /usr/bin/python3 /mnt/eom-tests/va_put_surface_guest.py

It creates a real X11 window, an NV12 VA surface filled with a solid colour
through its derived image, and presents it with vaPutSurface (the legacy
X11 drawable path of libva-x11 -> driver vtable). The window is then read
back with XGetImage:

- full-window presentation maps the colour to the center pixel;
- a scaled presentation at an offset leaves the rest of the window untouched;
- a zero-sized destination is rejected with VA_STATUS_ERROR_INVALID_PARAMETER;
- P010 surfaces are refused with VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT
  instead of being presented with wrong colours.

The colour is chosen so the BT.601 limited-range conversion is exact:
Y=81 U=90 V=240 -> red (255,0,0). Exit code 0 means every check passed,
77 means no X display.
"""
import ctypes
import sys
import time

WIDTH = HEIGHT = 64
VA_RT_FORMAT_YUV420 = 1
VA_RT_FORMAT_YUV420_10 = 0x100
VA_FOURCC_NV12 = 0x3231564E
VA_FOURCC_P010 = 0x30313050
VA_STATUS_SUCCESS = 0
VA_STATUS_ERROR_INVALID_PARAMETER = 0x12
VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT = 0x0E
VASurfaceAttribPixelFormat = 1
VA_SURFACE_ATTRIB_SETTABLE = 2
VAGenericValueTypeInteger = 1
ZPixmap = 2
AllPlanes = ctypes.c_ulong(-1).value

failures = 0


def check(what, ok):
    global failures
    print("[VA-PUT] %-56s %s" % (what, "PASS" if ok else "FAIL"))
    if not ok:
        failures += 1


class ImageFormat(ctypes.Structure):
    _fields_ = [("fourcc", ctypes.c_uint32), ("byte_order", ctypes.c_uint32),
                ("bits_per_pixel", ctypes.c_uint32), ("depth", ctypes.c_uint32),
                ("red_mask", ctypes.c_uint32), ("green_mask", ctypes.c_uint32),
                ("blue_mask", ctypes.c_uint32), ("alpha_mask", ctypes.c_uint32),
                ("reserved", ctypes.c_uint32 * 4)]


class Image(ctypes.Structure):
    _fields_ = [("image_id", ctypes.c_uint32), ("format", ImageFormat),
                ("buf", ctypes.c_uint32), ("width", ctypes.c_uint16),
                ("height", ctypes.c_uint16), ("data_size", ctypes.c_uint32),
                ("num_planes", ctypes.c_uint32),
                ("pitches", ctypes.c_uint32 * 3), ("offsets", ctypes.c_uint32 * 3),
                ("num_palette_entries", ctypes.c_int32), ("entry_bytes", ctypes.c_int32),
                ("component_order", ctypes.c_int8 * 4),
                ("reserved", ctypes.c_uint32 * 4)]


class GenericValueUnion(ctypes.Union):
    _fields_ = [("i", ctypes.c_int), ("f", ctypes.c_float), ("p", ctypes.c_void_p)]


class GenericValue(ctypes.Structure):
    _fields_ = [("type", ctypes.c_int), ("value", GenericValueUnion)]


class SurfaceAttrib(ctypes.Structure):
    _fields_ = [("type", ctypes.c_int), ("flags", ctypes.c_uint), ("value", GenericValue)]


class XColor(ctypes.Structure):
    _fields_ = [("pixel", ctypes.c_ulong), ("red", ctypes.c_ushort),
                ("green", ctypes.c_ushort), ("blue", ctypes.c_ushort),
                ("flags", ctypes.c_char), ("pad", ctypes.c_char)]


def main():
    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    dpy = x11.XOpenDisplay(None)
    if not dpy:
        print("SKIP: no X display")
        return 77

    x11.XDefaultScreen.restype = ctypes.c_int
    x11.XDefaultScreen.argtypes = [ctypes.c_void_p]
    screen = x11.XDefaultScreen(dpy)
    x11.XRootWindow.restype = ctypes.c_ulong
    x11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
    root = x11.XRootWindow(dpy, screen)
    x11.XCreateSimpleWindow.restype = ctypes.c_ulong
    x11.XCreateSimpleWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                                       ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
                                       ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong]
    win = x11.XCreateSimpleWindow(dpy, root, 40, 40, WIDTH, HEIGHT, 0, 0, 0)
    x11.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    x11.XMapWindow(dpy, win)
    x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
    x11.XSync(dpy, 0)
    time.sleep(0.2)
    check("X11 window created and mapped", win != 0)

    x11.XGetImage.restype = ctypes.c_void_p
    x11.XGetImage.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
                              ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_int]
    x11.XGetPixel.restype = ctypes.c_ulong
    x11.XGetPixel.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
    x11.XDestroyImage.argtypes = [ctypes.c_void_p]

    def pixel(x, y):
        image = x11.XGetImage(dpy, win, x, y, 1, 1, AllPlanes, ZPixmap)
        if not image:
            return None
        value = x11.XGetPixel(image, 0, 0)
        x11.XDestroyImage(image)
        return value

    x11.XDefaultColormap.restype = ctypes.c_ulong
    x11.XDefaultColormap.argtypes = [ctypes.c_void_p, ctypes.c_int]
    colormap = x11.XDefaultColormap(dpy, screen)
    x11.XParseColor.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_char_p,
                                ctypes.POINTER(XColor)]
    x11.XAllocColor.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.POINTER(XColor)]
    red = XColor()
    have_red = (x11.XParseColor(dpy, colormap, b"red", ctypes.byref(red)) and
                x11.XAllocColor(dpy, colormap, ctypes.byref(red)))
    check("X11 red colour allocated", bool(have_red))

    va = ctypes.CDLL("libva.so.2")
    va_x11 = ctypes.CDLL("libva-x11.so.2")
    va_x11.vaGetDisplay.restype = ctypes.c_void_p
    va_x11.vaGetDisplay.argtypes = [ctypes.c_void_p]
    display = va_x11.vaGetDisplay(dpy)
    check("vaGetDisplay(X11)", bool(display))
    if not display:
        return 1

    va.vaInitialize.restype = ctypes.c_int
    va.vaInitialize.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                ctypes.POINTER(ctypes.c_int)]
    major, minor = ctypes.c_int(), ctypes.c_int()
    status = va.vaInitialize(display, ctypes.byref(major), ctypes.byref(minor))
    check("vaInitialize (%d.%d)" % (major.value, minor.value), status == 0)
    if status:
        return 1

    va.vaCreateSurfaces.restype = ctypes.c_int
    va.vaCreateSurfaces.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint,
                                    ctypes.c_uint, ctypes.POINTER(ctypes.c_uint32),
                                    ctypes.c_uint, ctypes.POINTER(SurfaceAttrib),
                                    ctypes.c_uint]
    va.vaDestroySurfaces.restype = ctypes.c_int
    va.vaDestroySurfaces.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32),
                                     ctypes.c_int]
    va.vaDeriveImage.restype = ctypes.c_int
    va.vaDeriveImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(Image)]
    va.vaDestroyImage.restype = ctypes.c_int
    va.vaDestroyImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    va.vaMapBuffer.restype = ctypes.c_int
    va.vaMapBuffer.argtypes = [ctypes.c_void_p, ctypes.c_uint32,
                               ctypes.POINTER(ctypes.c_void_p)]
    va.vaUnmapBuffer.restype = ctypes.c_int
    va.vaUnmapBuffer.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    va_x11.vaPutSurface.restype = ctypes.c_int
    va_x11.vaPutSurface.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_ulong,
                                   ctypes.c_short, ctypes.c_short, ctypes.c_ushort,
                                   ctypes.c_ushort, ctypes.c_short, ctypes.c_short,
                                   ctypes.c_ushort, ctypes.c_ushort, ctypes.c_void_p,
                                   ctypes.c_uint, ctypes.c_uint]

    def create(rformat, fourcc):
        surface = ctypes.c_uint32()
        attrib = SurfaceAttrib(type=VASurfaceAttribPixelFormat,
                               flags=VA_SURFACE_ATTRIB_SETTABLE,
                               value=GenericValue(type=VAGenericValueTypeInteger,
                                                  value=GenericValueUnion(i=fourcc)))
        status = va.vaCreateSurfaces(display, rformat, WIDTH, HEIGHT,
                                     ctypes.byref(surface), 1, ctypes.byref(attrib), 1)
        return status, surface.value

    def fill(surface, y, u, v):
        image = Image()
        if va.vaDeriveImage(display, surface, ctypes.byref(image)):
            return False
        mapped = ctypes.c_void_p()
        if va.vaMapBuffer(display, image.buf, ctypes.byref(mapped)):
            return False
        buf = ctypes.string_at(mapped, image.data_size)
        mutable = bytearray(buf)
        pitch, offset = image.pitches[0], image.offsets[1]
        for row in range(HEIGHT):
            for col in range(WIDTH):
                mutable[row * pitch + col] = y
        for row in range(HEIGHT // 2):
            for col in range(WIDTH // 2):
                mutable[offset + row * pitch + col * 2] = u
                mutable[offset + row * pitch + col * 2 + 1] = v
        ctypes.memmove(mapped, bytes(mutable), len(mutable))
        va.vaUnmapBuffer(display, image.buf)
        va.vaDestroyImage(display, image.image_id)
        return True

    status, surface = create(VA_RT_FORMAT_YUV420, VA_FOURCC_NV12)
    check("vaCreateSurfaces NV12", status == 0 and surface)
    if status:
        return 1
    check("fill NV12 surface (red)", fill(surface, 81, 90, 240))

    def present(sx, sy, sw, sh, dx, dy, dw, dh):
        return va_x11.vaPutSurface(display, surface, win, sx, sy, sw, sh, dx, dy, dw, dh,
                                   None, 0, 0)

    background = pixel(2, 2)
    status = present(0, 0, WIDTH, HEIGHT, 16, 16, WIDTH // 2, HEIGHT // 2)
    x11.XSync(dpy, 0)
    time.sleep(0.2)
    scaled = pixel(16 + WIDTH // 4, 16 + HEIGHT // 4)
    untouched = pixel(1, 1)
    check("vaPutSurface scaled at offset",
          status == VA_STATUS_SUCCESS and scaled == red.pixel and
          untouched == background)

    status = present(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH, HEIGHT)
    x11.XSync(dpy, 0)
    time.sleep(0.2)
    got = pixel(WIDTH // 2, HEIGHT // 2)
    check("vaPutSurface full window", status == VA_STATUS_SUCCESS and got == red.pixel)

    status = present(0, 0, WIDTH, HEIGHT, 0, 0, 0, 0)
    check("zero destination rejected", status == VA_STATUS_ERROR_INVALID_PARAMETER)

    status, p010 = create(VA_RT_FORMAT_YUV420_10, VA_FOURCC_P010)
    check("vaCreateSurfaces P010", status == 0 and p010)
    if not status:
        status = va_x11.vaPutSurface(display, p010, win, 0, 0, WIDTH, HEIGHT,
                                    0, 0, WIDTH, HEIGHT, None, 0, 0)
        check("P010 rejected, not miscoloured", status == VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT)
        s = ctypes.c_uint32(p010)
        va.vaDestroySurfaces(display, ctypes.byref(s), 1)

    s = ctypes.c_uint32(surface)
    va.vaDestroySurfaces(display, ctypes.byref(s), 1)
    print("[VA-PUT] %s (%d failures)" % ("PASS" if not failures else "FAIL", failures))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())

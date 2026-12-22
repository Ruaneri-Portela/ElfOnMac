#!/usr/bin/env python3
"""Guest-side VA-API DRM PRIME export probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --vaapi \
        --bind tests:/mnt/eom-tests /usr/bin/python3 /mnt/eom-tests/va_prime_export_guest.py

It opens /dev/dri/renderD128 through the virtual DRM device, creates a VA
surface, exports it with vaExportSurfaceHandle(DRM_PRIME_2), and validates the
descriptor file (header, plane layout, dup semantics, CPU payload size).
Exit code 0 means every check passed.
"""
import ctypes
import os
import struct
import sys

MAGIC = 0x454F4D44
ABI = 1
KIND_SURFACE = 2
FLAG_CPU_PIXELS = 1
VA_RT_FORMAT_YUV420 = 1
VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 = 0x40000000
VA_EXPORT_SURFACE_READ_ONLY = 1
VA_EXPORT_SURFACE_SEPARATE_LAYERS = 4
DESC_SIZE = 208

failures = 0


def check(what, ok):
    global failures
    print("[VA-PRIME] %-44s %s" % (what, "PASS" if ok else "FAIL"))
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
    fd = os.open("/dev/dri/renderD128", os.O_RDWR)
    check("open /dev/dri/renderD128", fd >= 0)
    va = ctypes.CDLL("libva.so.2")
    va_drm = ctypes.CDLL("libva-drm.so.2")
    va_drm.vaGetDisplayDRM.restype = ctypes.c_void_p
    va_drm.vaGetDisplayDRM.argtypes = [ctypes.c_int]
    display = va_drm.vaGetDisplayDRM(fd)
    check("vaGetDisplayDRM", bool(display))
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

    surface = ctypes.c_uint32()
    va.vaCreateSurfaces.restype = ctypes.c_int
    va.vaCreateSurfaces.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint,
                                    ctypes.c_uint, ctypes.POINTER(ctypes.c_uint32),
                                    ctypes.c_uint, ctypes.c_void_p, ctypes.c_uint]
    status = va.vaCreateSurfaces(display, VA_RT_FORMAT_YUV420, 64, 64,
                                 ctypes.byref(surface), 1, None, 0)
    check("vaCreateSurfaces NV12 64x64", status == 0 and surface.value)
    if status:
        return 1

    desc = Descriptor()
    va.vaExportSurfaceHandle.restype = ctypes.c_int
    va.vaExportSurfaceHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                                         ctypes.c_uint32, ctypes.c_void_p]
    status = va.vaExportSurfaceHandle(
        display, surface.value, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
        ctypes.byref(desc))
    check("vaExportSurfaceHandle(DRM_PRIME_2)", status == 0)
    if status:
        return 1
    check("descriptor fourcc is NV12", desc.fourcc == 0x3231564E)
    check("descriptor geometry 64x64", desc.width == 64 and desc.height == 64)
    check("one object, two layers", desc.num_objects == 1 and desc.num_layers == 2)
    check("layer 0 is R8, layer 1 is GR88",
          desc.layers[0].drm_format == 0x20203852 and desc.layers[1].drm_format == 0x38385247)
    check("layer pitches are tight", desc.layers[0].pitch[0] == 64 and
          desc.layers[1].pitch[0] == 64 and desc.layers[1].offset[0] == 64 * 64)

    export_fd = desc.objects[0].fd
    header = os.pread(export_fd, DESC_SIZE, 0)
    fields = struct.unpack_from("<12I", header, 0)
    magic, abi, kind, _pid, _surface, fourcc, width, height, nobj, nplanes, flags, _r = fields
    check("fd header magic/abi/kind", magic == MAGIC and abi == ABI and kind == KIND_SURFACE)
    check("fd header flags = CPU pixels", flags & FLAG_CPU_PIXELS)
    check("fd header planes", fourcc == 0x3231564E and width == 64 and height == 64 and
          nobj == 1 and nplanes == 2)
    size = os.fstat(export_fd).st_size
    check("fd carries NV12 payload", size == DESC_SIZE + 64 * 64 * 3 // 2)

    dup_fd = os.dup(export_fd)
    check("dup preserves the descriptor", os.pread(dup_fd, 4, 0) == header[:4])
    os.close(dup_fd)
    os.close(export_fd)

    # VLC exports with flags = 0 and expects one layer per plane; the spec
    # lets the driver choose when neither SEPARATE nor COMPOSED is requested.
    desc0 = Descriptor()
    status = va.vaExportSurfaceHandle(display, surface.value,
                                      VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, 0,
                                      ctypes.byref(desc0))
    check("vaExportSurfaceHandle(flags=0)", status == 0)
    if status == 0:
        check("flags=0 gives per-plane layers", desc0.num_objects == 1 and
              desc0.num_layers == 2 and desc0.layers[0].num_planes == 1 and
              desc0.layers[1].num_planes == 1 and
              desc0.layers[0].drm_format == 0x20203852 and
              desc0.layers[1].drm_format == 0x38385247)
        os.close(desc0.objects[0].fd)

    va.vaDestroySurfaces.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32),
                                     ctypes.c_int]
    check("vaDestroySurfaces", va.vaDestroySurfaces(display, ctypes.byref(surface), 1) == 0)
    os.close(fd)
    print("[VA-PRIME] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

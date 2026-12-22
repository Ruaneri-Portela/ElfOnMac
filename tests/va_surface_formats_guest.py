#!/usr/bin/env python3
"""Guest-side VA-API surface format probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --vaapi \
        --bind tests:/mnt/eom-tests /usr/bin/python3 /mnt/eom-tests/va_surface_formats_guest.py

It covers the two surface formats the shim accepts:

- VA_RT_FORMAT_YUV420 (NV12): derivation, export-handle layers and sizes.
- VA_RT_FORMAT_YUV420_10 (P010): derivation, 16-bit vaPutImage/vaGetImage,
  export-handle layers, and vaAcquireBufferHandle descriptor/payload.

It also checks that other RT formats (YUV422, RGB32) and a mismatched
PixelFormat attribute are rejected with the documented VA errors.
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
VA_RT_FORMAT_YUV422 = 2
VA_RT_FORMAT_YUV420_10 = 0x100
VA_RT_FORMAT_RGB32 = 0x20000
VA_SURFACE_ATTRIB_MEM_TYPE_VA = 0x1
VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME = 0x20000000
VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 = 0x40000000
VA_STATUS_SUCCESS = 0
VA_STATUS_ERROR_ATTR_NOT_SUPPORTED = 0x0A
VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT = 0x0E
VA_STATUS_ERROR_INVALID_IMAGE_FORMAT = 0x16
VA_FOURCC_NV12 = 0x3231564E
VA_FOURCC_P010 = 0x30313050
VASurfaceAttribPixelFormat = 1
VA_SURFACE_ATTRIB_SETTABLE = 2
VAGenericValueTypeInteger = 1
VA_EXPORT_SURFACE_READ_ONLY = 1
VA_EXPORT_SURFACE_SEPARATE_LAYERS = 4
VA_EXPORT_SURFACE_COMPOSED_LAYERS = 8
VA_INVALID_ID = 0xFFFFFFFF
DESC_SIZE = 208
WIDTH = HEIGHT = 64
NV12_SIZE = WIDTH * HEIGHT * 3 // 2
P010_SIZE = NV12_SIZE * 2

DRM_FORMAT_NV12 = 0x3231564E
DRM_FORMAT_P010 = 0x30313050
DRM_FORMAT_R8 = 0x20203852
DRM_FORMAT_GR88 = 0x38385247
DRM_FORMAT_R16 = 0x20363152
DRM_FORMAT_GR32 = 0x32335247

failures = 0


def check(what, ok):
    global failures
    print("[VA-FMT] %-52s %s" % (what, "PASS" if ok else "FAIL"))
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


class BufferInfo(ctypes.Structure):
    _fields_ = [("handle", ctypes.c_size_t), ("type", ctypes.c_uint32),
                ("mem_type", ctypes.c_uint32), ("mem_size", ctypes.c_size_t),
                ("reserved", ctypes.c_uint32 * 4)]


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


def header(fd):
    data = os.pread(fd, DESC_SIZE, 0)
    fields = struct.unpack_from("<12I", data, 0)
    planes = [struct.unpack_from("<IIIIQ", data, 80 + 24 * p) for p in range(4)]
    return fields, planes, data


def fd_is_closed(fd):
    try:
        os.fstat(fd)
        return False
    except OSError:
        return True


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
    va.vaGetImage.restype = ctypes.c_int
    va.vaGetImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int, ctypes.c_int,
                              ctypes.c_uint, ctypes.c_uint, ctypes.c_uint32]
    va.vaPutImage.restype = ctypes.c_int
    va.vaPutImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                              ctypes.c_int, ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
                              ctypes.c_int, ctypes.c_int, ctypes.c_uint, ctypes.c_uint]
    va.vaExportSurfaceHandle.restype = ctypes.c_int
    va.vaExportSurfaceHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                                         ctypes.c_uint32, ctypes.c_void_p]
    va.vaAcquireBufferHandle.restype = ctypes.c_int
    va.vaAcquireBufferHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32,
                                         ctypes.POINTER(BufferInfo)]
    va.vaReleaseBufferHandle.restype = ctypes.c_int
    va.vaReleaseBufferHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32]

    def create(rformat, fourcc=None, width=WIDTH, height=HEIGHT):
        surface = ctypes.c_uint32()
        attrib = SurfaceAttrib(type=VASurfaceAttribPixelFormat,
                               flags=VA_SURFACE_ATTRIB_SETTABLE,
                               value=GenericValue(type=VAGenericValueTypeInteger,
                                                  value=GenericValueUnion(i=fourcc or 0)))
        ptr = ctypes.byref(attrib) if fourcc is not None else None
        status = va.vaCreateSurfaces(display, rformat, width, height,
                                     ctypes.byref(surface), 1, ptr,
                                     1 if fourcc is not None else 0)
        return status, surface.value

    def destroy(surface):
        s = ctypes.c_uint32(surface)
        return va.vaDestroySurfaces(display, ctypes.byref(s), 1)

    # ---- NV12: unchanged 8-bit path -------------------------------------
    status, nv12 = create(VA_RT_FORMAT_YUV420)
    check("vaCreateSurfaces YUV420", status == 0 and nv12)
    if status == 0:
        image = Image()
        status = va.vaDeriveImage(display, nv12, ctypes.byref(image))
        check("derive NV12: format/planes", status == 0 and
              image.format.fourcc == VA_FOURCC_NV12 and image.num_planes == 2)
        check("derive NV12: layout", image.pitches[0] == WIDTH and
              image.pitches[1] == WIDTH and image.offsets[0] == 0 and
              image.offsets[1] == WIDTH * HEIGHT and image.data_size == NV12_SIZE)
        desc = Descriptor()
        status = va.vaExportSurfaceHandle(display, nv12,
                                          VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, 0,
                                          ctypes.byref(desc))
        check("export NV12 (flags=0)", status == 0 and desc.fourcc == VA_FOURCC_NV12 and
              desc.num_layers == 2 and desc.layers[0].drm_format == DRM_FORMAT_R8 and
              desc.layers[1].drm_format == DRM_FORMAT_GR88)
        if status == 0:
            check("export NV12: plane layout", desc.layers[0].pitch[0] == WIDTH and
                  desc.layers[1].pitch[0] == WIDTH and
                  desc.layers[1].offset[0] == WIDTH * HEIGHT)
            os.close(desc.objects[0].fd)
        check("destroy NV12 image", va.vaDestroyImage(display, image.image_id) == 0)
        check("destroy NV12 surface", destroy(nv12) == 0)

    # ---- P010: 16-bit surface storage -----------------------------------
    status, a = create(VA_RT_FORMAT_YUV420_10, VA_FOURCC_P010)
    check("vaCreateSurfaces YUV420_10 + P010 attr", status == 0 and a)
    status_b, b = create(VA_RT_FORMAT_YUV420_10, VA_FOURCC_P010)
    check("vaCreateSurfaces second P010 surface", status_b == 0 and b)
    if status or status_b:
        return 1
    image_a, image_b = Image(), Image()
    status_a = va.vaDeriveImage(display, a, ctypes.byref(image_a))
    status_b = va.vaDeriveImage(display, b, ctypes.byref(image_b))
    check("derive P010: format/planes", status_a == 0 and status_b == 0 and
          image_a.format.fourcc == VA_FOURCC_P010 and image_a.num_planes == 2)
    check("derive P010: layout", image_a.pitches[0] == WIDTH * 2 and
          image_a.pitches[1] == WIDTH * 2 and image_a.offsets[0] == 0 and
          image_a.offsets[1] == WIDTH * HEIGHT * 2 and image_a.data_size == P010_SIZE)
    if status_a or status_b:
        return 1

    # Fill A with a pattern through its derived image, copy A -> B with
    # vaPutImage, and copy B -> A back with vaGetImage.
    pattern = bytes(((i * 7) & 0xFF) for i in range(P010_SIZE))
    mapped = ctypes.c_void_p()
    check("map derived P010 buffer", va.vaMapBuffer(display, image_a.buf,
                                                   ctypes.byref(mapped)) == 0)
    ctypes.memmove(mapped, pattern, P010_SIZE)
    check("unmap derived P010 buffer", va.vaUnmapBuffer(display, image_a.buf) == 0)
    status = va.vaPutImage(display, b, image_a.image_id, 0, 0, WIDTH, HEIGHT,
                           0, 0, WIDTH, HEIGHT)
    check("vaPutImage P010", status == 0)
    mapped_b = ctypes.c_void_p()
    check("map surface B", va.vaMapBuffer(display, image_b.buf, ctypes.byref(mapped_b)) == 0)
    got = ctypes.string_at(mapped_b, P010_SIZE)
    check("vaPutImage copied all P010 bytes", got == pattern)
    va.vaUnmapBuffer(display, image_b.buf)
    # Overwrite B, then pull A's content back into B's buffer through vaGetImage.
    mapped_b = ctypes.c_void_p()
    va.vaMapBuffer(display, image_b.buf, ctypes.byref(mapped_b))
    ctypes.memset(mapped_b, 0, P010_SIZE)
    va.vaUnmapBuffer(display, image_b.buf)
    status = va.vaGetImage(display, a, 0, 0, WIDTH, HEIGHT, image_b.image_id)
    check("vaGetImage P010", status == 0)
    mapped_b = ctypes.c_void_p()
    va.vaMapBuffer(display, image_b.buf, ctypes.byref(mapped_b))
    check("vaGetImage copied all P010 bytes",
          ctypes.string_at(mapped_b, P010_SIZE) == pattern)
    va.vaUnmapBuffer(display, image_b.buf)

    # ---- P010: export and buffer-handle descriptors ---------------------
    desc = Descriptor()
    status = va.vaExportSurfaceHandle(display, a,
                                      VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                      VA_EXPORT_SURFACE_READ_ONLY |
                                          VA_EXPORT_SURFACE_SEPARATE_LAYERS,
                                      ctypes.byref(desc))
    check("export P010 (separate layers)", status == 0 and desc.fourcc == VA_FOURCC_P010 and
          desc.width == WIDTH and desc.height == HEIGHT and desc.num_layers == 2)
    if status == 0:
        check("export P010: R16/GR32 layers", desc.layers[0].drm_format == DRM_FORMAT_R16 and
              desc.layers[1].drm_format == DRM_FORMAT_GR32)
        check("export P010: plane layout", desc.layers[0].pitch[0] == WIDTH * 2 and
              desc.layers[1].pitch[0] == WIDTH * 2 and
              desc.layers[1].offset[0] == WIDTH * HEIGHT * 2 and
              desc.objects[0].size == P010_SIZE)
        os.close(desc.objects[0].fd)
    desc2 = Descriptor()
    status = va.vaExportSurfaceHandle(display, a,
                                      VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                      VA_EXPORT_SURFACE_READ_ONLY |
                                          VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                                      ctypes.byref(desc2))
    check("export P010 (composed)", status == 0 and desc2.num_layers == 1 and
          desc2.layers[0].drm_format == DRM_FORMAT_P010 and
          desc2.layers[0].num_planes == 2 and
          desc2.layers[0].offset[1] == WIDTH * HEIGHT * 2 and
          desc2.layers[0].pitch[1] == WIDTH * 2)
    if status == 0:
        os.close(desc2.objects[0].fd)

    info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    status = va.vaAcquireBufferHandle(display, image_a.buf, ctypes.byref(info))
    check("vaAcquireBufferHandle(P010 derived image)", status == 0)
    if status == 0:
        prime_fd = int(info.handle)
        check("P010 mem_size", info.mem_size == P010_SIZE)
        fields, planes, data = header(prime_fd)
        magic, abi, kind, _pid, owner, fourcc, width, height, nobj, nplanes, flags, _r = fields
        check("P010 descriptor header", magic == MAGIC and abi == ABI and
              kind == KIND_SURFACE and owner == a and fourcc == DRM_FORMAT_P010 and
              width == WIDTH and height == HEIGHT and nobj == 1 and nplanes == 2)
        check("P010 descriptor CPU flag", flags & FLAG_CPU_PIXELS)
        check("P010 plane 0", planes[0] == (0, 0, WIDTH * 2, 0, WIDTH * HEIGHT * 2))
        check("P010 plane 1", planes[1] == (0, WIDTH * HEIGHT * 2, WIDTH * 2, 0,
                                           WIDTH * HEIGHT))
        check("P010 fd payload size", os.fstat(prime_fd).st_size == DESC_SIZE + P010_SIZE)
        check("P010 fd payload matches surface",
              os.pread(prime_fd, P010_SIZE, DESC_SIZE) == pattern)
        check("release P010 handle", va.vaReleaseBufferHandle(display, image_a.buf) == 0)
        check("P010 fd closed", fd_is_closed(prime_fd))

    # ---- Rejections -----------------------------------------------------
    status, _ = create(VA_RT_FORMAT_YUV422)
    check("reject YUV422 RT format", status == VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT)
    status, _ = create(VA_RT_FORMAT_RGB32)
    check("reject RGB32 RT format", status == VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT)
    status, _ = create(VA_RT_FORMAT_YUV420, VA_FOURCC_P010)
    check("reject P010 attr on YUV420", status == VA_STATUS_ERROR_ATTR_NOT_SUPPORTED)
    status, _ = create(VA_RT_FORMAT_YUV420_10, VA_FOURCC_NV12)
    check("reject NV12 attr on YUV420_10", status == VA_STATUS_ERROR_ATTR_NOT_SUPPORTED)
    fmt = ImageFormat(fourcc=VA_FOURCC_P010, byte_order=1, bits_per_pixel=24)
    va.vaCreateImage.restype = ctypes.c_int
    va.vaCreateImage.argtypes = [ctypes.c_void_p, ctypes.POINTER(ImageFormat),
                                 ctypes.c_int, ctypes.c_int, ctypes.POINTER(Image)]
    image = Image()
    status = va.vaCreateImage(display, ctypes.byref(fmt), 32, 32, ctypes.byref(image))
    check("vaCreateImage only advertises NV12", status == VA_STATUS_ERROR_INVALID_IMAGE_FORMAT)

    check("destroy P010 image A", va.vaDestroyImage(display, image_a.image_id) == 0)
    check("destroy P010 image B", va.vaDestroyImage(display, image_b.image_id) == 0)
    check("destroy P010 surface A", destroy(a) == 0)
    check("destroy P010 surface B", destroy(b) == 0)
    os.close(fd)
    print("[VA-FMT] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

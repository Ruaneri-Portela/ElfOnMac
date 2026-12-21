#!/usr/bin/env python3
"""Guest-side VA-API buffer-handle probe (runs *inside* ElfOnMac).

    ./build/ElfOnMac --root assets/eom-alpine --vaapi \
        --bind tests:/mnt/eom-tests /usr/bin/python3 /mnt/eom-tests/va_buffer_handle_guest.py

It derives a VAImage from a surface (the path VLC's GL converter uses before
EGL import), calls vaAcquireBufferHandle(DRM_PRIME), validates the virtual DRM
descriptor carried by the returned fd (header, planes, payload, dup/close),
calls vaReleaseBufferHandle and checks the fd is really gone. It also covers a
standalone vaCreateImage buffer and the error paths (unsupported memory type,
double acquire/release, invalid buffer, buffer without an image).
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
VAImageBufferType = 9
VA_SURFACE_ATTRIB_MEM_TYPE_VA = 0x1
VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME = 0x20000000
VA_STATUS_SUCCESS = 0
VA_STATUS_ERROR_INVALID_BUFFER = 7
VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE = 0xF
VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE = 0x24
VA_INVALID_ID = 0xFFFFFFFF
VA_FOURCC_NV12 = 0x3231564E
DESC_SIZE = 208
WIDTH = HEIGHT = 64
NV12_SIZE = WIDTH * HEIGHT * 3 // 2

failures = 0


def check(what, ok):
    global failures
    print("[VA-BUF] %-46s %s" % (what, "PASS" if ok else "FAIL"))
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


class BufferInfo(ctypes.Structure):
    _fields_ = [("handle", ctypes.c_size_t), ("type", ctypes.c_uint32),
                ("mem_type", ctypes.c_uint32), ("mem_size", ctypes.c_size_t),
                ("reserved", ctypes.c_uint32 * 4)]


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
                                    ctypes.c_uint, ctypes.c_void_p, ctypes.c_uint]
    surface = ctypes.c_uint32()
    status = va.vaCreateSurfaces(display, VA_RT_FORMAT_YUV420, WIDTH, HEIGHT,
                                 ctypes.byref(surface), 1, None, 0)
    check("vaCreateSurfaces NV12 64x64", status == 0 and surface.value)
    if status:
        return 1

    va.vaDeriveImage.restype = ctypes.c_int
    va.vaDeriveImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(Image)]
    va.vaDestroyImage.restype = ctypes.c_int
    va.vaDestroyImage.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    va.vaAcquireBufferHandle.restype = ctypes.c_int
    va.vaAcquireBufferHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32,
                                         ctypes.POINTER(BufferInfo)]
    va.vaReleaseBufferHandle.restype = ctypes.c_int
    va.vaReleaseBufferHandle.argtypes = [ctypes.c_void_p, ctypes.c_uint32]

    image = Image()
    status = va.vaDeriveImage(display, surface.value, ctypes.byref(image))
    check("vaDeriveImage from surface", status == 0 and image.buf != VA_INVALID_ID and
          image.num_planes == 2 and image.width == WIDTH and image.height == HEIGHT)
    if status:
        return 1

    # Unsupported memory type: the classic DRM PRIME handle is the only export.
    info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_VA)
    status = va.vaAcquireBufferHandle(display, image.buf, ctypes.byref(info))
    check("reject non-DRM_PRIME mem_type (0x%x)" % VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE,
          status == VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE)

    # Invalid buffer id.
    info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    status = va.vaAcquireBufferHandle(display, VA_INVALID_ID, ctypes.byref(info))
    check("reject invalid buffer id", status == VA_STATUS_ERROR_INVALID_BUFFER)

    # Acquire on the derived image buffer.
    info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    status = va.vaAcquireBufferHandle(display, image.buf, ctypes.byref(info))
    check("vaAcquireBufferHandle(derived image)", status == 0)
    if status:
        return 1
    check("mem_type = DRM_PRIME", info.mem_type == VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    check("type = VAImageBufferType", info.type == VAImageBufferType)
    check("mem_size = NV12 payload", info.mem_size == NV12_SIZE)
    prime_fd = int(info.handle)
    check("handle is an open fd", prime_fd >= 0 and not fd_is_closed(prime_fd))

    fields, planes, data = header(prime_fd)
    magic, abi, kind, pid, owner, fourcc, width, height, nobj, nplanes, flags, _r = fields
    check("descriptor magic/abi/kind", magic == MAGIC and abi == ABI and kind == KIND_SURFACE)
    check("descriptor pid = exporter", pid == os.getpid())
    check("descriptor owner = surface", owner == surface.value)
    check("descriptor fourcc/geometry", fourcc == VA_FOURCC_NV12 and
          width == WIDTH and height == HEIGHT)
    check("descriptor one object, two planes", nobj == 1 and nplanes == 2)
    check("descriptor CPU pixels flag", flags & FLAG_CPU_PIXELS)
    check("plane 0 layout", planes[0] == (0, 0, WIDTH, 0, WIDTH * HEIGHT))
    check("plane 1 layout", planes[1] == (0, WIDTH * HEIGHT, WIDTH, 0, WIDTH * HEIGHT // 2))
    check("fd carries NV12 payload", os.fstat(prime_fd).st_size == DESC_SIZE + NV12_SIZE)
    payload = os.pread(prime_fd, NV12_SIZE, DESC_SIZE)
    check("payload is the (zeroed) surface", payload == bytes(NV12_SIZE))

    dup_fd = os.dup(prime_fd)
    check("dup preserves the descriptor", os.pread(dup_fd, 4, 0) == data[:4])
    os.close(dup_fd)

    # A second acquire while the handle is live is refused, not leaked.
    second = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    status = va.vaAcquireBufferHandle(display, image.buf, ctypes.byref(second))
    check("second acquire refused", status == VA_STATUS_ERROR_INVALID_BUFFER)

    status = va.vaReleaseBufferHandle(display, image.buf)
    check("vaReleaseBufferHandle", status == 0)
    check("fd closed by release", fd_is_closed(prime_fd))
    status = va.vaReleaseBufferHandle(display, image.buf)
    check("second release refused", status == VA_STATUS_ERROR_INVALID_BUFFER)

    check("vaDestroyImage", va.vaDestroyImage(display, image.image_id) == 0)

    # Standalone image (no parent surface): own NV12 bytes.
    fmt = ImageFormat(fourcc=VA_FOURCC_NV12, byte_order=1, bits_per_pixel=12)
    va.vaCreateImage.restype = ctypes.c_int
    va.vaCreateImage.argtypes = [ctypes.c_void_p, ctypes.POINTER(ImageFormat),
                                 ctypes.c_int, ctypes.c_int, ctypes.POINTER(Image)]
    image2 = Image()
    status = va.vaCreateImage(display, ctypes.byref(fmt), 32, 32, ctypes.byref(image2))
    check("vaCreateImage NV12 32x32", status == 0 and image2.buf != VA_INVALID_ID)
    if status == 0:
        info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
        status = va.vaAcquireBufferHandle(display, image2.buf, ctypes.byref(info))
        check("vaAcquireBufferHandle(created image)", status == 0)
        if status == 0:
            fields, planes, _ = header(int(info.handle))
            check("created image descriptor 32x32",
                  fields[5] == VA_FOURCC_NV12 and fields[6] == 32 and fields[7] == 32)
            check("created image plane 1 offset", planes[1][1] == 32 * 32)
            check("created image payload", os.fstat(int(info.handle)).st_size ==
                  DESC_SIZE + 32 * 32 * 3 // 2)
            check("release created image", va.vaReleaseBufferHandle(display, image2.buf) == 0)
            check("created image fd closed", fd_is_closed(int(info.handle)))
        check("vaDestroyImage(created)", va.vaDestroyImage(display, image2.image_id) == 0)

    # A VAImageBufferType buffer that is not backed by a VAImage has no geometry.
    va.vaCreateBuffer.restype = ctypes.c_int
    va.vaCreateBuffer.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int,
                                  ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p,
                                  ctypes.POINTER(ctypes.c_uint32)]
    va.vaDestroyBuffer.restype = ctypes.c_int
    va.vaDestroyBuffer.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    orphan = ctypes.c_uint32()
    status = va.vaCreateBuffer(display, VA_INVALID_ID, VAImageBufferType, 16, 1, None,
                               ctypes.byref(orphan))
    check("vaCreateBuffer image-type without image", status == 0)
    if status == 0:
        info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
        status = va.vaAcquireBufferHandle(display, orphan.value, ctypes.byref(info))
        check("reject buffer without image geometry",
              status == VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE)
        check("vaDestroyBuffer", va.vaDestroyBuffer(display, orphan.value) == 0)

    # Acquired handle destroyed with its image: the driver must still close it.
    image3 = Image()
    status = va.vaDeriveImage(display, surface.value, ctypes.byref(image3))
    check("vaDeriveImage again", status == 0)
    if status == 0:
        info = BufferInfo(mem_type=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
        status = va.vaAcquireBufferHandle(display, image3.buf, ctypes.byref(info))
        check("acquire before destroy", status == 0)
        if status == 0:
            leaked_fd = int(info.handle)
            check("vaDestroyImage while acquired", va.vaDestroyImage(display, image3.image_id) == 0)
            check("fd closed on image destruction", fd_is_closed(leaked_fd))

    va.vaDestroySurfaces.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32),
                                     ctypes.c_int]
    check("vaDestroySurfaces", va.vaDestroySurfaces(display, ctypes.byref(surface), 1) == 0)
    os.close(fd)
    print("[VA-BUF] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

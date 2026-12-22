#!/usr/bin/env python3
"""Guest-side GL_UNPACK_ROW_LENGTH and NPOT capability probe.

    ./build/ElfOnMac --root assets/eom-alpine --x11 --gpu \
        --bind tests:/mnt/eom-tests /usr/bin/python3 \
        /mnt/eom-tests/gl_rowlen_guest.py

Two things VLC's GL output depends on are checked at pixel level:

* GL_ARB_texture_non_power_of_two is advertised. Without it VLC pads the
  video/subpicture textures to power-of-two sizes and scales ROW_LENGTH by
  tex_width/visible_pitch, which shears every row of the upload.
* glPixelStorei(GL_UNPACK_ROW_LENGTH) is forwarded and honoured by
  glTexSubImage2D for both RGBA (subpictures) and GL_RED (video planes).

Exit code 0 means every check passed, 77 means no X display.
"""
import ctypes
import sys

GL_TEXTURE_2D = 0x0DE1
GL_RED = 0x1903
GL_RGBA = 0x1908
GL_R8 = 0x8229
GL_RGBA8 = 0x8058
GL_UNSIGNED_BYTE = 0x1401
GL_UNPACK_ROW_LENGTH = 0x0CF2
GL_UNPACK_ALIGNMENT = 0x0CF5
GL_TEXTURE_MIN_FILTER = 0x2801
GL_LINEAR = 0x2601
GL_EXTENSIONS = 0x1F03
GL_NUM_EXTENSIONS = 0x821D
GL_VERSION = 0x1F02

failures = 0


def check(what, ok):
    global failures
    print("[GL-ROWLEN] %-46s %s" % (what, "PASS" if ok else "FAIL"))
    if not ok:
        failures += 1


def make_rgba(w, h, pitch_px):
    """Rows are pitch_px wide; only the first w pixels are meaningful."""
    row = pitch_px * 4
    buf = (ctypes.c_ubyte * (row * h))()
    for y in range(h):
        for x in range(w):
            o = y * row + x * 4
            buf[o + 0] = (x * 3 + y * 11) & 0xFF
            buf[o + 1] = (x * 5 + y * 7) & 0xFF
            buf[o + 2] = (x * 13 + y) & 0xFF
            buf[o + 3] = 0xFF - ((x + y) & 0x3F)
    return buf


def make_red(w, h, pitch):
    buf = (ctypes.c_ubyte * (pitch * h))()
    for y in range(h):
        for x in range(pitch):
            buf[y * pitch + x] = (x * 7 + y * 29) & 0xFF
    return buf


def main():
    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    xdpy = x11.XOpenDisplay(None)
    if not xdpy:
        print("[GL-ROWLEN] SKIP: no X display")
        return 77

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
    attrib = (ctypes.c_int * 5)(0x3057, 64, 0x3056, 64, 0x3038)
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
    gl.glGetString.restype = ctypes.c_char_p
    gl.glGetString.argtypes = [ctypes.c_uint]
    gl.glGetIntegerv.argtypes = [ctypes.c_uint, ctypes.POINTER(ctypes.c_int)]
    gl.glGetError.restype = ctypes.c_uint
    gl.glGenTextures.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint)]
    gl.glBindTexture.argtypes = [ctypes.c_uint, ctypes.c_uint]
    gl.glTexParameteri.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_int]
    gl.glTexImage2D.argtypes = [ctypes.c_uint, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p]
    gl.glTexSubImage2D.argtypes = [ctypes.c_uint, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p]
    gl.glPixelStorei.argtypes = [ctypes.c_uint, ctypes.c_int]
    gl.glGetTexImage.argtypes = [ctypes.c_uint, ctypes.c_int, ctypes.c_uint,
                                 ctypes.c_uint, ctypes.c_void_p]
    gl.glDeleteTextures.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint)]

    def drain_errors(where):
        codes = []
        while True:
            e = gl.glGetError()
            if e == 0:
                break
            codes.append(hex(e))
            if len(codes) > 8:
                break
        if codes:
            print("[GL-ROWLEN] GL errors before %s: %s" % (where, " ".join(codes)))
        return codes

    drain_errors("extension queries")
    version = gl.glGetString(GL_VERSION)
    print("[GL-ROWLEN] GL_VERSION=%s" % (version or b"?").decode(errors="replace"))

    extensions = (gl.glGetString(GL_EXTENSIONS) or b"").decode(errors="replace")
    check("GL_ARB_texture_non_power_of_two advertised",
          "GL_ARB_texture_non_power_of_two" in extensions.split())

    gl.glXGetProcAddressARB.restype = ctypes.c_void_p
    gl.glXGetProcAddressARB.argtypes = [ctypes.c_char_p]
    addr = gl.glXGetProcAddressARB(b"glGetStringi")
    if addr:
        get_string_i = ctypes.CFUNCTYPE(ctypes.c_char_p, ctypes.c_uint,
                                       ctypes.c_uint)(addr)
        n = ctypes.c_int()
        gl.glGetIntegerv(GL_NUM_EXTENSIONS, ctypes.byref(n))
        names = [get_string_i(GL_EXTENSIONS, k) or b"" for k in range(n.value)]
        check("glGetStringi count %d matches names" % n.value,
              len(names) == n.value and all(names))
        check("glGetStringi lists NPOT once",
              names.count(b"GL_ARB_texture_non_power_of_two") == 1)
    else:
        check("glGetStringi address", False)

    # RGBA (subpicture) upload with a padded source pitch.
    tex = ctypes.c_uint()
    gl.glGenTextures(1, ctypes.byref(tex))
    gl.glBindTexture(GL_TEXTURE_2D, tex)
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    w, h, pitch_px = 69, 17, 128
    src = make_rgba(w, h, pitch_px)
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                    GL_UNSIGNED_BYTE, None)
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4)
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch_px)
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                      ctypes.byref(src))
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0)
    out = (ctypes.c_ubyte * (w * h * 4))()
    gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, ctypes.byref(out))
    drain_errors("the RGBA readback")
    bad = 0
    for y in range(h):
        for x in range(w):
            for c in range(4):
                if out[(y * w + x) * 4 + c] != src[y * pitch_px * 4 + x * 4 + c]:
                    bad += 1
    check("RGBA upload honours ROW_LENGTH (%d bad texels)" % bad, bad == 0)
    # The probe is only meaningful if the padded pitch differs from w*4.
    check("RGBA pitch is padded (%d != %d)" % (pitch_px * 4, w * 4),
          pitch_px != w and src[pitch_px * 4] != src[w * 4])
    gl.glDeleteTextures(1, ctypes.byref(tex))

    # GL_RED (video plane) upload with a padded source pitch.
    tw, th, tpitch = 320, 8, 384
    tex2 = ctypes.c_uint()
    gl.glGenTextures(1, ctypes.byref(tex2))
    gl.glBindTexture(GL_TEXTURE_2D, tex2)
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    red = make_red(tw, th, tpitch)
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, tw, th, 0, GL_RED, GL_UNSIGNED_BYTE,
                    None)
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1)
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, tpitch)
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tw, th, GL_RED, GL_UNSIGNED_BYTE,
                      ctypes.byref(red))
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0)
    rout = (ctypes.c_ubyte * (tw * th))()
    gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, ctypes.byref(rout))
    drain_errors("the GL_RED readback")
    bad = sum(1 for y in range(th) for x in range(tw)
              if rout[y * tw + x] != red[y * tpitch + x])
    check("GL_RED upload honours ROW_LENGTH (%d bad texels)" % bad, bad == 0)
    check("GL_RED pitch is padded", red[tpitch] != red[tw])
    gl.glDeleteTextures(1, ctypes.byref(tex2))

    check("no GL error", drain_errors("the end") == [])
    egl.eglMakeCurrent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_void_p]
    egl.eglMakeCurrent(edpy, None, None, None)
    print("[GL-ROWLEN] %s" % ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

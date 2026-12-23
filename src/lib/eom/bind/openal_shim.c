/*
 * src/lib/bind/openal_shim.c - OpenAL (libopenal.so.1) shim for ElfOnMac.
 *
 * Every entry point packs its arguments into the register block expected by
 * the host ABI (x0-x7 for integers/pointers, d0-d7 for floats) and calls the
 * host OpenAL module through EOM_OPENAL_SYSCALL. Return values come back in
 * the same block (i[0] = x0, f[0] = d0).
 */
#include "eom/bind/common.h"
#include "eom/openal_bridge.h"

typedef char ALboolean;
typedef char ALchar;
typedef int ALint;
typedef unsigned int ALuint;
typedef int ALsizei;
typedef int ALenum;
typedef float ALfloat;
typedef double ALdouble;
typedef void ALvoid;

typedef struct ALCdevice ALCdevice;
typedef struct ALCcontext ALCcontext;
typedef int ALCenum;
typedef int ALCint;
typedef char ALCboolean;
typedef char ALCchar;
typedef int ALCsizei;
typedef unsigned int ALCuint;
typedef void ALCvoid;

static s64 oal_call(const char *name, eom_openal_block_t *b) {
  return mod_sys6(EOM_OPENAL_SYSCALL, (s64)(u64)name, (s64)(u64)b, 0, 0, 0, 0);
}

static u64 oal_f32_bits(float v) {
  union { float f; u32 u; } t;
  t.f = v;
  return (u64)t.u;
}
static float oal_f32_ret(u64 bits) {
  union { float f; u32 u; } t;
  t.u = (u32)bits;
  return t.f;
}
static double oal_f64_ret(u64 bits) {
  union { double d; u64 u; } t;
  t.u = bits;
  return t.d;
}

#define OAL_BLOCK eom_openal_block_t b; mod_zero(&b, sizeof b)
#define I(n, v) b.i[n] = (u64)(v)
#define F(n, v) b.f[n] = oal_f32_bits(v)
#define OAL_VOID(fn, params, pack) \
  void fn params { OAL_BLOCK; pack; oal_call(#fn, &b); } OAL_PROC(fn)
#define OAL_RET(fn, type, params, pack, ret) \
  type fn params { OAL_BLOCK; pack; oal_call(#fn, &b); return ret; } OAL_PROC(fn)

/* alGetProcAddress/alcGetProcAddress resolve against the entries this shim
 * really exports (host pointers are not callable from the guest). */
typedef struct { const char *name; void *fn; } oal_proc_entry;
#define OAL_PROC(fn) \
  static const oal_proc_entry oal_entry_##fn \
      __attribute__((used, section("oal_procs"))) = { #fn, (void *)fn };
extern const oal_proc_entry __start_oal_procs[], __stop_oal_procs[];
static void *oal_proc_lookup(const char *name) {
  if (!name)
    return 0;
  for (const oal_proc_entry *e = __start_oal_procs; e < __stop_oal_procs; e++) {
    const char *a = e->name, *c = name;
    while (*a && *a == *c) { a++; c++; }
    if (*a == *c)
      return e->fn;
  }
  return 0;
}

/* ---- AL core ------------------------------------------------------- */
OAL_VOID(alEnable, (ALenum capability), (I(0, capability)))
OAL_VOID(alDisable, (ALenum capability), (I(0, capability)))
OAL_RET(alIsEnabled, ALboolean, (ALenum capability), (I(0, capability)),
        (ALboolean)b.i[0])
OAL_RET(alGetString, const ALchar *, (ALenum param), (I(0, param)),
        (const ALchar *)(u64)b.i[0])
OAL_VOID(alGetBooleanv, (ALenum param, ALboolean *data), (I(0, param), I(1, data)))
OAL_VOID(alGetIntegerv, (ALenum param, ALint *data), (I(0, param), I(1, data)))
OAL_VOID(alGetFloatv, (ALenum param, ALfloat *data), (I(0, param), I(1, data)))
OAL_VOID(alGetDoublev, (ALenum param, ALdouble *data), (I(0, param), I(1, data)))
OAL_RET(alGetBoolean, ALboolean, (ALenum param), (I(0, param)), (ALboolean)b.i[0])
OAL_RET(alGetInteger, ALint, (ALenum param), (I(0, param)), (ALint)b.i[0])
OAL_RET(alGetFloat, ALfloat, (ALenum param), (I(0, param)), oal_f32_ret(b.f[0]))
OAL_RET(alGetDouble, ALdouble, (ALenum param), (I(0, param)), oal_f64_ret(b.f[0]))
OAL_RET(alGetError, ALenum, (void), ((void)0), (ALenum)b.i[0])
OAL_RET(alIsExtensionPresent, ALboolean, (const ALchar *extname), (I(0, extname)),
        (ALboolean)b.i[0])
void *alGetProcAddress(const ALchar *fname) { return oal_proc_lookup(fname); }
OAL_RET(alGetEnumValue, ALenum, (const ALchar *ename), (I(0, ename)), (ALenum)b.i[0])

OAL_VOID(alListenerf, (ALenum param, ALfloat value), (I(0, param), F(0, value)))
OAL_VOID(alListener3f, (ALenum param, ALfloat v1, ALfloat v2, ALfloat v3),
         (I(0, param), F(0, v1), F(1, v2), F(2, v3)))
OAL_VOID(alListenerfv, (ALenum param, const ALfloat *values),
         (I(0, param), I(1, values)))
OAL_VOID(alListeneri, (ALenum param, ALint value), (I(0, param), I(1, value)))
OAL_VOID(alListener3i, (ALenum param, ALint v1, ALint v2, ALint v3),
         (I(0, param), I(1, v1), I(2, v2), I(3, v3)))
OAL_VOID(alListeneriv, (ALenum param, const ALint *values),
         (I(0, param), I(1, values)))
OAL_VOID(alGetListenerf, (ALenum param, ALfloat *value), (I(0, param), I(1, value)))
OAL_VOID(alGetListener3f, (ALenum param, ALfloat *v1, ALfloat *v2, ALfloat *v3),
         (I(0, param), I(1, v1), I(2, v2), I(3, v3)))
OAL_VOID(alGetListenerfv, (ALenum param, ALfloat *values),
         (I(0, param), I(1, values)))
OAL_VOID(alGetListeneri, (ALenum param, ALint *value), (I(0, param), I(1, value)))
OAL_VOID(alGetListener3i, (ALenum param, ALint *v1, ALint *v2, ALint *v3),
         (I(0, param), I(1, v1), I(2, v2), I(3, v3)))
OAL_VOID(alGetListeneriv, (ALenum param, ALint *values),
         (I(0, param), I(1, values)))

OAL_VOID(alGenSources, (ALsizei n, ALuint *sources), (I(0, n), I(1, sources)))
OAL_VOID(alDeleteSources, (ALsizei n, const ALuint *sources), (I(0, n), I(1, sources)))
OAL_RET(alIsSource, ALboolean, (ALuint sid), (I(0, sid)), (ALboolean)b.i[0])
OAL_VOID(alSourcef, (ALuint sid, ALenum param, ALfloat value),
         (I(0, sid), I(1, param), F(0, value)))
OAL_VOID(alSource3f, (ALuint sid, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3),
         (I(0, sid), I(1, param), F(0, v1), F(1, v2), F(2, v3)))
OAL_VOID(alSourcefv, (ALuint sid, ALenum param, const ALfloat *values),
         (I(0, sid), I(1, param), I(2, values)))
OAL_VOID(alSourcei, (ALuint sid, ALenum param, ALint value),
         (I(0, sid), I(1, param), I(2, value)))
OAL_VOID(alSource3i, (ALuint sid, ALenum param, ALint v1, ALint v2, ALint v3),
         (I(0, sid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alSourceiv, (ALuint sid, ALenum param, const ALint *values),
         (I(0, sid), I(1, param), I(2, values)))
OAL_VOID(alGetSourcef, (ALuint sid, ALenum param, ALfloat *value),
         (I(0, sid), I(1, param), I(2, value)))
OAL_VOID(alGetSource3f, (ALuint sid, ALenum param, ALfloat *v1, ALfloat *v2, ALfloat *v3),
         (I(0, sid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alGetSourcefv, (ALuint sid, ALenum param, ALfloat *values),
         (I(0, sid), I(1, param), I(2, values)))
OAL_VOID(alGetSourcei, (ALuint sid, ALenum param, ALint *value),
         (I(0, sid), I(1, param), I(2, value)))
OAL_VOID(alGetSource3i, (ALuint sid, ALenum param, ALint *v1, ALint *v2, ALint *v3),
         (I(0, sid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alGetSourceiv, (ALuint sid, ALenum param, ALint *values),
         (I(0, sid), I(1, param), I(2, values)))
OAL_VOID(alSourcePlayv, (ALsizei ns, const ALuint *sids), (I(0, ns), I(1, sids)))
OAL_VOID(alSourceStopv, (ALsizei ns, const ALuint *sids), (I(0, ns), I(1, sids)))
OAL_VOID(alSourceRewindv, (ALsizei ns, const ALuint *sids), (I(0, ns), I(1, sids)))
OAL_VOID(alSourcePausev, (ALsizei ns, const ALuint *sids), (I(0, ns), I(1, sids)))
OAL_VOID(alSourcePlay, (ALuint sid), (I(0, sid)))
OAL_VOID(alSourceStop, (ALuint sid), (I(0, sid)))
OAL_VOID(alSourceRewind, (ALuint sid), (I(0, sid)))
OAL_VOID(alSourcePause, (ALuint sid), (I(0, sid)))
OAL_VOID(alSourceQueueBuffers, (ALuint sid, ALsizei n, const ALuint *bids),
         (I(0, sid), I(1, n), I(2, bids)))
OAL_VOID(alSourceUnqueueBuffers, (ALuint sid, ALsizei n, ALuint *bids),
         (I(0, sid), I(1, n), I(2, bids)))

OAL_VOID(alGenBuffers, (ALsizei n, ALuint *buffers), (I(0, n), I(1, buffers)))
OAL_VOID(alDeleteBuffers, (ALsizei n, const ALuint *buffers), (I(0, n), I(1, buffers)))
OAL_RET(alIsBuffer, ALboolean, (ALuint bid), (I(0, bid)), (ALboolean)b.i[0])
OAL_VOID(alBufferData,
         (ALuint bid, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq),
         (I(0, bid), I(1, format), I(2, data), I(3, size), I(4, freq)))
OAL_VOID(alBufferf, (ALuint bid, ALenum param, ALfloat value),
         (I(0, bid), I(1, param), F(0, value)))
OAL_VOID(alBuffer3f, (ALuint bid, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3),
         (I(0, bid), I(1, param), F(0, v1), F(1, v2), F(2, v3)))
OAL_VOID(alBufferfv, (ALuint bid, ALenum param, const ALfloat *values),
         (I(0, bid), I(1, param), I(2, values)))
OAL_VOID(alBufferi, (ALuint bid, ALenum param, ALint value),
         (I(0, bid), I(1, param), I(2, value)))
OAL_VOID(alBuffer3i, (ALuint bid, ALenum param, ALint v1, ALint v2, ALint v3),
         (I(0, bid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alBufferiv, (ALuint bid, ALenum param, const ALint *values),
         (I(0, bid), I(1, param), I(2, values)))
OAL_VOID(alGetBufferf, (ALuint bid, ALenum param, ALfloat *value),
         (I(0, bid), I(1, param), I(2, value)))
OAL_VOID(alGetBuffer3f, (ALuint bid, ALenum param, ALfloat *v1, ALfloat *v2, ALfloat *v3),
         (I(0, bid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alGetBufferfv, (ALuint bid, ALenum param, ALfloat *values),
         (I(0, bid), I(1, param), I(2, values)))
OAL_VOID(alGetBufferi, (ALuint bid, ALenum param, ALint *value),
         (I(0, bid), I(1, param), I(2, value)))
OAL_VOID(alGetBuffer3i, (ALuint bid, ALenum param, ALint *v1, ALint *v2, ALint *v3),
         (I(0, bid), I(1, param), I(2, v1), I(3, v2), I(4, v3)))
OAL_VOID(alGetBufferiv, (ALuint bid, ALenum param, ALint *values),
         (I(0, bid), I(1, param), I(2, values)))

OAL_VOID(alDopplerFactor, (ALfloat value), (F(0, value)))
OAL_VOID(alDopplerVelocity, (ALfloat value), (F(0, value)))
OAL_VOID(alSpeedOfSound, (ALfloat value), (F(0, value)))
OAL_VOID(alDistanceModel, (ALenum distanceModel), (I(0, distanceModel)))

/* ---- ALC ----------------------------------------------------------- */
OAL_RET(alcCreateContext, ALCcontext *,
        (ALCdevice *device, const ALCint *attrlist),
        (I(0, device), I(1, attrlist)), (ALCcontext *)(u64)b.i[0])
OAL_RET(alcMakeContextCurrent, ALCboolean, (ALCcontext *context), (I(0, context)),
        (ALCboolean)b.i[0])
OAL_VOID(alcProcessContext, (ALCcontext *context), (I(0, context)))
OAL_VOID(alcSuspendContext, (ALCcontext *context), (I(0, context)))
OAL_VOID(alcDestroyContext, (ALCcontext *context), (I(0, context)))
OAL_RET(alcGetCurrentContext, ALCcontext *, (void), ((void)0), (ALCcontext *)(u64)b.i[0])
OAL_RET(alcGetContextsDevice, ALCdevice *, (ALCcontext *context), (I(0, context)),
        (ALCdevice *)(u64)b.i[0])
OAL_RET(alcOpenDevice, ALCdevice *, (const ALCchar *devicename), (I(0, devicename)),
        (ALCdevice *)(u64)b.i[0])
OAL_RET(alcCloseDevice, ALCboolean, (ALCdevice *device), (I(0, device)),
        (ALCboolean)b.i[0])
OAL_RET(alcGetError, ALCenum, (ALCdevice *device), (I(0, device)), (ALCenum)b.i[0])
OAL_RET(alcIsExtensionPresent, ALCboolean,
        (ALCdevice *device, const ALCchar *extname),
        (I(0, device), I(1, extname)), (ALCboolean)b.i[0])
void *alcGetProcAddress(ALCdevice *device, const ALCchar *funcname) {
  (void)device;
  return oal_proc_lookup(funcname);
}
OAL_RET(alcGetEnumValue, ALCenum, (ALCdevice *device, const ALCchar *enumname),
        (I(0, device), I(1, enumname)), (ALCenum)b.i[0])
OAL_RET(alcGetString, const ALCchar *, (ALCdevice *device, ALCenum param),
        (I(0, device), I(1, param)), (const ALCchar *)(u64)b.i[0])
OAL_VOID(alcGetIntegerv,
         (ALCdevice *device, ALCenum param, ALCsizei size, ALCint *values),
         (I(0, device), I(1, param), I(2, size), I(3, values)))
OAL_RET(alcCaptureOpenDevice, ALCdevice *,
        (const ALCchar *devicename, ALCuint frequency, ALCenum format, ALCsizei buffersize),
        (I(0, devicename), I(1, frequency), I(2, format), I(3, buffersize)),
        (ALCdevice *)(u64)b.i[0])
OAL_RET(alcCaptureCloseDevice, ALCboolean, (ALCdevice *device), (I(0, device)),
        (ALCboolean)b.i[0])
OAL_VOID(alcCaptureStart, (ALCdevice *device), (I(0, device)))
OAL_VOID(alcCaptureStop, (ALCdevice *device), (I(0, device)))
OAL_VOID(alcCaptureSamples, (ALCdevice *device, ALCvoid *buffer, ALCsizei samples),
         (I(0, device), I(1, buffer), I(2, samples)))

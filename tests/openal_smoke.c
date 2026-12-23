/*
 * tests/openal_smoke.c - guest smoke test for the ElfOnMac OpenAL shim.
 *
 * Built for Linux AArch64 against libopenal.so.1 (src/lib/eom/bind/openal_shim.c)
 * and run under `ElfOnMac --gpu`, which exposes the shim directory through
 * LD_LIBRARY_PATH. No OpenAL headers are needed from the guest rootfs.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef unsigned int ALuint;
typedef int ALint;
typedef int ALenum;
typedef int ALsizei;
typedef float ALfloat;
typedef char ALboolean;
typedef void ALvoid;
typedef struct ALCdevice ALCdevice;
typedef struct ALCcontext ALCcontext;
typedef char ALCboolean;
typedef int ALCenum;
typedef int ALCint;

#define AL_VERSION 0xB002
#define AL_VENDOR 0xB001
#define AL_RENDERER 0xB003
#define AL_EXTENSIONS 0xB004
#define ALC_EXTENSIONS 0x1006
#define ALC_ATTRIBUTES_SIZE 0x1002
#define ALC_FREQUENCY 0x1007
#define ALC_MONO_SOURCES 0x1010
#define ALC_STEREO_SOURCES 0x1011
#define AL_NO_ERROR 0
#define AL_BUFFER 0x1009
#define AL_GAIN 0x100A
#define AL_SOURCE_STATE 0x1010
#define AL_PLAYING 0x1012
#define AL_SEC_OFFSET 0x1024
#define AL_FORMAT_MONO16 0x1101
#define AL_POSITION 0x1004
#define AL_NONE 0

extern ALCdevice *alcOpenDevice(const char *);
extern ALCboolean alcCloseDevice(ALCdevice *);
extern ALCcontext *alcCreateContext(ALCdevice *, const ALCint *);
extern ALCboolean alcMakeContextCurrent(ALCcontext *);
extern void alcDestroyContext(ALCcontext *);
extern const char *alcGetString(ALCdevice *, ALCenum);
extern void alcGetIntegerv(ALCdevice *, ALCenum, int, ALCint *);
extern const char *alGetString(ALenum);
extern ALenum alGetError(void);
extern void alGenBuffers(ALsizei, ALuint *);
extern void alDeleteBuffers(ALsizei, const ALuint *);
extern void alBufferData(ALuint, ALenum, const ALvoid *, ALsizei, ALsizei);
extern void alGenSources(ALsizei, ALuint *);
extern void alDeleteSources(ALsizei, const ALuint *);
extern void alSourcei(ALuint, ALenum, ALint);
extern void alSourcef(ALuint, ALenum, ALfloat);
extern void alSourcePlay(ALuint);
extern void alSourceStop(ALuint);
extern void alGetSourcei(ALuint, ALenum, ALint *);
extern void alGetSourcef(ALuint, ALenum, ALfloat *);
extern void alListenerf(ALenum, ALfloat);
extern void alGetListenerf(ALenum, ALfloat *);
extern void alGetListenerfv(ALenum, ALfloat *);
extern void alDistanceModel(ALenum);
extern void *alGetProcAddress(const char *);

static int failures;
static const char *safe(const char *s) { return s ? s : "(null)"; }
#define CHECK(cond, what)                                                    \
  do {                                                                       \
    if (cond)                                                                \
      printf("PASS %s\n", what);                                              \
    else {                                                                   \
      printf("FAIL %s\n", what);                                              \
      failures++;                                                            \
    }                                                                        \
  } while (0)

int main(void) {
  ALCdevice *dev = alcOpenDevice(NULL);
  CHECK(dev != NULL, "alcOpenDevice");
  if (!dev)
    return 1;

  ALCcontext *ctx = alcCreateContext(dev, NULL);
  CHECK(ctx != NULL, "alcCreateContext");
  CHECK(alcMakeContextCurrent(ctx), "alcMakeContextCurrent");

  const char *version = alGetString(AL_VERSION);
  printf("AL_VERSION=%s\n", safe(version));
  CHECK(version != NULL && strstr(version, "1.1") != NULL, "alGetString(AL_VERSION)");
  const char *vendor = alGetString(AL_VENDOR);
  printf("AL_VENDOR=%s\n", safe(vendor));
  CHECK(vendor != NULL && strstr(vendor, "Apple") != NULL, "AL vendor is Apple's");
  printf("AL_RENDERER=%s\n", safe(alGetString(AL_RENDERER)));
  const char *al_ext = alGetString(AL_EXTENSIONS);
  printf("AL_EXTENSIONS=%s\n", safe(al_ext));
  CHECK(al_ext != NULL && strstr(al_ext, "AL_EXT_OFFSET") != NULL,
        "AL extension list is Apple's set");
  printf("ALC_DEFAULT_DEVICE=%s\n", safe(alcGetString(NULL, 0x1005)));
  CHECK(alGetError() == AL_NO_ERROR, "alGetError after context");

  ALCint alc_major = -1, alc_minor = -1;
  alcGetIntegerv(dev, 0x1000, 1, &alc_major); /* ALC_MAJOR_VERSION */
  alcGetIntegerv(dev, 0x1001, 1, &alc_minor); /* ALC_MINOR_VERSION */
  printf("alc version=%d.%d\n", alc_major, alc_minor);
  CHECK(alc_major == 1 && alc_minor == 1, "alcGetIntegerv(ALC_MAJOR/MINOR_VERSION)");
  const char *alc_ext = alcGetString(dev, ALC_EXTENSIONS);
  printf("ALC_EXTENSIONS=%s\n", safe(alc_ext));
  CHECK(alc_ext != NULL && strstr(alc_ext, "ALC_EXT_CAPTURE") != NULL,
        "ALC extension list is Apple's set");
  /* Apple's OpenAL 1.1 reports zero device attributes and leaves the
   * ALC_FREQUENCY / source-count buffers untouched. openal-info prints its
   * own fallbacks (0 Hz, 0xFEFEFEFE); they are not ElfOnMac capabilities. */
  ALCint attributes = -1, frequency = -1, mono = -1, stereo = -1;
  alcGetIntegerv(dev, ALC_ATTRIBUTES_SIZE, 1, &attributes);
  alcGetIntegerv(dev, ALC_FREQUENCY, 1, &frequency);
  alcGetIntegerv(dev, ALC_MONO_SOURCES, 1, &mono);
  alcGetIntegerv(dev, ALC_STEREO_SOURCES, 1, &stereo);
  printf("device attributes=%d frequency=%d mono sources=%d stereo sources=%d\n",
         attributes, frequency, mono, stereo);
  CHECK(attributes == 0 && frequency == -1 && mono == -1 && stereo == -1,
        "Apple OpenAL reports no device attributes (buffers untouched)");

  ALfloat position[3] = {-1.0f, -1.0f, -1.0f};
  alGetListenerfv(AL_POSITION, position);
  printf("listener position=%.1f,%.1f,%.1f\n", (double)position[0],
         (double)position[1], (double)position[2]);
  CHECK(position[0] != -1.0f, "alGetListenerfv(AL_POSITION)");
  CHECK(alGetError() == AL_NO_ERROR, "alGetError after gets");

  /* 200 ms of a mono square wave, 16-bit 8 kHz. */
  short pcm[1600];
  for (int i = 0; i < 1600; i++)
    pcm[i] = ((i / 9) & 1) ? 3000 : -3000;
  ALuint buffer = 0;
  alGenBuffers(1, &buffer);
  CHECK(buffer != 0, "alGenBuffers");
  alBufferData(buffer, AL_FORMAT_MONO16, pcm, (ALsizei)sizeof(pcm), 8000);

  ALuint source = 0;
  alGenSources(1, &source);
  CHECK(source != 0, "alGenSources");
  alSourcei(source, AL_BUFFER, (ALint)buffer);
  alSourcef(source, AL_GAIN, 0.05f);
  alListenerf(AL_GAIN, 0.05f);
  alDistanceModel(AL_NONE);
  CHECK(alGetError() == AL_NO_ERROR, "buffer/source setup");

  ALint bound = 0;
  alGetSourcei(source, AL_BUFFER, &bound);
  CHECK(bound == (ALint)buffer, "alGetSourcei(AL_BUFFER)");

  alSourcePlay(source);
  usleep(50000);
  ALint state = 0;
  alGetSourcei(source, AL_SOURCE_STATE, &state);
  printf("source state=%#x\n", state);
  CHECK(state == AL_PLAYING, "alGetSourcei(AL_SOURCE_STATE) == AL_PLAYING");
  ALfloat offset = -1.0f;
  alGetSourcef(source, AL_SEC_OFFSET, &offset);
  printf("source offset=%.3f\n", (double)offset);
  CHECK(offset >= 0.0f, "alGetSourcef(AL_SEC_OFFSET)");

  ALfloat gain = -1.0f;
  alGetListenerf(AL_GAIN, &gain);
  printf("listener gain=%.3f\n", (double)gain);
  CHECK(gain > 0.0f && gain < 0.1f, "alGetListenerf(AL_GAIN)");

  CHECK(alGetProcAddress("alSourcef") != NULL, "alGetProcAddress(alSourcef)");
  CHECK(alGetProcAddress("alGenEffects") == NULL,
        "alGetProcAddress unknown extension is NULL");

  alSourceStop(source);
  alDeleteSources(1, &source);
  alDeleteBuffers(1, &buffer);
  CHECK(alGetError() == AL_NO_ERROR, "cleanup");

  alcMakeContextCurrent(NULL);
  alcDestroyContext(ctx);
  alcCloseDevice(dev);
  printf("%s failures=%d\n", failures ? "RESULT: FAIL" : "RESULT: PASS", failures);
  return failures ? 1 : 0;
}

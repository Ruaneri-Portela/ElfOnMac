/* Device-free deterministic mock. Never installed. */
#include "src/lib/bind/audio/openal_bridge.h"
static float last_value;
static int device_token;
void alEnable(int cap) { (void)cap; }
void alDisable(int cap) { (void)cap; }
char alIsEnabled(int cap) { (void)cap; return 0; }
const char * alGetString(int param) { return param == 0xB004 ? "AL_EXT_FLOAT32 AL_SOFT_callback_buffer" : "mock"; }
void alGetBooleanv(int param, char *values) { (void)param; (void)values; }
char alGetBoolean(int param) { (void)param; return 0; }
void alGetIntegerv(int param, int *values) { (void)param; (void)values; }
int alGetInteger(int param) { (void)param; return 0; }
void alGetFloatv(int param, float *values) { (void)param; (void)values; }
float alGetFloat(int param) { return param == 123 ? 0.75f : 0.0f; }
void alGetDoublev(int param, double *values) { (void)param; (void)values; }
double alGetDouble(int param) { return param == 123 ? 0.125 : 0.0; }
int alGetError(void) {  return 0; }
char alIsExtensionPresent(const char *name) { return name != 0; }
void * alGetProcAddress(const char *name) { (void)name; return 0; }
int alGetEnumValue(const char *name) { (void)name; return 0; }
void alListenerf(int param, float value) { (void)param; (void)value; }
void alListener3f(int param, float x, float y, float z) { (void)param; last_value = x + y + z; }
void alListenerfv(int param, const float *values) { (void)param; (void)values; }
void alGetListenerf(int param, float *value) { (void)param; *value = last_value; }
void alGetListener3f(int param, float *x, float *y, float *z) { (void)param; (void)x; (void)y; (void)z; }
void alGetListenerfv(int param, float *values) { (void)param; (void)values; }
void alSourcef(unsigned object, int param, float value) { (void)object; (void)param; (void)value; }
void alSource3f(unsigned object, int param, float x, float y, float z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alSourcefv(unsigned object, int param, const float *values) { (void)object; (void)param; (void)values; }
void alGetSourcef(unsigned object, int param, float *value) { (void)object; (void)param; (void)value; }
void alGetSource3f(unsigned object, int param, float *x, float *y, float *z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alGetSourcefv(unsigned object, int param, float *values) { (void)object; (void)param; (void)values; }
void alBufferf(unsigned object, int param, float value) { (void)object; (void)param; (void)value; }
void alBuffer3f(unsigned object, int param, float x, float y, float z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alBufferfv(unsigned object, int param, const float *values) { (void)object; (void)param; (void)values; }
void alGetBufferf(unsigned object, int param, float *value) { (void)object; (void)param; (void)value; }
void alGetBuffer3f(unsigned object, int param, float *x, float *y, float *z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alGetBufferfv(unsigned object, int param, float *values) { (void)object; (void)param; (void)values; }
void alListeneri(int param, int value) { (void)param; (void)value; }
void alListener3i(int param, int x, int y, int z) { (void)param; (void)x; (void)y; (void)z; }
void alListeneriv(int param, const int *values) { (void)param; (void)values; }
void alGetListeneri(int param, int *value) { (void)param; (void)value; }
void alGetListener3i(int param, int *x, int *y, int *z) { (void)param; (void)x; (void)y; (void)z; }
void alGetListeneriv(int param, int *values) { (void)param; (void)values; }
void alSourcei(unsigned object, int param, int value) { (void)object; (void)param; (void)value; }
void alSource3i(unsigned object, int param, int x, int y, int z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alSourceiv(unsigned object, int param, const int *values) { (void)object; (void)param; (void)values; }
void alGetSourcei(unsigned object, int param, int *value) { (void)object; (void)param; (void)value; }
void alGetSource3i(unsigned object, int param, int *x, int *y, int *z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alGetSourceiv(unsigned object, int param, int *values) { (void)object; (void)param; (void)values; }
void alBufferi(unsigned object, int param, int value) { (void)object; (void)param; (void)value; }
void alBuffer3i(unsigned object, int param, int x, int y, int z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alBufferiv(unsigned object, int param, const int *values) { (void)object; (void)param; (void)values; }
void alGetBufferi(unsigned object, int param, int *value) { (void)object; (void)param; (void)value; }
void alGetBuffer3i(unsigned object, int param, int *x, int *y, int *z) { (void)object; (void)param; (void)x; (void)y; (void)z; }
void alGetBufferiv(unsigned object, int param, int *values) { (void)object; (void)param; (void)values; }
void alGenSources(int count, unsigned *objects) { (void)count; (void)objects; }
void alDeleteSources(int count, const unsigned *objects) { (void)count; (void)objects; }
char alIsSource(unsigned object) { (void)object; return 0; }
void alGenBuffers(int count, unsigned *objects) { (void)count; (void)objects; }
void alDeleteBuffers(int count, const unsigned *objects) { (void)count; (void)objects; }
char alIsBuffer(unsigned object) { (void)object; return 0; }
void alSourcePlay(unsigned source) { (void)source; }
void alSourcePlayv(int count, const unsigned *sources) { (void)count; (void)sources; }
void alSourceStop(unsigned source) { (void)source; }
void alSourceStopv(int count, const unsigned *sources) { (void)count; (void)sources; }
void alSourceRewind(unsigned source) { (void)source; }
void alSourceRewindv(int count, const unsigned *sources) { (void)count; (void)sources; }
void alSourcePause(unsigned source) { (void)source; }
void alSourcePausev(int count, const unsigned *sources) { (void)count; (void)sources; }
void alSourceQueueBuffers(unsigned source, int count, const unsigned *buffers) { (void)source; (void)count; (void)buffers; }
void alSourceUnqueueBuffers(unsigned source, int count, unsigned *buffers) { (void)source; (void)count; (void)buffers; }
void alBufferData(unsigned buffer, int format, const void *data, int size, int frequency) { (void)buffer; (void)format; (void)data; (void)size; (void)frequency; }
void alDopplerFactor(float value) { (void)value; }
void alDopplerVelocity(float value) { (void)value; }
void alSpeedOfSound(float value) { (void)value; }
void alDistanceModel(int model) { (void)model; }
Context * alcCreateContext(Device *device, const int *attributes) { (void)device; (void)attributes; return 0; }
char alcMakeContextCurrent(Context *context) { (void)context; return 0; }
void alcProcessContext(Context *context) { (void)context; }
void alcSuspendContext(Context *context) { (void)context; }
void alcDestroyContext(Context *context) { (void)context; }
Context * alcGetCurrentContext(void) {  return 0; }
Device * alcGetContextsDevice(Context *context) { (void)context; return 0; }
Device * alcOpenDevice(const char *name) { (void)name; return (Device *)&device_token; }
char alcCloseDevice(Device *device) { return device == (Device *)&device_token; }
int alcGetError(Device *device) { (void)device; return 0; }
char alcIsExtensionPresent(Device *device, const char *name) { (void)device; return name != 0; }
void * alcGetProcAddress(Device *device, const char *name) { (void)device; (void)name; return 0; }
int alcGetEnumValue(Device *device, const char *name) { (void)device; (void)name; return 0; }
const char * alcGetString(Device *device, int param) { (void)device; return param == 0x1006 ? "ALC_EXT_EFX ALC_EXT_thread_local_context ALC_SOFT_loopback ALC_SOFT_events" : "mock"; }
void alcGetIntegerv(Device *device, int param, int size, int *values) { (void)device; (void)param; (void)size; (void)values; }
Device * alcCaptureOpenDevice(const char *name, unsigned frequency, int format, int size) { (void)name; (void)frequency; (void)format; (void)size; return 0; }
char alcCaptureCloseDevice(Device *device) { (void)device; return 0; }
void alcCaptureStart(Device *device) { (void)device; }
void alcCaptureStop(Device *device) { (void)device; }
void alcCaptureSamples(Device *device, void *buffer, int samples) { (void)device; (void)buffer; (void)samples; }
void alGenEffects(int count, unsigned *objects) { (void)count; (void)objects; }
void alDeleteEffects(int count, const unsigned *objects) { (void)count; (void)objects; }
char alIsEffect(unsigned object) { (void)object; return 0; }
void alEffectf(unsigned object, int param, float value) { (void)object; (void)param; (void)value; }
void alEffectfv(unsigned object, int param, const float *values) { (void)object; (void)param; (void)values; }
void alGetEffectf(unsigned object, int param, float *value) { (void)object; (void)param; (void)value; }
void alGetEffectfv(unsigned object, int param, float *values) { (void)object; (void)param; (void)values; }
void alEffecti(unsigned object, int param, int value) { (void)object; (void)param; (void)value; }
void alEffectiv(unsigned object, int param, const int *values) { (void)object; (void)param; (void)values; }
void alGetEffecti(unsigned object, int param, int *value) { (void)object; (void)param; (void)value; }
void alGetEffectiv(unsigned object, int param, int *values) { (void)object; (void)param; (void)values; }
void alGenFilters(int count, unsigned *objects) { (void)count; (void)objects; }
void alDeleteFilters(int count, const unsigned *objects) { (void)count; (void)objects; }
char alIsFilter(unsigned object) { (void)object; return 0; }
void alFilterf(unsigned object, int param, float value) { (void)object; (void)param; (void)value; }
void alFilterfv(unsigned object, int param, const float *values) { (void)object; (void)param; (void)values; }
void alGetFilterf(unsigned object, int param, float *value) { (void)object; (void)param; (void)value; }
void alGetFilterfv(unsigned object, int param, float *values) { (void)object; (void)param; (void)values; }
void alFilteri(unsigned object, int param, int value) { (void)object; (void)param; (void)value; }
void alFilteriv(unsigned object, int param, const int *values) { (void)object; (void)param; (void)values; }
void alGetFilteri(unsigned object, int param, int *value) { (void)object; (void)param; (void)value; }
void alGetFilteriv(unsigned object, int param, int *values) { (void)object; (void)param; (void)values; }
void alGenAuxiliaryEffectSlots(int count, unsigned *objects) { (void)count; (void)objects; }
void alDeleteAuxiliaryEffectSlots(int count, const unsigned *objects) { (void)count; (void)objects; }
char alIsAuxiliaryEffectSlot(unsigned object) { (void)object; return 0; }
void alAuxiliaryEffectSlotf(unsigned object, int param, float value) { (void)object; (void)param; (void)value; }
void alAuxiliaryEffectSlotfv(unsigned object, int param, const float *values) { (void)object; (void)param; (void)values; }
void alGetAuxiliaryEffectSlotf(unsigned object, int param, float *value) { (void)object; (void)param; (void)value; }
void alGetAuxiliaryEffectSlotfv(unsigned object, int param, float *values) { (void)object; (void)param; (void)values; }
void alAuxiliaryEffectSloti(unsigned object, int param, int value) { (void)object; (void)param; (void)value; }
void alAuxiliaryEffectSlotiv(unsigned object, int param, const int *values) { (void)object; (void)param; (void)values; }
void alGetAuxiliaryEffectSloti(unsigned object, int param, int *value) { (void)object; (void)param; (void)value; }
void alGetAuxiliaryEffectSlotiv(unsigned object, int param, int *values) { (void)object; (void)param; (void)values; }
char alcSetThreadContext(Context *context) { (void)context; return 0; }
Context * alcGetThreadContext(void) {  return 0; }
Device * alcLoopbackOpenDeviceSOFT(const char *name) { (void)name; return 0; }
char alcIsRenderFormatSupportedSOFT(Device *device, int frequency, int channels, int type) { (void)device; (void)frequency; (void)channels; (void)type; return 0; }
void alcRenderSamplesSOFT(Device *device, void *buffer, int samples) { (void)device; (void)buffer; (void)samples; }

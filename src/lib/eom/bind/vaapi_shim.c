/* libva driver for the native ElfOnMac VideoToolbox bridge. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <va/va_backend.h>
#include <va/va_backend_vpp.h>
#include <va/va_drmcommon.h>
#include <va/va_enc_h264.h>
#include <va/va_enc_hevc.h>
#include <va/va_enc_vp9.h>
#include <va/va_enc_av1.h>
#include <va/va_enc_jpeg.h>

#include "eom/bind/common.h"
#include "eom/guest_drm.h"
#include "eom/bind/vaapi_av1.h"
#include "eom/bind/vaapi_h264.h"
#include "eom/bind/vaapi_hevc.h"
#include "eom/bind/vaapi_jpeg.h"
#include "eom/bind/vaapi_vp9.h"
#include "eom/video_bridge.h"
#include "eom/x11_present.h"
#include <X11/Xutil.h>

static int shim_debug(void) { return getenv("EOM_VAAPI_SHIM_DEBUG") != NULL; }
static int g_prime_live;
#define SHIM_DBG(...)                                                                              \
  do {                                                                                             \
    if (shim_debug())                                                                              \
      fprintf(stderr, "[VAAPI] " __VA_ARGS__);                                                      \
  } while (0)

enum { MAX_OBJECTS = 512, MAX_DIMENSION = 4096 };
enum object_kind { SURFACE = 1, BUFFER, IMAGE, CONTEXT, CONFIG };
static const VAProfile va_profiles[] = {
    [0] = VAProfileNone,
    [EOM_VIDEO_H264_MAIN] = VAProfileH264Main,
    [EOM_VIDEO_H264_BASELINE] = VAProfileH264ConstrainedBaseline,
    [EOM_VIDEO_H264_HIGH] = VAProfileH264High,
    [EOM_VIDEO_HEVC_MAIN] = VAProfileHEVCMain,
    [EOM_VIDEO_VP9_PROFILE_0] = VAProfileVP9Profile0,
    [EOM_VIDEO_AV1_PROFILE_0] = VAProfileAV1Profile0,
    [EOM_VIDEO_JPEG_BASELINE] = VAProfileJPEGBaseline,
};
enum { PROFILE_COUNT = sizeof(va_profiles) / sizeof(va_profiles[0]) };

struct object {
  unsigned id;
  enum object_kind kind;
  union {
    struct {
      VAEntrypoint entrypoint;
      enum eom_video_profile profile;
      unsigned rate_control;
    } config;
    struct {
      unsigned width, height;
      unsigned format; /* VA_RT_FORMAT_YUV420 (NV12) or VA_RT_FORMAT_YUV420_10 (P010) */
      uint8_t *pixels;
      unsigned native_registered, derived_buffers;
      int export_fd; /* DRM PRIME descriptor, -1 when not exported */
      uint64_t export_token;
    };
    struct {
      VABufferType type;
      unsigned size, elements, allocated;
      int owns_bytes;
      VASurfaceID derived_surface; /* zero for ordinary buffers */
      VAContextID context;
      void *bytes;
      VACodedBufferSegment segment;
      /* vaAcquireBufferHandle state: the descriptor fd handed to the guest and
       * the buffer id that owns it (the tracked handle). */
      int prime_fd;
      uint64_t prime_handle;
    } buffer;
    VAImage image;
    struct {
      unsigned width, height, bitrate, fps, gop;
      unsigned visible_width, visible_height;
      unsigned target, coded, rate_control;
      int idr;
      uint64_t session;
      struct vaapi_h264_decoder *decoder;
      struct vaapi_hevc_decoder *hevc_decoder;
      struct vaapi_vp9_decoder *vp9_decoder;
      struct vaapi_av1_decoder *av1_decoder;
      struct vaapi_jpeg_decoder *jpeg_decoder;
      enum eom_video_profile profile;
      VAEntrypoint entrypoint;
      VASurfaceID source;
      VARectangle source_region;
    } context;
  };
};

struct driver {
  pthread_mutex_t lock;
  unsigned next_id;
  unsigned capabilities[PROFILE_COUNT];
  struct object objects[MAX_OBJECTS];
};

long vaapi_video_request(eom_video_request *req) {
  req->abi = EOM_VIDEO_ABI;
  if (getenv("EOM_VAAPI_DEBUG") && req->operation == EOM_VIDEO_DECODE)
    fprintf(stderr, "[VAAPI-SHIM] decode req=%p size=%zu pts=%lld out=%#llx\n", (void *)req,
            sizeof(*req), (long long)req->pts, (unsigned long long)req->output);
  return mod_sys6(EOM_VIDEO_SYSCALL, (s64)(uintptr_t)req, 0, 0, 0, 0, 0);
}

static struct object *find(VADriverContextP ctx, unsigned id, enum object_kind kind) {
  struct driver *driver = ctx->pDriverData;
  struct object *obj = &driver->objects[id % MAX_OBJECTS];
  pthread_mutex_lock(&driver->lock);
  int matches = obj->kind == kind && obj->id == id;
  pthread_mutex_unlock(&driver->lock);
  return matches ? obj : NULL;
}

static struct object *allocate(VADriverContextP ctx, enum object_kind kind) {
  struct driver *driver = ctx->pDriverData;
  struct object *result = NULL;
  pthread_mutex_lock(&driver->lock);
  for (unsigned i = 0; i < MAX_OBJECTS; i++) {
    if (driver->next_id >= VA_INVALID_ID - 1)
      break;
    unsigned id = ++driver->next_id;
    struct object *obj = &driver->objects[id % MAX_OBJECTS];
    if (!obj->kind) {
      *obj = (struct object){.kind = kind, .id = id};
      if (kind == SURFACE)
        obj->export_fd = -1;
      else if (kind == BUFFER)
        obj->buffer.prime_fd = -1;
      result = obj;
      break;
    }
  }
  pthread_mutex_unlock(&driver->lock);
  return result;
}

static long surface_request(struct object *surface, unsigned operation) {
  /* The VideoToolbox bridge only produces 8-bit NV12 frames. */
  if (surface->format != VA_RT_FORMAT_YUV420)
    return -1;
  eom_video_request req = {
      .operation = operation, .width = surface->width, .height = surface->height,
      .output = (uintptr_t)surface->pixels,
      .output_size = (uint64_t)surface->width * surface->height * 3 / 2};
  return vaapi_video_request(&req);
}

static int surface_cpu(struct object *surface) {
  return surface->native_registered &&
         surface_request(surface, EOM_VIDEO_DOWNLOAD_SURFACE) != 0 ? -1 : 0;
}

static void surface_register(struct object *surface) {
  if (surface->format == VA_RT_FORMAT_YUV420 && !surface->native_registered &&
      !surface->derived_buffers && !getenv("EOM_VAAPI_DISABLE_ZERO_COPY"))
    surface->native_registered =
        surface_request(surface, EOM_VIDEO_REGISTER_SURFACE) == 0;
}

static int surface_unregister(struct object *surface) {
  if (surface->native_registered) {
    if (surface_request(surface, EOM_VIDEO_UNREGISTER_SURFACE))
      return -1;
    surface->native_registered = 0;
  }
  return 0;
}

static void release(VADriverContextP ctx, struct object *obj) {
  if (obj->kind == SURFACE) {
    if (obj->export_fd >= 0) {
      SHIM_DBG("prime close fd=%d live=%d\n", obj->export_fd, --g_prime_live);
      close(obj->export_fd);
      obj->export_fd = -1;
    }
    if (obj->export_token) {
      eom_video_request release_token = {.operation = EOM_VIDEO_RELEASE_TOKEN,
                                         .handle = obj->export_token};
      vaapi_video_request(&release_token);
    }
    surface_unregister(obj);
    free(obj->pixels);
  }
  if (obj->kind == BUFFER && obj->buffer.derived_surface) {
    struct object *surface = find(ctx, obj->buffer.derived_surface, SURFACE);
    if (surface && surface->derived_buffers)
      surface->derived_buffers--;
  }
  if (obj->kind == BUFFER && obj->buffer.owns_bytes)
    free(obj->buffer.bytes);
  if (obj->kind == BUFFER && obj->buffer.prime_fd >= 0) {
    /* Destroyed while a handle was still acquired: close it exactly once. */
    SHIM_DBG("buffer prime close fd=%d handle=%llu live=%d\n", obj->buffer.prime_fd,
             (unsigned long long)obj->buffer.prime_handle, --g_prime_live);
    close(obj->buffer.prime_fd);
    obj->buffer.prime_fd = -1;
    obj->buffer.prime_handle = 0;
  }
  if (obj->kind == CONTEXT && obj->context.session) {
    eom_video_request close = {.operation = EOM_VIDEO_CLOSE, .handle = obj->context.session};
    vaapi_video_request(&close);
  }
  if (obj->kind == CONTEXT) {
    vaapi_h264_destroy(obj->context.decoder);
    vaapi_hevc_destroy(obj->context.hevc_decoder);
    vaapi_vp9_destroy(obj->context.vp9_decoder);
    vaapi_av1_destroy(obj->context.av1_decoder);
    vaapi_jpeg_destroy(obj->context.jpeg_decoder);
  }
  struct driver *driver = ctx->pDriverData;
  pthread_mutex_lock(&driver->lock);
  obj->kind = 0;
  pthread_mutex_unlock(&driver->lock);
}

static VAStatus terminate(VADriverContextP ctx) {
  struct driver *driver = ctx->pDriverData;
  for (unsigned i = 0; i < MAX_OBJECTS; i++)
    release(ctx, &driver->objects[i]);
  pthread_mutex_destroy(&driver->lock);
  free(driver);
  ctx->pDriverData = NULL;
  return VA_STATUS_SUCCESS;
}

static VAStatus profiles(VADriverContextP ctx, VAProfile *list, int *count) {
  const struct driver *driver = ctx->pDriverData;
  *count = 1;
  list[0] = VAProfileNone;
  for (unsigned i = 1; i < PROFILE_COUNT; i++)
    if (driver->capabilities[i])
      list[(*count)++] = va_profiles[i];
  return VA_STATUS_SUCCESS;
}

static enum eom_video_profile find_profile(VAProfile profile) {
  for (unsigned i = 1; i < PROFILE_COUNT; i++)
    if (va_profiles[i] == profile)
      return (enum eom_video_profile)i;
  return 0;
}

static VAStatus entrypoints(VADriverContextP ctx, VAProfile profile, VAEntrypoint *list,
                            int *count) {
  if (profile == VAProfileNone) {
    *list = VAEntrypointVideoProc;
    *count = 1;
    return VA_STATUS_SUCCESS;
  }
  const struct driver *driver = ctx->pDriverData;
  unsigned caps = driver->capabilities[find_profile(profile)];
  if (!caps)
    return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
  *count = 0;
  if (caps & EOM_VIDEO_CAN_ENCODE)
    list[(*count)++] = VAEntrypointEncSlice;
  if (caps & EOM_VIDEO_CAN_DECODE)
    list[(*count)++] = VAEntrypointVLD;
  return VA_STATUS_SUCCESS;
}

static unsigned attribute(VAEntrypoint entry, VAConfigAttribType type) {
  if (entry != VAEntrypointEncSlice && type != VAConfigAttribRTFormat &&
      type != VAConfigAttribMaxPictureWidth && type != VAConfigAttribMaxPictureHeight)
    return VA_ATTRIB_NOT_SUPPORTED;
  switch (type) {
  case VAConfigAttribRTFormat:
    return VA_RT_FORMAT_YUV420;
  case VAConfigAttribRateControl:
    return VA_RC_VBR | VA_RC_CBR | VA_RC_CQP;
  case VAConfigAttribEncPackedHeaders:
    return VA_ENC_PACKED_HEADER_NONE;
  case VAConfigAttribEncMaxRefFrames:
    return 1;
  case VAConfigAttribEncMaxSlices:
    return 1;
  case VAConfigAttribMaxPictureWidth:
  case VAConfigAttribMaxPictureHeight:
    return MAX_DIMENSION;
  default:
    return VA_ATTRIB_NOT_SUPPORTED;
  }
}

static VAStatus attribs(VADriverContextP ctx, VAProfile profile, VAEntrypoint entry,
                        VAConfigAttrib *list, int count) {
  VAEntrypoint entries[2];
  int n;
  VAStatus status = entrypoints(ctx, profile, entries, &n);
  if (status)
    return status;
  if (entry != entries[0] && (n == 1 || entry != entries[1]))
    return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
  for (int i = 0; i < count; i++)
    list[i].value = attribute(entry, list[i].type);
  return VA_STATUS_SUCCESS;
}

static VAStatus create_config(VADriverContextP ctx, VAProfile profile, VAEntrypoint entry,
                              VAConfigAttrib *list, int count, VAConfigID *id) {
  VAStatus status = attribs(ctx, profile, entry, NULL, 0);
  if (status)
    return status;
  for (int i = 0; i < count; i++) {
    unsigned supported = attribute(entry, list[i].type);
    if (supported == VA_ATTRIB_NOT_SUPPORTED || (list[i].value & ~supported))
      return VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
  }
  struct object *config = allocate(ctx, CONFIG);
  if (!config)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  config->config.entrypoint = entry;
  config->config.profile = find_profile(profile);
  config->config.rate_control = VA_RC_VBR;
  for (int i = 0; i < count; i++)
    if (list[i].type == VAConfigAttribRateControl && list[i].value)
      config->config.rate_control = list[i].value;
  *id = config->id;
  return VA_STATUS_SUCCESS;
}

static VAStatus destroy_config(VADriverContextP ctx, VAConfigID id) {
  struct object *config = find(ctx, id, CONFIG);
  if (!config)
    return VA_STATUS_ERROR_INVALID_CONFIG;
  release(ctx, config);
  return VA_STATUS_SUCCESS;
}

static VAStatus query_config(VADriverContextP ctx, VAConfigID id, VAProfile *profile,
                             VAEntrypoint *entry, VAConfigAttrib *list, int *count) {
  const struct object *config = find(ctx, id, CONFIG);
  if (!config)
    return VA_STATUS_ERROR_INVALID_CONFIG;
  *profile = va_profiles[config->config.profile];
  *entry = config->config.entrypoint;
  list[0].type = VAConfigAttribRTFormat;
  *count = 1;
  if (*entry == VAEntrypointEncSlice)
    list[(*count)++].type = VAConfigAttribRateControl;
  return attribs(ctx, *profile, *entry, list, *count);
}

static size_t frame_size(unsigned width, unsigned height) {
  if (!width || !height || width > MAX_DIMENSION || height > MAX_DIMENSION ||
      ((width | height) & 1))
    return 0;
  return (size_t)width * height * 3 / 2;
}

/* P010 keeps 16-bit samples in the same two-plane layout as NV12: twice the
 * bytes, double pitch, and the chroma plane at twice the Y-plane offset. */
static int format_p010(unsigned format) { return format == VA_RT_FORMAT_YUV420_10; }
static size_t surface_size(unsigned format, unsigned width, unsigned height) {
  size_t nv12 = frame_size(width, height);
  if (!nv12)
    return 0;
  return format_p010(format) ? nv12 * 2 : nv12;
}
static unsigned surface_pitch(unsigned format, unsigned width) {
  return format_p010(format) ? width * 2 : width;
}
static unsigned surface_offset(unsigned format, unsigned width, unsigned height) {
  return format_p010(format) ? width * height * 2 : width * height;
}

static VAStatus create_surfaces2(VADriverContextP ctx, unsigned format, unsigned width,
                                 unsigned height, VASurfaceID *ids, unsigned count,
                                 VASurfaceAttrib *list, unsigned attributes) {
  SHIM_DBG("create surfaces format=%#x %ux%u count=%u attrs=%u\n", format, width, height, count,
           attributes);
  if (format != VA_RT_FORMAT_YUV420 && format != VA_RT_FORMAT_YUV420_10)
    return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
  size_t size = surface_size(format, width, height);
  if (!size)
    return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
  unsigned expected = format_p010(format) ? VA_FOURCC_P010 : VA_FOURCC_NV12;
  for (unsigned i = 0; i < attributes; i++) {
    if (!(list[i].flags & VA_SURFACE_ATTRIB_SETTABLE))
      continue;
    int value = list[i].value.value.i;
    if (list[i].value.type != VAGenericValueTypeInteger ||
        !((list[i].type == VASurfaceAttribPixelFormat && (unsigned)value == expected) ||
          (list[i].type == VASurfaceAttribMemoryType && value == VA_SURFACE_ATTRIB_MEM_TYPE_VA)))
      return VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
  }
  for (unsigned i = 0; i < count; i++) {
    struct object *obj = allocate(ctx, SURFACE);
    if (!obj || !(obj->pixels = calloc(1, size))) {
      if (obj)
        release(ctx, obj);
      while (i)
        release(ctx, find(ctx, ids[--i], SURFACE));
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    obj->width = width;
    obj->height = height;
    obj->format = format;
    ids[i] = obj->id;
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus create_surfaces(VADriverContextP ctx, int width, int height, int format, int count,
                                VASurfaceID *ids) {
  if (count < 0)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  return create_surfaces2(ctx, format, width, height, ids, count, NULL, 0);
}

static VAStatus destroy_surfaces(VADriverContextP ctx, VASurfaceID *ids, int count) {
  SHIM_DBG("destroy surfaces count=%d\n", count);
  for (int i = 0; i < count; i++) {
    struct object *surface = find(ctx, ids[i], SURFACE);
    if (!surface)
      return VA_STATUS_ERROR_INVALID_SURFACE;
    release(ctx, surface);
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus surface_attributes(VADriverContextP ctx, VAConfigID id, VASurfaceAttrib *list,
                                   unsigned *count) {
  if (!find(ctx, id, CONFIG))
    return VA_STATUS_ERROR_INVALID_CONFIG;
  static const VASurfaceAttrib attributes[] = {
      {VASurfaceAttribPixelFormat,
       VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
       {.type = VAGenericValueTypeInteger, .value.i = VA_FOURCC_NV12}},
      {VASurfaceAttribMemoryType,
       VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
       {.type = VAGenericValueTypeInteger, .value.i = VA_SURFACE_ATTRIB_MEM_TYPE_VA}},
  };
  if (list && *count < 2) {
    *count = 2;
    return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
  }
  if (list)
    memcpy(list, attributes, sizeof(attributes));
  *count = 2;
  return VA_STATUS_SUCCESS;
}

static VAStatus create_context(VADriverContextP ctx, VAConfigID config, int width, int height,
                               int flags, VASurfaceID *targets, int count, VAContextID *id) {
  (void)flags;
  const struct object *configuration = find(ctx, config, CONFIG);
  if (!configuration)
    return VA_STATUS_ERROR_INVALID_CONFIG;
  if (!frame_size(width, height) &&
      !(configuration->config.entrypoint == VAEntrypointVideoProc && !width && !height))
    return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
  for (int i = 0; i < count; i++)
    if (!find(ctx, targets[i], SURFACE))
      return VA_STATUS_ERROR_INVALID_SURFACE;
  struct object *obj = allocate(ctx, CONTEXT);
  if (!obj)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  obj->context.width = width;
  obj->context.height = height;
  obj->context.visible_width = width;
  obj->context.visible_height = height;
  obj->context.fps = 30;
  obj->context.bitrate = 2000000;
  obj->context.gop = 60;
  obj->context.target = VA_INVALID_ID;
  obj->context.profile = configuration->config.profile;
  obj->context.entrypoint = configuration->config.entrypoint;
  obj->context.rate_control = configuration->config.rate_control;
  if (configuration->config.entrypoint == VAEntrypointVLD) {
    if (obj->context.profile == EOM_VIDEO_HEVC_MAIN)
      obj->context.hevc_decoder = vaapi_hevc_create();
    else if (obj->context.profile == EOM_VIDEO_VP9_PROFILE_0)
      obj->context.vp9_decoder = vaapi_vp9_create();
    else if (obj->context.profile == EOM_VIDEO_AV1_PROFILE_0)
      obj->context.av1_decoder = vaapi_av1_create();
    else if (obj->context.profile == EOM_VIDEO_JPEG_BASELINE)
      obj->context.jpeg_decoder = vaapi_jpeg_create();
    else
      obj->context.decoder = vaapi_h264_create(obj->context.profile);
    if (!obj->context.decoder && !obj->context.hevc_decoder && !obj->context.vp9_decoder &&
        !obj->context.av1_decoder && !obj->context.jpeg_decoder) {
      release(ctx, obj);
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
  }
  *id = obj->id;
  return VA_STATUS_SUCCESS;
}

static VAStatus destroy_context(VADriverContextP ctx, VAContextID id) {
  struct object *obj = find(ctx, id, CONTEXT);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  release(ctx, obj);
  return VA_STATUS_SUCCESS;
}

static VAStatus create_buffer(VADriverContextP ctx, VAContextID id, VABufferType type,
                              unsigned size, unsigned count, void *data, VABufferID *out) {
  if (!find(ctx, id, CONTEXT) && !(id == VA_INVALID_ID && type == VAImageBufferType))
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  uint64_t bytes = (uint64_t)size * count;
  if (!bytes || bytes > EOM_VIDEO_MAX_BYTES)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  struct object *obj = allocate(ctx, BUFFER);
  if (!obj || !(obj->buffer.bytes = calloc(1, (size_t)bytes))) {
    if (obj)
      release(ctx, obj);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  obj->buffer.type = type;
  obj->buffer.context = id;
  obj->buffer.size = size;
  obj->buffer.elements = count;
  obj->buffer.allocated = count;
  obj->buffer.owns_bytes = 1;
  obj->buffer.segment.buf = obj->buffer.bytes;
  if (data && type != VAEncCodedBufferType)
    memcpy(obj->buffer.bytes, data, (size_t)bytes);
  *out = obj->id;
  return VA_STATUS_SUCCESS;
}

static VAStatus destroy_buffer(VADriverContextP ctx, VABufferID id) {
  struct object *obj = find(ctx, id, BUFFER);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  release(ctx, obj);
  return VA_STATUS_SUCCESS;
}

static VAStatus buffer_elements(VADriverContextP ctx, VABufferID id, unsigned count) {
  struct object *obj = find(ctx, id, BUFFER);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  if (!count || count > obj->buffer.allocated)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  obj->buffer.elements = count;
  return VA_STATUS_SUCCESS;
}

static VAStatus buffer_info(VADriverContextP ctx, VABufferID id, VABufferType *type, unsigned *size,
                            unsigned *count) {
  struct object *obj = find(ctx, id, BUFFER);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  *type = obj->buffer.type;
  *size = obj->buffer.size;
  *count = obj->buffer.elements;
  return VA_STATUS_SUCCESS;
}

static VAStatus map_buffer(VADriverContextP ctx, VABufferID id, void **out) {
  struct object *obj = find(ctx, id, BUFFER);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  *out =
      obj->buffer.type == VAEncCodedBufferType ? (void *)&obj->buffer.segment : obj->buffer.bytes;
  return VA_STATUS_SUCCESS;
}

static VAStatus unmap_buffer(VADriverContextP ctx, VABufferID id) {
  return find(ctx, id, BUFFER) ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_BUFFER;
}

static VAStatus begin_picture(VADriverContextP ctx, VAContextID id, VASurfaceID target) {
  struct object *obj = find(ctx, id, CONTEXT);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  struct object *surface = find(ctx, target, SURFACE);
  if (!surface)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (obj->context.decoder)
    vaapi_h264_begin(obj->context.decoder);
  if (obj->context.hevc_decoder)
    vaapi_hevc_begin(obj->context.hevc_decoder);
  if (obj->context.vp9_decoder)
    vaapi_vp9_begin(obj->context.vp9_decoder);
  if (obj->context.av1_decoder)
    vaapi_av1_begin(obj->context.av1_decoder);
  if (obj->context.jpeg_decoder)
    vaapi_jpeg_begin(obj->context.jpeg_decoder);
  obj->context.target = target;
  obj->context.source = VA_INVALID_ID;
  obj->context.coded = VA_INVALID_ID;
  obj->context.idr = 0;
  return VA_STATUS_SUCCESS;
}

static VAStatus rate_parameter(struct object *obj, const struct object *buffer) {
  const VAEncMiscParameterBuffer *misc = buffer->buffer.bytes;
  unsigned size = buffer->buffer.size;
  if (size < sizeof(*misc))
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (misc->type == VAEncMiscParameterTypeFrameRate) {
    const VAEncMiscParameterFrameRate *rate = (const void *)misc->data;
    if (size < sizeof(*misc) + sizeof(*rate))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    unsigned fps = rate->framerate & 0xffff;
    unsigned divisor = rate->framerate >> 16;
    if (divisor)
      fps = (fps + divisor / 2) / divisor;
    if (fps && !obj->context.session)
      obj->context.fps = fps;
  } else if (misc->type == VAEncMiscParameterTypeRateControl) {
    const VAEncMiscParameterRateControl *rate = (const void *)misc->data;
    if (size < sizeof(*misc) + sizeof(*rate))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (rate->bits_per_second && !obj->context.session) {
      unsigned percent = rate->target_percentage;
      if (!percent || percent > 100)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      obj->context.bitrate = (unsigned)((uint64_t)rate->bits_per_second * percent / 100);
    }
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus render_video_proc(VADriverContextP ctx, struct object *obj,
                                  const struct object *buffer) {
  if (buffer->buffer.type != VAProcPipelineParameterBufferType)
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  if (buffer->buffer.size < sizeof(VAProcPipelineParameterBuffer) ||
      buffer->buffer.elements != 1 || obj->context.source != VA_INVALID_ID)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  const VAProcPipelineParameterBuffer *params = buffer->buffer.bytes;
  const struct object *source = find(ctx, params->surface, SURFACE);
  const struct object *target = find(ctx, obj->context.target, SURFACE);
  SHIM_DBG("vpp param surface=%u region=%p out_region=%p filters=%u target=%u src=%ux%u dst=%ux%u\n",
           params->surface, (const void *)params->surface_region, (const void *)params->output_region,
           params->num_filters, obj->context.target, source ? source->width : 0,
           source ? source->height : 0, target ? target->width : 0, target ? target->height : 0);
  if (!source || !target)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (source == target)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  /* Scaling/interpolation and colour-standard fields are quality hints: the
   * NV12 copy keeps the samples, so they can be accepted and ignored. */
  if (params->num_filters || params->num_forward_references || params->num_backward_references ||
      params->num_additional_outputs || params->rotation_state || params->mirror_state ||
      params->blend_state || params->output_hdr_metadata ||
      (params->input_surface_flag & 0xf) || (params->output_surface_flag & 0xf))
    return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
  if (params->output_region &&
      (params->output_region->x || params->output_region->y ||
       params->output_region->width != target->width ||
       params->output_region->height != target->height))
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  VARectangle region = {0, 0, source->width, source->height};
  if (params->surface_region)
    region = *params->surface_region;
  if (region.x < 0 || region.y < 0 || ((region.x | region.y) & 1) ||
      !frame_size(region.width, region.height) ||
      (unsigned)region.x + region.width > source->width ||
      (unsigned)region.y + region.height > source->height)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  obj->context.source = source->id;
  obj->context.source_region = region;
  SHIM_DBG("vpp param stored src_id=%u region=%d,%d %ux%u\n", obj->context.source, region.x,
           region.y, region.width, region.height);
  return VA_STATUS_SUCCESS;
}

static VAStatus process_nv12(struct object *source, const VARectangle *region,
                              struct object *target) {
  if (!source)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  /* The video processor handles 8-bit NV12 only; P010 has no scalar path. */
  if (source->format != VA_RT_FORMAT_YUV420 || target->format != VA_RT_FORMAT_YUV420)
    return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
  /* A full-size identity operation can share the retained native frame.
   * Writes to either VA surface subsequently materialize it independently. */
  if (source->native_registered && !target->derived_buffers && !region->x && !region->y &&
      region->width == source->width && region->height == source->height &&
      source->width == target->width && source->height == target->height) {
    surface_register(target);
    if (target->native_registered) {
      eom_video_request alias = {
          .operation = EOM_VIDEO_ALIAS_SURFACE,
          .input = (uintptr_t)source->pixels,
          .output = (uintptr_t)target->pixels,
          .input_size = (uint64_t)source->width * source->height * 3 / 2,
          .output_size = (uint64_t)target->width * target->height * 3 / 2};
      if (!vaapi_video_request(&alias))
        return VA_STATUS_SUCCESS;
    }
  }
  if (surface_cpu(source) || surface_cpu(target))
    return VA_STATUS_ERROR_OPERATION_FAILED;
  SHIM_DBG("vpp process src=%ux%u region=%d,%d %ux%u dst=%ux%u\n", source->width, source->height,
           region->x, region->y, region->width, region->height, target->width, target->height);
  for (unsigned plane = 0; plane < 2; plane++) {
    unsigned sample_size = 1u << plane;
    unsigned src_height = region->height >> plane, dst_height = target->height >> plane;
    unsigned src_width = region->width >> plane, dst_width = target->width >> plane;
    const uint8_t *input = source->pixels + (plane ? source->width * source->height : 0);
    uint8_t *output = target->pixels + (plane ? target->width * target->height : 0);
    input += (region->y >> plane) * source->width + region->x;
    for (unsigned row = 0; row < dst_height; row++) {
      const uint8_t *in = input + (row * src_height / dst_height) * source->width;
      uint8_t *out = output + row * target->width;
      if (src_width == dst_width) {
        memcpy(out, in, target->width);
        continue;
      }
      for (unsigned col = 0; col < dst_width; col++)
        memcpy(out + col * sample_size, in + (col * src_width / dst_width) * sample_size,
               sample_size);
    }
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus render_picture(VADriverContextP ctx, VAContextID id, VABufferID *ids, int count) {
  struct object *obj = find(ctx, id, CONTEXT);
  if (!obj || obj->context.target == VA_INVALID_ID)
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  for (int i = 0; i < count; i++) {
    struct object *buffer = find(ctx, ids[i], BUFFER);
    if (!buffer || buffer->buffer.context != id)
      return VA_STATUS_ERROR_INVALID_BUFFER;
    if (obj->context.entrypoint == VAEntrypointVideoProc) {
      if (count != 1)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      return render_video_proc(ctx, obj, buffer);
    }
    const void *data = buffer->buffer.bytes;
    if (obj->context.decoder) {
      VAStatus status = vaapi_h264_render(obj->context.decoder, buffer->buffer.type, data,
                                          buffer->buffer.size, buffer->buffer.elements);
      if (status)
        return status;
      continue;
    }
    if (obj->context.hevc_decoder) {
      VAStatus status = vaapi_hevc_render(obj->context.hevc_decoder, buffer->buffer.type, data,
                                         buffer->buffer.size, buffer->buffer.elements);
      if (status)
        return status;
      continue;
    }
    if (obj->context.vp9_decoder) {
      VAStatus status = vaapi_vp9_render(obj->context.vp9_decoder, buffer->buffer.type, data,
                                        buffer->buffer.size, buffer->buffer.elements);
      if (status)
        return status;
      continue;
    }
    if (obj->context.av1_decoder) {
      VAStatus status = vaapi_av1_render(obj->context.av1_decoder, buffer->buffer.type, data,
                                        buffer->buffer.size, buffer->buffer.elements);
      if (status)
        return status;
      continue;
    }
    if (obj->context.jpeg_decoder) {
      VAStatus status = vaapi_jpeg_render(obj->context.jpeg_decoder, buffer->buffer.type, data,
                                         buffer->buffer.size, buffer->buffer.elements);
      if (status)
        return status;
      continue;
    }
    switch (buffer->buffer.type) {
    case VAEncSequenceParameterBufferType: {
      if (obj->context.profile == EOM_VIDEO_VP9_PROFILE_0) {
        const VAEncSequenceParameterBufferVP9 *seq = data;
        if (buffer->buffer.size < sizeof(*seq))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        if (!obj->context.session && seq->bits_per_second)
          obj->context.bitrate = seq->bits_per_second;
        if (!obj->context.session && seq->intra_period)
          obj->context.gop = seq->intra_period;
        obj->context.visible_width = seq->max_frame_width;
        obj->context.visible_height = seq->max_frame_height;
        break;
      }
      if (obj->context.profile == EOM_VIDEO_AV1_PROFILE_0) {
        const VAEncSequenceParameterBufferAV1 *seq = data;
        if (buffer->buffer.size < sizeof(*seq))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        if (seq->seq_fields.bits.bit_depth_minus8 || !seq->seq_fields.bits.subsampling_x ||
            !seq->seq_fields.bits.subsampling_y || seq->seq_fields.bits.mono_chrome)
          return VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
        if (!obj->context.session && seq->bits_per_second)
          obj->context.bitrate = seq->bits_per_second;
        if (!obj->context.session && seq->intra_period)
          obj->context.gop = seq->intra_period;
        break;
      }
      if (obj->context.profile == EOM_VIDEO_HEVC_MAIN) {
        const VAEncSequenceParameterBufferHEVC *seq = data;
        if (buffer->buffer.size < sizeof(*seq))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        if (seq->ip_period > 1 || seq->seq_fields.bits.bit_depth_luma_minus8 ||
            seq->seq_fields.bits.bit_depth_chroma_minus8)
          return VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
        if (!obj->context.session && seq->bits_per_second)
          obj->context.bitrate = seq->bits_per_second;
        if (!obj->context.session && seq->intra_idr_period)
          obj->context.gop = seq->intra_idr_period;
        break;
      }
      const VAEncSequenceParameterBufferH264 *seq = data;
      if (buffer->buffer.size < sizeof(*seq))
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      if (seq->ip_period > 1)
        return VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
      if (seq->frame_cropping_flag) {
        unsigned width = 16u * seq->picture_width_in_mbs;
        unsigned height = 16u * seq->picture_height_in_mbs;
        if (seq->frame_crop_left_offset || seq->frame_crop_top_offset ||
            seq->frame_crop_right_offset >= width / 2 ||
            seq->frame_crop_bottom_offset >= height / 2)
          return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
        width -= 2 * seq->frame_crop_right_offset;
        height -= 2 * seq->frame_crop_bottom_offset;
        if (width > obj->context.width || height > obj->context.height ||
            (obj->context.session &&
             (width != obj->context.visible_width || height != obj->context.visible_height)))
          return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
        obj->context.visible_width = width;
        obj->context.visible_height = height;
      }
      if (!obj->context.session && seq->bits_per_second)
        obj->context.bitrate = seq->bits_per_second;
      if (!obj->context.session && seq->intra_idr_period)
        obj->context.gop = seq->intra_idr_period;
      break;
    }
    case VAEncPictureParameterBufferType: {
      if (obj->context.profile == EOM_VIDEO_JPEG_BASELINE) {
        const VAEncPictureParameterBufferJPEG *pic = data;
        if (buffer->buffer.size < sizeof(*pic))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        obj->context.coded = pic->coded_buf;
        obj->context.idr = 1;
        obj->context.visible_width = pic->picture_width;
        obj->context.visible_height = pic->picture_height;
        break;
      }
      if (obj->context.profile == EOM_VIDEO_VP9_PROFILE_0) {
        const VAEncPictureParameterBufferVP9 *pic = data;
        if (buffer->buffer.size < sizeof(*pic))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        obj->context.coded = pic->coded_buf;
        obj->context.idr = pic->ref_flags.bits.force_kf;
        obj->context.visible_width = pic->frame_width_dst;
        obj->context.visible_height = pic->frame_height_dst;
        break;
      }
      if (obj->context.profile == EOM_VIDEO_AV1_PROFILE_0) {
        const VAEncPictureParameterBufferAV1 *pic = data;
        if (buffer->buffer.size < sizeof(*pic))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        obj->context.coded = pic->coded_buf;
        obj->context.idr = pic->picture_flags.bits.frame_type == 0;
        obj->context.visible_width = pic->frame_width_minus_1 + 1;
        obj->context.visible_height = pic->frame_height_minus_1 + 1;
        break;
      }
      if (obj->context.profile == EOM_VIDEO_HEVC_MAIN) {
        const VAEncPictureParameterBufferHEVC *pic = data;
        if (buffer->buffer.size < sizeof(*pic))
          return VA_STATUS_ERROR_INVALID_PARAMETER;
        obj->context.coded = pic->coded_buf;
        obj->context.idr = pic->pic_fields.bits.idr_pic_flag;
        break;
      }
      const VAEncPictureParameterBufferH264 *pic = data;
      if (buffer->buffer.size < sizeof(*pic))
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      obj->context.coded = pic->coded_buf;
      obj->context.idr = pic->pic_fields.bits.idr_pic_flag;
      break;
    }
    case VAEncSliceParameterBufferType:
    case VAQMatrixBufferType:
    case VAHuffmanTableBufferType:
    case VAEncPackedHeaderParameterBufferType:
    case VAEncPackedHeaderDataBufferType:
      break;
    case VAEncMiscParameterBufferType: {
      VAStatus status = rate_parameter(obj, buffer);
      if (status)
        return status;
      break;
    }
    default:
      return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
    }
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus end_picture(VADriverContextP ctx, VAContextID id) {
  SHIM_DBG("end_picture id=%u\n", id);
  struct object *obj = find(ctx, id, CONTEXT);
  if (!obj || obj->context.target == VA_INVALID_ID)
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  struct object *surface = find(ctx, obj->context.target, SURFACE);
  obj->context.target = VA_INVALID_ID;
  if (!surface)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (obj->context.entrypoint == VAEntrypointVideoProc) {
    SHIM_DBG("vpp end src_id=%u dst=%ux%u\n", obj->context.source, surface->width,
             surface->height);
    VAStatus status = process_nv12(find(ctx, obj->context.source, SURFACE),
                                   &obj->context.source_region, surface);
    SHIM_DBG("vpp end done status=%d\n", status);
    return status;
  }
  if (obj->context.entrypoint == VAEntrypointVLD)
    surface_register(surface);
  /* Decoders and encoders in this shim produce 8-bit NV12 only. A P010
   * surface must never be filled with NV12 bytes: that would silently
   * misinterpret the layout. VLC allocates a P010 pool for 10-bit streams and
   * falls back to software once hardware setup fails, so the pool itself is
   * valid while decoding into it is not. */
  if (surface->format != VA_RT_FORMAT_YUV420)
    return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
  if (obj->context.decoder)
    return vaapi_h264_end(obj->context.decoder, surface->width, surface->height, obj->context.width,
                          obj->context.height, surface->pixels);
  if (obj->context.hevc_decoder)
    return vaapi_hevc_end(obj->context.hevc_decoder, surface->width, surface->height,
                          obj->context.width, obj->context.height, surface->pixels);
  if (obj->context.vp9_decoder)
    return vaapi_vp9_end(obj->context.vp9_decoder, surface->width, surface->height,
                         surface->pixels);
  if (obj->context.av1_decoder)
    return vaapi_av1_end(obj->context.av1_decoder, surface->id, surface->width, surface->height,
                         surface->pixels);
  if (obj->context.jpeg_decoder)
    return vaapi_jpeg_end(obj->context.jpeg_decoder, surface->width, surface->height,
                          surface->pixels);
  struct object *coded = find(ctx, obj->context.coded, BUFFER);
  if (!coded || coded->buffer.context != id || coded->buffer.type != VAEncCodedBufferType)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  unsigned width = obj->context.visible_width, height = obj->context.visible_height;
  if (width > surface->width || height > surface->height)
    return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
  if (!obj->context.session) {
    eom_video_request open = {.operation = EOM_VIDEO_OPEN_ENCODER,
                              .profile = obj->context.profile,
                              .width = width,
                              .height = height,
                              .fps = obj->context.fps,
                              .bitrate = obj->context.bitrate,
                              .gop = obj->context.gop,
                              .reserved = obj->context.rate_control == VA_RC_CBR ? 1 : 0};
    long handle = vaapi_video_request(&open);
    if (handle <= 0)
      return VA_STATUS_ERROR_ENCODING_ERROR;
    obj->context.session = (uint64_t)handle;
  }
  size_t bytes = frame_size(width, height);
  uint8_t *packed = NULL;
  if (width != surface->width || height != surface->height) {
    if (surface_cpu(surface))
      return VA_STATUS_ERROR_OPERATION_FAILED;
    packed = malloc(bytes);
    if (!packed)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    for (unsigned plane = 0; plane < 2; plane++) {
      uint8_t *out = packed + (plane ? (size_t)width * height : 0);
      const uint8_t *in = surface->pixels + (plane ? (size_t)surface->width * surface->height : 0);
      for (unsigned row = 0; row < (height >> plane); row++) {
        memcpy(out, in, width);
        out += width;
        in += surface->width;
      }
    }
  }
  eom_video_request encode = {.operation = EOM_VIDEO_ENCODE,
                              .handle = obj->context.session,
                              .input = (uintptr_t)(packed ? packed : surface->pixels),
                              .input_size = bytes,
                              .output = (uintptr_t)coded->buffer.bytes,
                              .output_size = (uint64_t)coded->buffer.size * coded->buffer.elements,
                              .keyframe = obj->context.idr};
  long written = vaapi_video_request(&encode);
  free(packed);
  coded->buffer.segment.size = written > 0 ? (unsigned)written : 0;
  return written > 0 ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_ENCODING_ERROR;
}

static VAStatus sync_surface(VADriverContextP ctx, VASurfaceID id) {
  return find(ctx, id, SURFACE) ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_SURFACE;
}

static VAStatus sync_buffer(VADriverContextP ctx, VABufferID id, uint64_t timeout) {
  (void)timeout;
  return unmap_buffer(ctx, id);
}

static VAStatus surface_status(VADriverContextP ctx, VASurfaceID id, VASurfaceStatus *status) {
  if (!find(ctx, id, SURFACE))
    return VA_STATUS_ERROR_INVALID_SURFACE;
  *status = VASurfaceReady;
  return VA_STATUS_SUCCESS;
}

static const VAImageFormat nv12 = {
    .fourcc = VA_FOURCC_NV12, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 12};
static const VAImageFormat p010 = {
    .fourcc = VA_FOURCC_P010, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 24};

static VAStatus image_formats(VADriverContextP ctx, VAImageFormat *list, int *count) {
  (void)ctx;
  /* Only NV12 is advertised: the decoders produce 8-bit frames. P010 images
   * are still served by vaDeriveImage for P010 surfaces (VLC's GL converter
   * validates its 10-bit pool that way). */
  *list = nv12;
  *count = 1;
  return VA_STATUS_SUCCESS;
}

static VAStatus create_image(VADriverContextP ctx, VAImageFormat *format, int width, int height,
                             VAImage *out) {
  size_t bytes = frame_size(width, height);
  if (!bytes || format->fourcc != VA_FOURCC_NV12)
    return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
  struct object *obj = allocate(ctx, IMAGE);
  if (!obj)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  VAImage image = {.image_id = obj->id,
                   .format = nv12,
                   .width = width,
                   .height = height,
                   .data_size = (unsigned)bytes,
                   .num_planes = 2,
                   .pitches = {width, width},
                   .offsets = {0, (unsigned)width * height}};
  VAStatus status =
      create_buffer(ctx, VA_INVALID_ID, VAImageBufferType, (unsigned)bytes, 1, NULL, &image.buf);
  if (status) {
    release(ctx, obj);
    return status;
  }
  obj->image = image;
  *out = image;
  return VA_STATUS_SUCCESS;
}

static VAStatus destroy_image(VADriverContextP ctx, VAImageID id) {
  struct object *obj = find(ctx, id, IMAGE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_IMAGE;
  destroy_buffer(ctx, obj->image.buf);
  release(ctx, obj);
  return VA_STATUS_SUCCESS;
}

static VAStatus transfer_image(VADriverContextP ctx, struct object *surface, VAImageID id,
                               unsigned width, unsigned height, int upload) {
  struct object *obj = find(ctx, id, IMAGE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_IMAGE;
  struct object *buffer = find(ctx, obj->image.buf, BUFFER);
  if (!buffer)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  const VAImage *image = &obj->image;
  int image_ten = image->format.fourcc == VA_FOURCC_P010;
  if (image_ten != format_p010(surface->format))
    return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
  unsigned bps = image_ten ? 2 : 1; /* bytes per 8-bit-equivalent sample */
  if (!frame_size(width, height) || width > surface->width || height > surface->height ||
      width > image->width || height > image->height)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (surface_cpu(surface))
    return VA_STATUS_ERROR_OPERATION_FAILED;
  unsigned src_pitch = surface_pitch(surface->format, surface->width);
  unsigned src_offset = surface_offset(surface->format, surface->width, surface->height);
  for (unsigned plane = 0; plane < 2; plane++) {
    size_t rows = height >> plane;
    size_t row_bytes = (size_t)width * bps;
    if (row_bytes > image->pitches[plane] ||
        (size_t)image->offsets[plane] + rows * image->pitches[plane] > buffer->buffer.size)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    uint8_t *img = (uint8_t *)buffer->buffer.bytes + image->offsets[plane];
    uint8_t *pix = surface->pixels + (plane ? src_offset : 0);
    for (size_t row = 0; row < rows; row++) {
      if (upload)
        memcpy(pix, img, row_bytes);
      else
        memcpy(img, pix, row_bytes);
      img += image->pitches[plane];
      pix += src_pitch;
    }
  }
  return VA_STATUS_SUCCESS;
}

static VAStatus get_image(VADriverContextP ctx, VASurfaceID surface, int x, int y, unsigned width,
                          unsigned height, VAImageID id) {
  struct object *obj = find(ctx, surface, SURFACE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (x || y)
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  return transfer_image(ctx, obj, id, width, height, 0);
}

static VAStatus put_image(VADriverContextP ctx, VASurfaceID surface, VAImageID id, int x, int y,
                          unsigned width, unsigned height, int dx, int dy, unsigned dw,
                          unsigned dh) {
  struct object *obj = find(ctx, surface, SURFACE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (x || y || dx || dy || width != dw || height != dh)
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  return transfer_image(ctx, obj, id, width, height, 1);
}

/* Legacy presentation: draw the surface into an X11 drawable through the
 * host presenter. Only 8-bit NV12 surfaces are converted; cliprects and
 * deinterlacing flags are accepted and ignored (the X server clips drawing). */
static VAStatus put_surface(VADriverContextP ctx, VASurfaceID surface, void *drawable,
                            short srcx, short srcy, unsigned short srcw,
                            unsigned short srch, short destx, short desty,
                            unsigned short destw, unsigned short desth,
                            VARectangle *cliprects, unsigned int number_cliprects,
                            unsigned int flags) {
  (void)cliprects;
  (void)number_cliprects;
  (void)flags;
  if (!ctx || !drawable)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (ctx->display_type != VA_DISPLAY_X11)
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  struct object *obj = find(ctx, surface, SURFACE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (format_p010(obj->format))
    return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
  unsigned width = obj->width, height = obj->height;
  if (!srcw)
    srcw = (unsigned short)width;
  if (!srch)
    srch = (unsigned short)height;
  if (!destw || !desth)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (srcx < 0 || srcy < 0 || destx < 0 || desty < 0 || !srcw || !srch ||
      (unsigned)srcx + srcw > width || (unsigned)srcy + srch > height)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  /* O host so enxerga a superficie pelo registro (endereco/tamanho/dimensoes);
   * sem frame nativo ele le os proprios pixels do convidado. */
  surface_register(obj);
  size_t size = surface_size(obj->format, width, height);
  if (!size)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  eom_video_request req = {
      .operation = EOM_VIDEO_PRESENT_SURFACE,
      .output = (uint64_t)(uintptr_t)obj->pixels,
      .output_size = size,
      .width = width,
      .height = height,
      .drawable = (uint64_t)(uintptr_t)drawable,
      .src_x = srcx,
      .src_y = srcy,
      .dst_x = destx,
      .dst_y = desty,
      .src_w = srcw,
      .src_h = srch,
      .dst_w = destw,
      .dst_h = desth,
  };
  return vaapi_video_request(&req) ? VA_STATUS_ERROR_OPERATION_FAILED : VA_STATUS_SUCCESS;
}

/* CPU view: materialize a native frame on demand, then alias the guest
 * pixels without a second copy. The surface must outlive its derived image. */
static VAStatus derive_image(VADriverContextP ctx, VASurfaceID surface, VAImage *out) {
  struct object *obj = find(ctx, surface, SURFACE);
  if (!obj)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (!out)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  unsigned width = obj->width, height = obj->height;
  size_t bytes = surface_size(obj->format, width, height);
  if (!bytes)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  struct object *img = allocate(ctx, IMAGE);
  if (!img)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  struct object *buf = allocate(ctx, BUFFER);
  if (!buf) {
    release(ctx, img);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  /* A derived image may be written at any time until it is destroyed.
   * Materialize once, then prevent native backing from replacing its bytes. */
  if (surface_cpu(obj) || surface_unregister(obj)) {
    release(ctx, buf);
    release(ctx, img);
    return VA_STATUS_ERROR_OPERATION_FAILED;
  }
  obj->derived_buffers++;
  buf->buffer.derived_surface = obj->id;
  buf->buffer.type = VAImageBufferType;
  buf->buffer.context = VA_INVALID_ID;
  buf->buffer.size = (unsigned)bytes;
  buf->buffer.elements = 1;
  buf->buffer.allocated = 1;
  buf->buffer.owns_bytes = 0;
  buf->buffer.bytes = obj->pixels;
  buf->buffer.segment.buf = obj->pixels;
  unsigned pitch = surface_pitch(obj->format, width);
  VAImage image = {.image_id = img->id,
                   .format = format_p010(obj->format) ? p010 : nv12,
                   .buf = buf->id,
                   .width = width,
                   .height = height,
                   .data_size = (unsigned)bytes,
                   .num_planes = 2,
                   .pitches = {pitch, pitch},
                   .offsets = {0, surface_offset(obj->format, width, height)}};
  img->image = image;
  *out = image;
  if (shim_debug())
    fprintf(stderr, "[VAAPI] derive_image surface=%u image=%u buf=%u %ux%u fourcc=%#x\n", surface,
            image.image_id, image.buf, width, height, image.format.fourcc);
  return VA_STATUS_SUCCESS;
}

/* Virtual DRM PRIME descriptor: a regular file carrying the shared header and,
 * for CPU-backed surfaces, the NV12 payload. The caller owns the returned fd
 * (dup/close are ordinary host semantics). */
static int create_prime_fd(const struct eom_drm_descriptor *desc, const void *payload,
                           size_t payload_size) {
  char name[128];
  for (unsigned attempt = 0; attempt < 32; attempt++) {
    snprintf(name, sizeof(name), "/tmp/.eom-drm-%d-%u", (int)getpid(), attempt);
    int fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
      if (errno == EEXIST)
        continue;
      return -1;
    }
    unlink(name);
    SHIM_DBG("prime fd=%d live=%d\n", fd, ++g_prime_live);
    if (pwrite(fd, desc, sizeof(*desc), 0) == (ssize_t)sizeof(*desc) &&
        (!payload_size ||
         pwrite(fd, payload, payload_size, sizeof(*desc)) == (ssize_t)payload_size))
      return fd;
    close(fd);
    return -1;
  }
  return -1;
}

/* Fills the virtual DRM descriptor shared by surface export, image export and
 * EGL import. P010 and NV12 use the same two-plane shape with different
 * sample sizes, so only the pitches, offsets and sizes change. */
static void fill_descriptor(struct eom_drm_descriptor *d, unsigned format, unsigned width,
                            unsigned height, unsigned surface, int native, uint64_t token) {
  unsigned pitch = surface_pitch(format, width);
  int ten = format_p010(format);
  *d = (struct eom_drm_descriptor){
      .magic = EOM_DRM_MAGIC,
      .abi = EOM_DRM_ABI,
      .kind = EOM_DRM_KIND_SURFACE,
      .pid = (uint32_t)getpid(),
      .surface = surface,
      .fourcc = ten ? EOM_DRM_FORMAT_P010 : EOM_DRM_FORMAT_NV12,
      .width = width,
      .height = height,
      .num_objects = 1,
      .num_planes = 2,
      .flags = native ? 0 : EOM_DRM_FLAG_CPU_PIXELS,
      .objects = {native ? token : 0},
      .planes = {{.object = 0,
                  .offset = 0,
                  .pitch = pitch,
                  .size = ten ? (uint64_t)width * height * 2 : (uint64_t)width * height},
                 {.object = 0,
                  .offset = surface_offset(format, width, height),
                  .pitch = pitch,
                  .size = ten ? (uint64_t)width * height : (uint64_t)width * height / 2}},
  };
}

/* Exports a surface as an ElfOnMac DRM PRIME descriptor. This is the
 * in-process interop contract (EGL/DMA-BUF import understands it); it is not
 * a claim of Linux DMA-BUF compatibility outside ElfOnMac. Native frames carry
 * an opaque host token; CPU-only surfaces carry the plane payload. */
static VAStatus export_surface(VADriverContextP ctx, VASurfaceID id, uint32_t mem_type,
                               uint32_t flags, void *descriptor) {
  if (mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 &&
      mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_3)
    return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
  struct object *surface = find(ctx, id, SURFACE);
  if (!surface)
    return VA_STATUS_ERROR_INVALID_SURFACE;
  if (!descriptor)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  /* Writes through the descriptor are not imported back into the VA surface
   * yet. Callers that do not ask for WRITE_ONLY (VLC passes flags = 0) only
   * need read access. */
  if (flags & VA_EXPORT_SURFACE_WRITE_ONLY)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  surface_register(surface);
  uint64_t token = surface->export_token;
  eom_video_request req = {
      .operation = EOM_VIDEO_EXPORT_SURFACE,
      .handle = token,
      .input = (uintptr_t)surface->pixels,
      .input_size = surface_size(surface->format, surface->width, surface->height),
      .width = surface->width,
      .height = surface->height,
      .output = (uintptr_t)&token,
      .output_size = sizeof(token)};
  int native = surface->format == VA_RT_FORMAT_YUV420 &&
               vaapi_video_request(&req) == 0 && token;
  if (native) {
    surface->export_token = token;
  } else if (surface->native_registered &&
             surface_request(surface, EOM_VIDEO_DOWNLOAD_SURFACE) != 0) {
    return VA_STATUS_ERROR_OPERATION_FAILED;
  }
  struct eom_drm_descriptor d;
  fill_descriptor(&d, surface->format, surface->width, surface->height, id, native, token);
  size_t payload = native ? 0 : surface_size(surface->format, surface->width, surface->height);
  if (surface->export_fd < 0) {
    surface->export_fd = create_prime_fd(&d, surface->pixels, payload);
    if (surface->export_fd < 0) {
      if (surface->export_token) {
        eom_video_request release_token = {.operation = EOM_VIDEO_RELEASE_TOKEN,
                                           .handle = surface->export_token};
        vaapi_video_request(&release_token);
        surface->export_token = 0;
      }
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
  } else {
    if (ftruncate(surface->export_fd, (off_t)(sizeof(d) + payload)) ||
        pwrite(surface->export_fd, &d, sizeof(d), 0) != (ssize_t)sizeof(d) ||
        (payload && pwrite(surface->export_fd, surface->pixels, payload, sizeof(d)) !=
                        (ssize_t)payload))
      return VA_STATUS_ERROR_OPERATION_FAILED;
  }
  int fd = dup(surface->export_fd);
  if (fd < 0)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  VADRMPRIMESurfaceDescriptor *out = descriptor;
  memset(out, 0, sizeof(*out));
  out->fourcc = format_p010(surface->format) ? VA_FOURCC_P010 : VA_FOURCC_NV12;
  out->width = surface->width;
  out->height = surface->height;
  out->num_objects = 1;
  out->objects[0].fd = fd;
  out->objects[0].size = surface_size(surface->format, surface->width, surface->height);
  out->objects[0].drm_format_modifier = 0;
  unsigned pitch = surface_pitch(surface->format, surface->width);
  unsigned offset = surface_offset(surface->format, surface->width, surface->height);
  /* Without VA_EXPORT_SURFACE_COMPOSED_LAYERS, export one single-plane layer
   * per plane (the spec allows the driver to choose when neither flag is set,
   * and consumers such as VLC pass flags = 0 and expect per-plane layers). */
  if ((flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) ||
      !(flags & VA_EXPORT_SURFACE_COMPOSED_LAYERS)) {
    out->num_layers = 2;
    out->layers[0].drm_format =
        format_p010(surface->format) ? EOM_DRM_FORMAT_R16 : EOM_DRM_FORMAT_R8;
    out->layers[0].num_planes = 1;
    out->layers[0].object_index[0] = 0;
    out->layers[0].offset[0] = 0;
    out->layers[0].pitch[0] = pitch;
    out->layers[1].drm_format =
        format_p010(surface->format) ? EOM_DRM_FORMAT_GR32 : EOM_DRM_FORMAT_GR88;
    out->layers[1].num_planes = 1;
    out->layers[1].object_index[0] = 0;
    out->layers[1].offset[0] = offset;
    out->layers[1].pitch[0] = pitch;
  } else {
    out->num_layers = 1;
    out->layers[0].drm_format =
        format_p010(surface->format) ? EOM_DRM_FORMAT_P010 : EOM_DRM_FORMAT_NV12;
    out->layers[0].num_planes = 2;
    out->layers[0].object_index[0] = 0;
    out->layers[0].object_index[1] = 0;
    out->layers[0].offset[0] = 0;
    out->layers[0].offset[1] = offset;
    out->layers[0].pitch[0] = pitch;
    out->layers[0].pitch[1] = pitch;
  }
  return VA_STATUS_SUCCESS;
}

/* Finds the VAImage whose backing buffer is id (vaCreateImage/vaDeriveImage). */
static struct object *find_image_buffer(VADriverContextP ctx, VABufferID id) {
  struct driver *driver = ctx->pDriverData;
  struct object *result = NULL;
  pthread_mutex_lock(&driver->lock);
  for (unsigned i = 0; i < MAX_OBJECTS; i++) {
    struct object *obj = &driver->objects[i];
    if (obj->kind == IMAGE && obj->image.buf == id) {
      result = obj;
      break;
    }
  }
  pthread_mutex_unlock(&driver->lock);
  return result;
}

/* Exports the surface's native VideoToolbox frame as an opaque token when it
 * still has one; the token stays on the surface until it is destroyed, like
 * export_surface(). Returns 1 for a native token, 0 for CPU pixels and -1 when
 * the pixels could not be materialized. */
static int surface_native_token(struct object *surface, uint64_t *token) {
  if (!surface->native_registered)
    return 0;
  uint64_t value = surface->export_token;
  eom_video_request req = {
      .operation = EOM_VIDEO_EXPORT_SURFACE,
      .handle = value,
      .input = (uintptr_t)surface->pixels,
      .input_size = (uint64_t)surface->width * surface->height * 3 / 2,
      .width = surface->width,
      .height = surface->height,
      .output = (uintptr_t)&value,
      .output_size = sizeof(value)};
  if (vaapi_video_request(&req) == 0 && value) {
    surface->export_token = value;
    *token = value;
    return 1;
  }
  return surface_request(surface, EOM_VIDEO_DOWNLOAD_SURFACE) ? -1 : 0;
}

/* Descriptor for an image backing store. A derived image follows its parent
 * surface; a standalone VAImage owns its plane bytes. */
static VAStatus image_prime_descriptor(VADriverContextP ctx, struct object *buffer,
                                       struct eom_drm_descriptor *d,
                                       const uint8_t **payload, size_t *payload_size) {
  struct object *surface = NULL;
  const struct object *image = find_image_buffer(ctx, buffer->id);
  unsigned width, height;
  const uint8_t *pixels;
  unsigned format = VA_RT_FORMAT_YUV420;
  if (buffer->buffer.derived_surface) {
    surface = find(ctx, buffer->buffer.derived_surface, SURFACE);
    if (!surface)
      return VA_STATUS_ERROR_INVALID_SURFACE;
    width = surface->width;
    height = surface->height;
    format = surface->format;
    pixels = surface->pixels;
  } else if (image) {
    width = image->image.width;
    height = image->image.height;
    if (image->image.format.fourcc == VA_FOURCC_P010)
      format = VA_RT_FORMAT_YUV420_10;
    pixels = buffer->buffer.bytes;
  } else {
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
  size_t size = surface_size(format, width, height);
  if (!size || !pixels)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  uint64_t token = 0;
  int native = 0;
  if (surface) {
    int result = surface_native_token(surface, &token);
    if (result < 0)
      return VA_STATUS_ERROR_OPERATION_FAILED;
    native = result;
  }
  fill_descriptor(d, format, width, height, surface ? surface->id : 0, native, token);
  *payload = pixels;
  *payload_size = native ? 0 : size;
  return VA_STATUS_SUCCESS;
}

/* vaAcquireBufferHandle(): DRM PRIME descriptor for a VAImage backing buffer.
 * VABufferInfo.handle carries the descriptor fd because that is what libva
 * consumers (VLC's EGL dmabuf import, FFmpeg) use as the DMA-BUF fd; the
 * per-buffer bookkeeping tracks it so release closes it exactly once. */
static VAStatus acquire_buffer(VADriverContextP ctx, VABufferID id, VABufferInfo *info) {
  if (!info)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  /* mem_type is an input hint; only the classic DRM PRIME handle is exported. */
  if (info->mem_type && info->mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)
    return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
  struct object *buffer = find(ctx, id, BUFFER);
  if (!buffer)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  if (buffer->buffer.type != VAImageBufferType)
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  if (buffer->buffer.prime_fd >= 0)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  struct eom_drm_descriptor d = {0};
  const uint8_t *payload = NULL;
  size_t payload_size = 0;
  VAStatus status = image_prime_descriptor(ctx, buffer, &d, &payload, &payload_size);
  if (status)
    return status;
  int fd = create_prime_fd(&d, payload, payload_size);
  if (fd < 0)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  buffer->buffer.prime_fd = fd;
  buffer->buffer.prime_handle = id;
  info->handle = (uintptr_t)fd;
  info->type = buffer->buffer.type;
  info->mem_type = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME;
  info->mem_size = buffer->buffer.size;
  return VA_STATUS_SUCCESS;
}

static VAStatus release_buffer_handle(VADriverContextP ctx, VABufferID id) {
  struct object *buffer = find(ctx, id, BUFFER);
  if (!buffer)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  if (buffer->buffer.prime_fd < 0)
    return VA_STATUS_ERROR_INVALID_BUFFER;
  SHIM_DBG("buffer prime close fd=%d handle=%llu live=%d\n", buffer->buffer.prime_fd,
           (unsigned long long)buffer->buffer.prime_handle, --g_prime_live);
  close(buffer->buffer.prime_fd);
  buffer->buffer.prime_fd = -1;
  buffer->buffer.prime_handle = 0;
  return VA_STATUS_SUCCESS;
}

/* libva 1.x requires entries even for unsupported image and display APIs. */
#define UNSUPPORTED(name, ...)                                                                     \
  static VAStatus name(__VA_ARGS__) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
UNSUPPORTED(set_palette, VADriverContextP c, VAImageID i, unsigned char *p)
UNSUPPORTED(create_subpicture, VADriverContextP c, VAImageID i, VASubpictureID *s)
UNSUPPORTED(destroy_subpicture, VADriverContextP c, VASubpictureID s)
UNSUPPORTED(set_subpicture, VADriverContextP c, VASubpictureID s, VAImageID i)
UNSUPPORTED(subpicture_chromakey, VADriverContextP c, VASubpictureID s, unsigned a, unsigned b,
            unsigned m)
UNSUPPORTED(subpicture_alpha, VADriverContextP c, VASubpictureID s, float a)
UNSUPPORTED(associate_subpicture, VADriverContextP c, VASubpictureID s, VASurfaceID *v, int n,
            short x, short y, unsigned short w, unsigned short h, short dx, short dy,
            unsigned short dw, unsigned short dh, unsigned f)
UNSUPPORTED(deassociate_subpicture, VADriverContextP c, VASubpictureID s, VASurfaceID *v, int n)
UNSUPPORTED(display_attributes, VADriverContextP c, VADisplayAttribute *a, int n)
#pragma clang diagnostic pop
#undef UNSUPPORTED

static VAStatus subpicture_formats(VADriverContextP ctx, VAImageFormat *list, unsigned *flags,
                                   unsigned *count) {
  (void)ctx;
  (void)list;
  (void)flags;
  *count = 0;
  return VA_STATUS_SUCCESS;
}

static VAStatus query_display_attributes(VADriverContextP ctx, VADisplayAttribute *list,
                                         int *count) {
  (void)ctx;
  (void)list;
  *count = 0;
  return VA_STATUS_SUCCESS;
}

static int is_video_proc_context(VADriverContextP ctx, VAContextID id) {
  const struct object *obj = find(ctx, id, CONTEXT);
  return obj && obj->context.entrypoint == VAEntrypointVideoProc;
}

static VAStatus query_proc_filters(VADriverContextP ctx, VAContextID id, VAProcFilterType *filters,
                                   unsigned *count) {
  (void)filters;
  if (!is_video_proc_context(ctx, id))
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  *count = 0;
  return VA_STATUS_SUCCESS;
}

static VAStatus query_proc_filter_caps(VADriverContextP ctx, VAContextID id, VAProcFilterType type,
                                       void *caps, unsigned *count) {
  (void)type;
  (void)caps;
  (void)count;
  return is_video_proc_context(ctx, id) ? VA_STATUS_ERROR_UNSUPPORTED_FILTER
                                       : VA_STATUS_ERROR_INVALID_CONTEXT;
}

static VAStatus query_proc_pipeline_caps(VADriverContextP ctx, VAContextID id, VABufferID *filters,
                                         unsigned count, VAProcPipelineCaps *caps) {
  (void)filters;
  SHIM_DBG("pipeline caps id=%u filters=%u caps=%p\n", id, count, (void *)caps);
  if (!is_video_proc_context(ctx, id))
    return VA_STATUS_ERROR_INVALID_CONTEXT;
  if (count)
    return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
  static uint32_t format[] = {VA_FOURCC_NV12};
  *caps = (VAProcPipelineCaps){
      .pipeline_flags = VA_PROC_PIPELINE_FAST,
      .filter_flags = VA_FILTER_SCALING_FAST | VA_FILTER_INTERPOLATION_NEAREST_NEIGHBOR,
      .num_input_pixel_formats = 1, .input_pixel_format = format,
      .num_output_pixel_formats = 1, .output_pixel_format = format,
      .min_input_width = 2, .min_input_height = 2,
      .min_output_width = 2, .min_output_height = 2,
      .max_input_width = MAX_DIMENSION, .max_input_height = MAX_DIMENSION,
      .max_output_width = MAX_DIMENSION, .max_output_height = MAX_DIMENSION,
  };
  return VA_STATUS_SUCCESS;
}

/* libva asks the display context for driver names. libva-x11 does not set
 * these callbacks, so install them from the driver side as well. */
static VAStatus driver_names(VADisplayContextP display, char **drivers,
                             unsigned *count) {
  (void)display;
  if (!drivers || !count || !*count)
    return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
  drivers[0] = strdup("elfonmac");
  if (!drivers[0])
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  *count = 1;
  return VA_STATUS_SUCCESS;
}

static VAStatus driver_name_by_index(VADisplayContextP display, char **name,
                                     int index) {
  (void)display;
  if (!name || index)
    return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
  *name = strdup("elfonmac");
  return *name ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_ALLOCATION_FAILED;
}

VAStatus __vaDriverInit_1_0(VADriverContextP ctx) {
  struct driver *driver = calloc(1, sizeof(*driver));
  if (!driver)
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  unsigned supported = 0;
  for (unsigned i = 1; i < PROFILE_COUNT; i++) {
    eom_video_request probe = {.operation = EOM_VIDEO_PROBE, .profile = i};
    long caps = vaapi_video_request(&probe);
    if (caps > 0) {
      driver->capabilities[i] = (unsigned)caps;
      supported++;
    }
  }
  if (!supported) {
    free(driver);
    return VA_STATUS_ERROR_OPERATION_FAILED;
  }
  if (pthread_mutex_init(&driver->lock, NULL)) {
    free(driver);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  ctx->pDriverData = driver;
  ctx->version_major = VA_MAJOR_VERSION;
  ctx->version_minor = VA_MINOR_VERSION;
  ctx->max_profiles = (int)supported + 1;
  ctx->max_entrypoints = 2;
  ctx->max_attributes = 2;
  ctx->max_image_formats = 1;
  ctx->max_subpic_formats = 1;
  ctx->str_vendor = "ElfOnMac VideoToolbox";
  if (ctx->pDisplayContext) {
    VADisplayContextP display = ctx->pDisplayContext;
    if (!display->vaGetDriverNames)
      display->vaGetDriverNames = driver_names;
    if (!display->vaGetDriverNameByIndex)
      display->vaGetDriverNameByIndex = driver_name_by_index;
  }
  *ctx->vtable_vpp = (struct VADriverVTableVPP){
      .vaQueryVideoProcFilters = query_proc_filters,
      .vaQueryVideoProcFilterCaps = query_proc_filter_caps,
      .vaQueryVideoProcPipelineCaps = query_proc_pipeline_caps,
  };
  *ctx->vtable = (struct VADriverVTable){
      .vaTerminate = terminate,
      .vaQueryConfigProfiles = profiles,
      .vaQueryConfigEntrypoints = entrypoints,
      .vaGetConfigAttributes = attribs,
      .vaCreateConfig = create_config,
      .vaDestroyConfig = destroy_config,
      .vaQueryConfigAttributes = query_config,
      .vaCreateSurfaces = create_surfaces,
      .vaCreateSurfaces2 = create_surfaces2,
      .vaDestroySurfaces = destroy_surfaces,
      .vaQuerySurfaceAttributes = surface_attributes,
      .vaCreateContext = create_context,
      .vaDestroyContext = destroy_context,
      .vaCreateBuffer = create_buffer,
      .vaDestroyBuffer = destroy_buffer,
      .vaBufferSetNumElements = buffer_elements,
      .vaBufferInfo = buffer_info,
      .vaMapBuffer = map_buffer,
      .vaUnmapBuffer = unmap_buffer,
      .vaBeginPicture = begin_picture,
      .vaRenderPicture = render_picture,
      .vaEndPicture = end_picture,
      .vaSyncSurface = sync_surface,
      .vaSyncBuffer = sync_buffer,
      .vaQuerySurfaceStatus = surface_status,
      .vaQueryImageFormats = image_formats,
      .vaCreateImage = create_image,
      .vaDestroyImage = destroy_image,
      .vaDeriveImage = derive_image,
      .vaSetImagePalette = set_palette,
      .vaGetImage = get_image,
      .vaPutImage = put_image,
      .vaPutSurface = put_surface,
      .vaExportSurfaceHandle = export_surface,
      .vaAcquireBufferHandle = acquire_buffer,
      .vaReleaseBufferHandle = release_buffer_handle,
      .vaQuerySubpictureFormats = subpicture_formats,
      .vaCreateSubpicture = create_subpicture,
      .vaDestroySubpicture = destroy_subpicture,
      .vaSetSubpictureImage = set_subpicture,
      .vaSetSubpictureChromakey = subpicture_chromakey,
      .vaSetSubpictureGlobalAlpha = subpicture_alpha,
      .vaAssociateSubpicture = associate_subpicture,
      .vaDeassociateSubpicture = deassociate_subpicture,
      .vaQueryDisplayAttributes = query_display_attributes,
      .vaGetDisplayAttributes = display_attributes,
      .vaSetDisplayAttributes = display_attributes,
  };
  return VA_STATUS_SUCCESS;
}

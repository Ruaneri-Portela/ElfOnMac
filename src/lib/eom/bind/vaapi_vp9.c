#include "eom/bind/vaapi_vp9.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <va/va_dec_vp9.h>

#include "eom/video_bridge.h"

static int debug_enabled(void) {
  static int enabled = -1;
  if (enabled < 0)
    enabled = getenv("EOM_VAAPI_DEBUG") != NULL;
  return enabled;
}
#define DEBUG(...)                                                                                 \
  do {                                                                                             \
    if (debug_enabled())                                                                           \
      fprintf(stderr, "[VAAPI-VP9] " __VA_ARGS__);                                                  \
  } while (0)

enum { MAX_RANGES = 8 };

struct vaapi_vp9_decoder {
  uint64_t session;
  unsigned session_width, session_height;
  VADecPictureParameterBufferVP9 picture;
  int have_picture;
  struct {
    uint32_t offset, size;
  } ranges[MAX_RANGES];
  unsigned range_count;
  uint8_t *sample;
  size_t size, capacity;
};

struct vaapi_vp9_decoder *vaapi_vp9_create(void) {
  return calloc(1, sizeof(struct vaapi_vp9_decoder));
}

static void close_session(struct vaapi_vp9_decoder *decoder) {
  if (!decoder->session)
    return;
  eom_video_request req = {.operation = EOM_VIDEO_CLOSE, .handle = decoder->session};
  vaapi_video_request(&req);
  decoder->session = 0;
}

void vaapi_vp9_destroy(struct vaapi_vp9_decoder *decoder) {
  if (decoder) {
    close_session(decoder);
    free(decoder->sample);
    free(decoder);
  }
}

void vaapi_vp9_begin(struct vaapi_vp9_decoder *decoder) {
  decoder->size = 0;
  decoder->range_count = 0;
  decoder->have_picture = 0;
}

static VAStatus append(struct vaapi_vp9_decoder *decoder, const uint8_t *data, size_t size) {
  if (!size || decoder->size > EOM_VIDEO_MAX_BYTES - size)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  size_t needed = decoder->size + size;
  if (needed > decoder->capacity) {
    size_t capacity = needed > decoder->capacity * 2 ? needed : decoder->capacity * 2;
    if (capacity > EOM_VIDEO_MAX_BYTES)
      capacity = EOM_VIDEO_MAX_BYTES;
    uint8_t *sample = realloc(decoder->sample, capacity);
    if (!sample)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    decoder->sample = sample;
    decoder->capacity = capacity;
  }
  memcpy(decoder->sample + decoder->size, data, size);
  decoder->size = needed;
  return VA_STATUS_SUCCESS;
}

VAStatus vaapi_vp9_render(struct vaapi_vp9_decoder *decoder, VABufferType type, const void *data,
                          unsigned size, unsigned count) {
  switch (type) {
  case VAPictureParameterBufferType:
    if (size < sizeof(decoder->picture) || count != 1)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->picture, data, sizeof(decoder->picture));
    DEBUG("picture %ux%u profile=%u depth=%u key=%u show=%u\n", decoder->picture.frame_width,
          decoder->picture.frame_height, decoder->picture.profile, decoder->picture.bit_depth,
          !decoder->picture.pic_fields.bits.frame_type,
          decoder->picture.pic_fields.bits.show_frame);
    if (decoder->picture.profile || decoder->picture.bit_depth != 8 ||
        !decoder->picture.pic_fields.bits.subsampling_x ||
        !decoder->picture.pic_fields.bits.subsampling_y)
      return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    decoder->have_picture = 1;
    return VA_STATUS_SUCCESS;
  case VASliceParameterBufferType: {
    const VASliceParameterBufferVP9 *slice = data;
    if (size < sizeof(*slice) || count > MAX_RANGES - decoder->range_count)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    for (unsigned i = 0; i < count; i++) {
      if (slice[i].slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      decoder->ranges[decoder->range_count].offset = slice[i].slice_data_offset;
      decoder->ranges[decoder->range_count].size = slice[i].slice_data_size;
      decoder->range_count++;
    }
    return VA_STATUS_SUCCESS;
  }
  case VASliceDataBufferType: {
    if (!decoder->range_count)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    const uint8_t *bytes = data;
    size_t total = (size_t)size * count;
    for (unsigned i = 0; i < decoder->range_count; i++) {
      uint32_t offset = decoder->ranges[i].offset, length = decoder->ranges[i].size;
      if (offset > total || length > total - offset)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      VAStatus status = append(decoder, bytes + offset, length);
      if (status)
        return status;
    }
    decoder->range_count = 0;
    return VA_STATUS_SUCCESS;
  }
  default:
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
}

VAStatus vaapi_vp9_end(struct vaapi_vp9_decoder *decoder, unsigned width, unsigned height,
                      uint8_t *pixels) {
  if (!decoder->have_picture || decoder->range_count || !decoder->size)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (decoder->picture.frame_width)
    width = decoder->picture.frame_width;
  if (decoder->picture.frame_height)
    height = decoder->picture.frame_height;
  if (!width || !height)
    return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
  if (!decoder->session || decoder->session_width != width || decoder->session_height != height) {
    close_session(decoder);
    eom_video_request open = {.operation = EOM_VIDEO_OPEN_DECODER,
                              .profile = EOM_VIDEO_VP9_PROFILE_0,
                              .width = width,
                              .height = height};
    long handle = vaapi_video_request(&open);
    if (handle <= 0)
      return VA_STATUS_ERROR_DECODING_ERROR;
    decoder->session = (uint64_t)handle;
    decoder->session_width = width;
    decoder->session_height = height;
  }
  eom_video_request decode = {.operation = EOM_VIDEO_DECODE,
                              .handle = decoder->session,
                              .input = (uintptr_t)decoder->sample,
                              .input_size = decoder->size,
                              .output = (uintptr_t)pixels,
                              .output_size = (size_t)width * height * 3 / 2};
  long result = vaapi_video_request(&decode);
  DEBUG("end: %zu bytes -> %ux%u rc=%ld\n", decoder->size, width, height, result);
  return result == 0 ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_DECODING_ERROR;
}

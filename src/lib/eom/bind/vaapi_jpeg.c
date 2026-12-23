/* Baseline JPEG decode for the VideoToolbox VA-API shim.
 *
 * VA-API splits a JPEG into picture parameters, Huffman tables, quantisation
 * matrices and the entropy-coded scan. VideoToolbox consumes a complete JPEG
 * image, so the markers are rebuilt around the scan before decoding. */
#include "eom/bind/vaapi_jpeg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <va/va_dec_jpeg.h>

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
      fprintf(stderr, "[VAAPI-JPEG] " __VA_ARGS__);                                                 \
  } while (0)

struct bytes {
  uint8_t *data;
  size_t size, capacity;
};

static int append(struct bytes *bytes, const void *data, size_t size) {
  if (bytes->size + size > bytes->capacity) {
    size_t capacity = bytes->capacity ? bytes->capacity : 1024;
    while (capacity < bytes->size + size)
      capacity *= 2;
    uint8_t *grown = realloc(bytes->data, capacity);
    if (!grown)
      return -1;
    bytes->data = grown;
    bytes->capacity = capacity;
  }
  memcpy(bytes->data + bytes->size, data, size);
  bytes->size += size;
  return 0;
}

static int append_byte(struct bytes *bytes, unsigned value) {
  uint8_t byte = (uint8_t)value;
  return append(bytes, &byte, 1);
}

static int append_word(struct bytes *bytes, unsigned value) {
  uint8_t word[2] = {(uint8_t)(value >> 8), (uint8_t)value};
  return append(bytes, word, sizeof(word));
}

static int marker(struct bytes *bytes, unsigned code, const uint8_t *data, size_t size) {
  if (append_byte(bytes, 0xff) || append_byte(bytes, code))
    return -1;
  if (!data)
    return 0;
  return append_word(bytes, (unsigned)(size + 2)) || append(bytes, data, size) ? -1 : 0;
}

struct vaapi_jpeg_decoder {
  uint64_t session;
  unsigned session_width, session_height;
  VAPictureParameterBufferJPEGBaseline picture;
  VAHuffmanTableBufferJPEGBaseline huffman;
  VAIQMatrixBufferJPEGBaseline matrix;
  VASliceParameterBufferJPEGBaseline slice;
  int have_picture, have_huffman, have_matrix, have_slice;
  uint8_t *scan;
  size_t scan_size, scan_capacity;
};

struct vaapi_jpeg_decoder *vaapi_jpeg_create(void) {
  return calloc(1, sizeof(struct vaapi_jpeg_decoder));
}

static void close_session(struct vaapi_jpeg_decoder *decoder) {
  if (!decoder->session)
    return;
  eom_video_request req = {.operation = EOM_VIDEO_CLOSE, .handle = decoder->session};
  vaapi_video_request(&req);
  decoder->session = 0;
}

void vaapi_jpeg_destroy(struct vaapi_jpeg_decoder *decoder) {
  if (decoder) {
    close_session(decoder);
    free(decoder->scan);
    free(decoder);
  }
}

void vaapi_jpeg_begin(struct vaapi_jpeg_decoder *decoder) {
  decoder->scan_size = 0;
  decoder->have_picture = 0;
  decoder->have_huffman = 0;
  decoder->have_matrix = 0;
  decoder->have_slice = 0;
}

static VAStatus append_scan(struct vaapi_jpeg_decoder *decoder, const uint8_t *data, size_t size) {
  if (!size || decoder->scan_size > EOM_VIDEO_MAX_BYTES - size)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  size_t needed = decoder->scan_size + size;
  if (needed > decoder->scan_capacity) {
    size_t capacity = needed > decoder->scan_capacity * 2 ? needed : decoder->scan_capacity * 2;
    if (capacity > EOM_VIDEO_MAX_BYTES)
      capacity = EOM_VIDEO_MAX_BYTES;
    uint8_t *scan = realloc(decoder->scan, capacity);
    if (!scan)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    decoder->scan = scan;
    decoder->scan_capacity = capacity;
  }
  memcpy(decoder->scan + decoder->scan_size, data, size);
  decoder->scan_size = needed;
  return VA_STATUS_SUCCESS;
}

VAStatus vaapi_jpeg_render(struct vaapi_jpeg_decoder *decoder, VABufferType type, const void *data,
                          unsigned size, unsigned count) {
  if (count != 1 && type != VASliceDataBufferType)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  switch (type) {
  case VAPictureParameterBufferType:
    if (size < sizeof(decoder->picture))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->picture, data, sizeof(decoder->picture));
    decoder->have_picture = 1;
    return VA_STATUS_SUCCESS;
  case VAHuffmanTableBufferType:
    if (size < sizeof(decoder->huffman))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->huffman, data, sizeof(decoder->huffman));
    decoder->have_huffman = 1;
    return VA_STATUS_SUCCESS;
  case VAIQMatrixBufferType:
    if (size < sizeof(decoder->matrix))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->matrix, data, sizeof(decoder->matrix));
    decoder->have_matrix = 1;
    return VA_STATUS_SUCCESS;
  case VASliceParameterBufferType:
    if (size < sizeof(decoder->slice))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->slice, data, sizeof(decoder->slice));
    decoder->have_slice = 1;
    return VA_STATUS_SUCCESS;
  case VASliceDataBufferType:
    if (!decoder->have_slice || decoder->slice.slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    return append_scan(decoder, (const uint8_t *)data + decoder->slice.slice_data_offset,
                        decoder->slice.slice_data_size);
  default:
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
}

static int supported_sampling(const VAPictureParameterBufferJPEGBaseline *picture) {
  if (picture->num_components != 3)
    return 0;
  const typeof(picture->components[0]) *luma = &picture->components[0];
  return luma->h_sampling_factor == 2 && luma->v_sampling_factor == 2 &&
         picture->components[1].h_sampling_factor == 1 &&
         picture->components[1].v_sampling_factor == 1 &&
         picture->components[2].h_sampling_factor == 1 &&
         picture->components[2].v_sampling_factor == 1;
}

static int build_image(struct vaapi_jpeg_decoder *decoder, struct bytes *out) {
  const VAPictureParameterBufferJPEGBaseline *picture = &decoder->picture;
  if (marker(out, 0xd8, NULL, 0))
    return -1;
  for (unsigned i = 0; i < 4; i++) {
    if (!decoder->matrix.load_quantiser_table[i])
      continue;
    uint8_t table[65];
    table[0] = (uint8_t)i;
    memcpy(table + 1, decoder->matrix.quantiser_table[i], 64);
    if (marker(out, 0xdb, table, sizeof(table)))
      return -1;
  }
  struct bytes frame = {0};
  int result = -1;
  if (append_byte(&frame, 8) || append_word(&frame, picture->picture_height) ||
      append_word(&frame, picture->picture_width) ||
      append_byte(&frame, picture->num_components))
    goto done;
  for (unsigned i = 0; i < picture->num_components; i++) {
    const typeof(picture->components[0]) *component = &picture->components[i];
    if (append_byte(&frame, component->component_id) ||
        append_byte(&frame, component->h_sampling_factor << 4 |
                                component->v_sampling_factor) ||
        append_byte(&frame, component->quantiser_table_selector))
      goto done;
  }
  if (marker(out, 0xc0, frame.data, frame.size))
    goto done;

  for (unsigned i = 0; i < 2; i++) {
    if (!decoder->huffman.load_huffman_table[i])
      continue;
    const typeof(decoder->huffman.huffman_table[0]) *table = &decoder->huffman.huffman_table[i];
    for (unsigned ac = 0; ac < 2; ac++) {
      const uint8_t *counts = ac ? table->num_ac_codes : table->num_dc_codes;
      const uint8_t *values = ac ? table->ac_values : table->dc_values;
      unsigned total = 0;
      for (unsigned j = 0; j < 16; j++)
        total += counts[j];
      struct bytes huffman = {0};
      int failed = append_byte(&huffman, (ac << 4) | i) || append(&huffman, counts, 16) ||
                    append(&huffman, values, total);
      int rc = failed ? -1 : marker(out, 0xc4, huffman.data, huffman.size);
      free(huffman.data);
      if (rc)
        goto done;
    }
  }
  if (decoder->slice.restart_interval) {
    uint8_t interval[2] = {(uint8_t)(decoder->slice.restart_interval >> 8),
                          (uint8_t)decoder->slice.restart_interval};
    if (marker(out, 0xdd, interval, sizeof(interval)))
      goto done;
  }
  struct bytes scan = {0};
  if (append_byte(&scan, decoder->slice.num_components)) {
    free(scan.data);
    goto done;
  }
  for (unsigned i = 0; i < decoder->slice.num_components; i++) {
    const typeof(decoder->slice.components[0]) *component = &decoder->slice.components[i];
    if (append_byte(&scan, component->component_selector) ||
        append_byte(&scan, component->dc_table_selector << 4 | component->ac_table_selector)) {
      free(scan.data);
      goto done;
    }
  }
  if (append_byte(&scan, 0) || append_byte(&scan, 63) || append_byte(&scan, 0) ||
      marker(out, 0xda, scan.data, scan.size)) {
    free(scan.data);
    goto done;
  }
  free(scan.data);
  if (append(out, decoder->scan, decoder->scan_size) || marker(out, 0xd9, NULL, 0))
    goto done;
  result = 0;
done:
  free(frame.data);
  return result;
}

VAStatus vaapi_jpeg_end(struct vaapi_jpeg_decoder *decoder, unsigned width, unsigned height,
                        uint8_t *pixels) {
  if (!decoder->have_picture || !decoder->have_huffman || !decoder->have_matrix ||
      !decoder->have_slice || !decoder->scan_size)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  const VAPictureParameterBufferJPEGBaseline *picture = &decoder->picture;
  if (!picture->picture_width || !picture->picture_height || !supported_sampling(picture))
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  width = picture->picture_width;
  height = picture->picture_height;
  if (!decoder->session || decoder->session_width != width || decoder->session_height != height) {
    close_session(decoder);
    eom_video_request open = {.operation = EOM_VIDEO_OPEN_DECODER,
                              .profile = EOM_VIDEO_JPEG_BASELINE,
                              .width = width,
                              .height = height};
    long handle = vaapi_video_request(&open);
    if (handle <= 0)
      return VA_STATUS_ERROR_DECODING_ERROR;
    decoder->session = (uint64_t)handle;
    decoder->session_width = width;
    decoder->session_height = height;
  }
  struct bytes image = {0};
  if (build_image(decoder, &image)) {
    free(image.data);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  eom_video_request decode = {.operation = EOM_VIDEO_DECODE,
                              .handle = decoder->session,
                              .input = (uintptr_t)image.data,
                              .input_size = image.size,
                              .output = (uintptr_t)pixels,
                              .output_size = (size_t)width * height * 3 / 2};
  long result = vaapi_video_request(&decode);
  DEBUG("end: jpeg=%zu scan=%zu -> %ux%u rc=%ld\n", image.size, decoder->scan_size, width,
        height, result);
  free(image.data);
  return result == 0 ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_DECODING_ERROR;
}

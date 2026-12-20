#include "vaapi_h264.h"
#include "video_bitstream.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static int debug_enabled(void) {
  static int enabled = -1;
  if (enabled < 0)
    enabled = getenv("EOM_VAAPI_DEBUG") != NULL;
  return enabled;
}
#define DEBUG(...)                                                                                 \
  do {                                                                                             \
    if (debug_enabled())                                                                           \
      fprintf(stderr, "[VAAPI-H264] " __VA_ARGS__);                                                \
  } while (0)

enum { MAX_SLICES = 1024 };
struct slice_range {
  uint32_t size, offset, flags;
  uint8_t type, l0_references_minus_one, l1_references_minus_one;
};

struct vaapi_h264_decoder {
  enum eom_video_profile profile;
  uint64_t session;
  VAPictureParameterBufferH264 picture;
  int have_picture;
  size_t slice_count;
  struct slice_range slices[MAX_SLICES];
  uint8_t *sample;
  size_t size, capacity;
  unsigned l0_default, l1_default;
  int reconfigure;
  uint8_t sps[256], pps[256];
  size_t sps_size, pps_size;
  /* The frames since the last IDR are kept so a session can be reopened with
   * corrected PPS defaults and replayed. */
  uint8_t *idr_sample;
  size_t idr_size;
  uint8_t *idr_pixels;
  unsigned idr_width, idr_height;
  uint8_t *replay_sample[16];
  size_t replay_size[16];
  uint8_t *replay_pixels[16];
  unsigned replay_count;
};

static void clear_replay(struct vaapi_h264_decoder *decoder) {
  free(decoder->idr_sample);
  decoder->idr_sample = NULL;
  decoder->idr_size = 0;
  for (unsigned i = 0; i < decoder->replay_count; i++)
    free(decoder->replay_sample[i]);
  decoder->replay_count = 0;
}

/* Skip n bits, failing on a truncated header. */
static int skip_bits(struct video_bit_reader *reader, unsigned n) {
  while (n--)
    if (video_bit(reader) < 0)
      return -1;
  return 0;
}
static int skip_ue(struct video_bit_reader *reader) { return video_read_ue(reader) < 0 ? -1 : 0; }
static int skip_se(struct video_bit_reader *reader) { return video_read_ue(reader) < 0 ? -1 : 0; }

/* Walk a P/B slice header up to num_ref_idx_active_override_flag. Returns 1
 * when the override flag is clear: the counts in the VA parameters are the
 * PPS defaults. Returns 0 when the slice carries explicit counts, and -1 for
 * I slices or a malformed header. */
static int slice_uses_pps_defaults(const uint8_t *slice, size_t size,
                                   const VAPictureParameterBufferH264 *pic, int idr, unsigned *l0,
                                   unsigned *l1) {
  struct video_bit_reader reader = {.current = slice + 1, .end = slice + size};
  /* first_mb_in_slice, slice_type, pic_parameter_set_id */
  int first = video_read_ue(&reader);
  int type = video_read_ue(&reader);
  if (first < 0 || type < 0 || skip_ue(&reader))
    return -1;
  type %= 5;
  if (type == 2 || type == 4)
    return -1;
  if (skip_bits(&reader, pic->seq_fields.bits.log2_max_frame_num_minus4 + 4))
    return -1;
  int field = 0;
  if (!pic->seq_fields.bits.frame_mbs_only_flag) {
    if ((field = video_bit(&reader)) < 0 || (field && skip_bits(&reader, 1)))
      return -1;
  }
  if (idr && skip_ue(&reader))
    return -1;
  if (pic->seq_fields.bits.pic_order_cnt_type == 0) {
    if (skip_bits(&reader, pic->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 + 4))
      return -1;
    if (pic->pic_fields.bits.pic_order_present_flag && !field && skip_se(&reader))
      return -1;
  } else if (pic->seq_fields.bits.pic_order_cnt_type == 1) {
    if (!pic->seq_fields.bits.delta_pic_order_always_zero_flag && skip_se(&reader))
      return -1;
    if (pic->pic_fields.bits.pic_order_present_flag && !field && skip_se(&reader))
      return -1;
  }
  if (pic->pic_fields.bits.redundant_pic_cnt_present_flag && skip_ue(&reader))
    return -1;
  if (type == 1 && skip_bits(&reader, 1)) /* direct_spatial_mv_pred_flag */
    return -1;
  int override = video_bit(&reader);
  if (override < 0)
    return -1;
  if (!override)
    return 1;
  int a = video_read_ue(&reader);
  int b = type == 1 ? video_read_ue(&reader) : 0;
  if (a < 0 || b < 0)
    return -1;
  *l0 = (unsigned)a;
  *l1 = (unsigned)b;
  return 0;
}

static int read_pps_id(const uint8_t *slice, size_t size) {
  if (size < 2 || ((slice[0] & 31) != 1 && (slice[0] & 31) != 5))
    return -1;
  struct video_bit_reader reader = {.current = slice + 1, .end = slice + size};
  if (video_read_ue(&reader) < 0 || video_read_ue(&reader) < 0)
    return -1;
  int id = video_read_ue(&reader);
  return id <= 255 ? id : -1;
}

static void parameter_sets(enum eom_video_profile profile, const VAPictureParameterBufferH264 *pic,
                           unsigned pps_id, unsigned width, unsigned height,
                           unsigned pic_default_l0, unsigned pic_default_l1, uint8_t sps[256],
                           size_t *sps_size, uint8_t pps[256], size_t *pps_size) {
  unsigned coded_width = ((unsigned)pic->picture_width_in_mbs_minus1 + 1) * 16;
  unsigned coded_height = ((unsigned)pic->picture_height_in_mbs_minus1 + 1) * 16;
  struct video_bits seq = {0};
  int high = profile == EOM_VIDEO_H264_HIGH;
  int baseline = profile == EOM_VIDEO_H264_BASELINE;
  video_put(&seq, high ? 100 : baseline ? 66 : 77, 8);
  video_put(&seq, baseline ? 0xc0 : 0, 8);
  video_put(&seq, 51, 8);
  video_ue(&seq, 0); /* seq_parameter_set_id */
  if (high) {
    video_ue(&seq, 1); /* 4:2:0 */
    video_ue(&seq, 0); /* 8-bit luma and chroma */
    video_ue(&seq, 0);
    video_put(&seq, 0, 1); /* no QP bypass */
    video_put(&seq, 0, 1); /* flat scaling matrices */
  }
  video_ue(&seq, pic->seq_fields.bits.log2_max_frame_num_minus4);
  video_ue(&seq, pic->seq_fields.bits.pic_order_cnt_type);
  if (!pic->seq_fields.bits.pic_order_cnt_type)
    video_ue(&seq, pic->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4);
  video_ue(&seq, pic->num_ref_frames);
  video_put(&seq, pic->seq_fields.bits.gaps_in_frame_num_value_allowed_flag, 1);
  video_ue(&seq, pic->picture_width_in_mbs_minus1);
  video_ue(&seq, pic->picture_height_in_mbs_minus1);
  video_put(&seq, 1, 1); /* frame_mbs_only_flag */
  video_put(&seq, pic->seq_fields.bits.direct_8x8_inference_flag, 1);
  int cropped = coded_width != width || coded_height != height;
  video_put(&seq, cropped, 1);
  if (cropped) {
    video_ue(&seq, 0); /* crop left */
    video_ue(&seq, (coded_width - width) / 2);
    video_ue(&seq, 0); /* crop top */
    video_ue(&seq, (coded_height - height) / 2);
  }
  video_put(&seq, 0, 1); /* no VUI */
  *sps_size = video_nal(sps, (const uint8_t[]){0x67}, 1, &seq);

  struct video_bits picture = {0};
  video_ue(&picture, pps_id);
  video_ue(&picture, 0);
  video_put(&picture, pic->pic_fields.bits.entropy_coding_mode_flag, 1);
  video_put(&picture, pic->pic_fields.bits.pic_order_present_flag, 1);
  video_ue(&picture, 0); /* one slice group */
  video_ue(&picture, pic_default_l0);
  video_ue(&picture, pic_default_l1);
  video_put(&picture, pic->pic_fields.bits.weighted_pred_flag, 1);
  video_put(&picture, pic->pic_fields.bits.weighted_bipred_idc, 2);
  video_se(&picture, pic->pic_init_qp_minus26);
  video_se(&picture, pic->pic_init_qs_minus26);
  video_se(&picture, pic->chroma_qp_index_offset);
  video_put(&picture, pic->pic_fields.bits.deblocking_filter_control_present_flag, 1);
  video_put(&picture, pic->pic_fields.bits.constrained_intra_pred_flag, 1);
  video_put(&picture, pic->pic_fields.bits.redundant_pic_cnt_present_flag, 1);
  if (high) {
    video_put(&picture, pic->pic_fields.bits.transform_8x8_mode_flag, 1);
    video_put(&picture, 0, 1); /* flat scaling matrices */
    video_se(&picture, pic->second_chroma_qp_index_offset);
  }
  *pps_size = video_nal(pps, (const uint8_t[]){0x68}, 1, &picture);
}

struct vaapi_h264_decoder *vaapi_h264_create(enum eom_video_profile profile) {
  struct vaapi_h264_decoder *decoder = calloc(1, sizeof(*decoder));
  if (decoder)
    decoder->profile = profile;
  return decoder;
}

static void close_session(struct vaapi_h264_decoder *decoder) {
  if (!decoder->session)
    return;
  eom_video_request req = {.operation = EOM_VIDEO_CLOSE, .handle = decoder->session};
  vaapi_video_request(&req);
  decoder->session = 0;
}

static VAStatus open_decoder(struct vaapi_h264_decoder *decoder, const uint8_t *sps,
                             size_t sps_size, const uint8_t *pps, size_t pps_size, unsigned width,
                             unsigned height) {
  close_session(decoder);
  eom_video_request req = {.operation = EOM_VIDEO_OPEN_DECODER,
                           .profile = decoder->profile,
                           .width = width,
                           .height = height,
                           .input = (uintptr_t)sps,
                           .input_size = sps_size,
                           .pps = (uintptr_t)pps,
                           .pps_size = pps_size};
  long handle = vaapi_video_request(&req);
  if (handle <= 0)
    return VA_STATUS_ERROR_DECODING_ERROR;
  decoder->session = (uint64_t)handle;
  decoder->sps_size = sps_size;
  decoder->pps_size = pps_size;
  memcpy(decoder->sps, sps, sps_size);
  memcpy(decoder->pps, pps, pps_size);
  return VA_STATUS_SUCCESS;
}

void vaapi_h264_destroy(struct vaapi_h264_decoder *decoder) {
  if (decoder) {
    close_session(decoder);
    clear_replay(decoder);
    free(decoder->sample);
    free(decoder);
  }
}

void vaapi_h264_begin(struct vaapi_h264_decoder *decoder) {
  decoder->have_picture = 0;
  decoder->slice_count = 0;
  decoder->size = 0;
}

static VAStatus append_slices(struct vaapi_h264_decoder *decoder, const uint8_t *data,
                              size_t size) {
  if (!decoder->slice_count)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  for (size_t i = 0; i < decoder->slice_count; i++) {
    const struct slice_range *slice = &decoder->slices[i];
    size_t offset = slice->offset;
    size_t bytes = slice->size;
    if (slice->flags != VA_SLICE_DATA_FLAG_ALL || bytes < 2 || offset > size ||
        bytes > size - offset || decoder->size > EOM_VIDEO_MAX_BYTES - 4 ||
        bytes > EOM_VIDEO_MAX_BYTES - decoder->size - 4)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    /* Learn the PPS reference defaults only from slices that really use
     * them: FFmpeg reports the effective counts, which equal the PPS values
     * exactly when the slice header has no override flag. */
    if (decoder->have_picture) {
      unsigned l0 = 0, l1 = 0;
      int idr = (data[offset] & 31) == 5;
      int parsed = slice_uses_pps_defaults(data + offset, bytes, &decoder->picture, idr, &l0, &l1);
      if (parsed == 1 && (slice->l0_references_minus_one != decoder->l0_default ||
                          slice->l1_references_minus_one != decoder->l1_default)) {
        decoder->l0_default = slice->l0_references_minus_one;
        decoder->l1_default = slice->l1_references_minus_one;
        if (decoder->idr_sample)
          decoder->reconfigure = 1;
      }
    }
    size_t needed = decoder->size + 4 + bytes;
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
    uint8_t *out = decoder->sample + decoder->size;
    out[0] = (uint8_t)(bytes >> 24);
    out[1] = (uint8_t)(bytes >> 16);
    out[2] = (uint8_t)(bytes >> 8);
    out[3] = (uint8_t)bytes;
    memcpy(out + 4, data + offset, bytes);
    decoder->size = needed;
  }
  decoder->slice_count = 0;
  return VA_STATUS_SUCCESS;
}

VAStatus vaapi_h264_render(struct vaapi_h264_decoder *decoder, VABufferType type, const void *data,
                           unsigned size, unsigned count) {
  switch (type) {
  case VAPictureParameterBufferType:
    if (size < sizeof(decoder->picture) || count != 1)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    decoder->picture = *(const VAPictureParameterBufferH264 *)data;
    decoder->have_picture = 1;
    return VA_STATUS_SUCCESS;
  case VAIQMatrixBufferType:
    if (decoder->profile == EOM_VIDEO_H264_HIGH) {
      const VAIQMatrixBufferH264 *matrix = data;
      if (size < sizeof(*matrix) || count != 1)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      /* Reject non-flat matrices rather than silently decoding wrong pixels. */
      const uint8_t *scaling = (const uint8_t *)matrix;
      for (size_t i = 0; i < sizeof(matrix->ScalingList4x4) + sizeof(matrix->ScalingList8x8); i++)
        if (scaling[i] != 16)
          return VA_STATUS_ERROR_UNIMPLEMENTED;
    }
    return VA_STATUS_SUCCESS;
  case VASliceParameterBufferType: {
    const VASliceParameterBufferH264 *parameters = data;
    if (size != sizeof(*parameters) || count > MAX_SLICES - decoder->slice_count)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    for (unsigned i = 0; i < count; i++) {
      const VASliceParameterBufferH264 *slice = &parameters[i];
      decoder->slices[decoder->slice_count++] = (struct slice_range){
          .size = slice->slice_data_size,
          .offset = slice->slice_data_offset,
          .flags = slice->slice_data_flag,
          .type = slice->slice_type,
          .l0_references_minus_one = slice->num_ref_idx_l0_active_minus1,
          .l1_references_minus_one = slice->num_ref_idx_l1_active_minus1,
      };
    }
    return VA_STATUS_SUCCESS;
  }
  case VASliceDataBufferType:
    return append_slices(decoder, data, (size_t)size * count);
  default:
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
}

VAStatus vaapi_h264_end(struct vaapi_h264_decoder *decoder, unsigned width, unsigned height,
                        unsigned visible_width, unsigned visible_height, uint8_t *pixels) {
  if (!decoder->have_picture || decoder->slice_count || decoder->size < 6)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  const VAPictureParameterBufferH264 *pic = &decoder->picture;
  unsigned coded_width = ((unsigned)pic->picture_width_in_mbs_minus1 + 1) * 16;
  unsigned coded_height = ((unsigned)pic->picture_height_in_mbs_minus1 + 1) * 16;
  if (pic->bit_depth_luma_minus8 || pic->bit_depth_chroma_minus8 ||
      pic->seq_fields.bits.chroma_format_idc != 1 || !pic->seq_fields.bits.frame_mbs_only_flag ||
      (decoder->profile != EOM_VIDEO_H264_HIGH && pic->pic_fields.bits.transform_8x8_mode_flag) ||
      pic->seq_fields.bits.pic_order_cnt_type == 1 || visible_width > coded_width ||
      visible_height > coded_height) {
    DEBUG("unsupported picture: depth=%u/%u chroma=%u frame_mbs=%u t8x8=%u poc=%u visible=%ux%u "
          "coded=%ux%u\n",
          pic->bit_depth_luma_minus8, pic->bit_depth_chroma_minus8,
          pic->seq_fields.bits.chroma_format_idc, pic->seq_fields.bits.frame_mbs_only_flag,
          pic->pic_fields.bits.transform_8x8_mode_flag, pic->seq_fields.bits.pic_order_cnt_type,
          visible_width, visible_height, coded_width, coded_height);
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  }
  size_t first_slice = (size_t)decoder->sample[0] << 24 | (size_t)decoder->sample[1] << 16 |
                       (size_t)decoder->sample[2] << 8 | decoder->sample[3];
  int pps_id = read_pps_id(decoder->sample + 4, first_slice);
  if (pps_id < 0) {
    DEBUG("cannot parse the first slice (size=%zu nal=%u)\n", first_slice, decoder->sample[4] & 31);
    return VA_STATUS_ERROR_DECODING_ERROR;
  }
  uint8_t sps[256], pps[256];
  size_t sps_size, pps_size;
  parameter_sets(decoder->profile, pic, (unsigned)pps_id, visible_width, visible_height,
                 decoder->l0_default, decoder->l1_default, sps, &sps_size, pps, &pps_size);
  /* Some VA parameters vary per picture (for example the DPB size), so the
   * rebuilt sets are only authoritative at an IDR: a real stream cannot
   * change its SPS/PPS without starting a new IDR picture. */
  int idr = (decoder->sample[4] & 31) == 5;
  if (!decoder->session && !idr) {
    DEBUG("first picture is not an IDR (nal=%u)\n", decoder->sample[4] & 31);
    return VA_STATUS_ERROR_DECODING_ERROR;
  }
  if (decoder->reconfigure && decoder->idr_sample) {
    /* A later slice revealed the real PPS defaults. Reopen and replay the
     * frames of this GOP so their reference pictures stay consistent. */
    DEBUG("reopening with learned PPS defaults l0=%u l1=%u\n", decoder->l0_default,
          decoder->l1_default);
    VAStatus status = open_decoder(decoder, sps, sps_size, pps, pps_size, decoder->idr_width,
                                   decoder->idr_height);
    if (status)
      return status;
    eom_video_request replay = {.operation = EOM_VIDEO_DECODE,
                                .handle = decoder->session,
                                .input = (uintptr_t)decoder->idr_sample,
                                .input_size = decoder->idr_size,
                                .output = (uintptr_t)decoder->idr_pixels,
                                .output_size =
                                    (size_t)decoder->idr_width * decoder->idr_height * 3 / 2};
    if (vaapi_video_request(&replay))
      return VA_STATUS_ERROR_DECODING_ERROR;
    for (unsigned i = 0; i < decoder->replay_count; i++) {
      eom_video_request frame = {.operation = EOM_VIDEO_DECODE,
                                 .handle = decoder->session,
                                 .input = (uintptr_t)decoder->replay_sample[i],
                                 .input_size = decoder->replay_size[i],
                                 .output = (uintptr_t)decoder->replay_pixels[i],
                                 .output_size = (size_t)width * height * 3 / 2};
      if (vaapi_video_request(&frame))
        return VA_STATUS_ERROR_DECODING_ERROR;
    }
    decoder->replay_count = 0;
    decoder->reconfigure = 0;
  } else if (idr &&
             (!decoder->session || sps_size != decoder->sps_size || pps_size != decoder->pps_size ||
              memcmp(sps, decoder->sps, sps_size) || memcmp(pps, decoder->pps, pps_size))) {
    DEBUG("opening a decoder session (%ux%u, sps=%zu, pps=%zu)\n", width, height, sps_size,
          pps_size);
    if (!decoder->session)
      clear_replay(decoder);
    VAStatus status = open_decoder(decoder, sps, sps_size, pps, pps_size, width, height);
    if (status)
      return status;
  }
  eom_video_request req = {.operation = EOM_VIDEO_DECODE,
                           .handle = decoder->session,
                           .input = (uintptr_t)decoder->sample,
                           .input_size = decoder->size,
                           .output = (uintptr_t)pixels,
                           .output_size = (size_t)width * height * 3 / 2};
  if (vaapi_video_request(&req) != 0) {
    DEBUG("VideoToolbox decode failed (%zu bytes, %ux%u)\n", decoder->size, width, height);
    return VA_STATUS_ERROR_DECODING_ERROR;
  }
  if (idr) {
    clear_replay(decoder);
    decoder->idr_sample = malloc(decoder->size);
    if (decoder->idr_sample) {
      memcpy(decoder->idr_sample, decoder->sample, decoder->size);
      decoder->idr_size = decoder->size;
      decoder->idr_pixels = pixels;
      decoder->idr_width = width;
      decoder->idr_height = height;
    }
  } else if (decoder->idr_sample && decoder->replay_count < 16) {
    uint8_t *copy = malloc(decoder->size);
    if (copy) {
      memcpy(copy, decoder->sample, decoder->size);
      decoder->replay_sample[decoder->replay_count] = copy;
      decoder->replay_size[decoder->replay_count] = decoder->size;
      decoder->replay_pixels[decoder->replay_count] = pixels;
      decoder->replay_count++;
    }
  }
  return VA_STATUS_SUCCESS;
}

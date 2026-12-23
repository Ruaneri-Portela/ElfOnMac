#include "eom/bind/vaapi_hevc.h"
#include "eom/bind/video_bitstream.h"

#include <stdlib.h>
#include <va/va_dec_hevc.h>

struct vaapi_hevc_decoder {
  uint64_t session;
  VAPictureParameterBufferHEVC picture;
  unsigned have_picture, pending_slice;
  uint32_t offset, length;
  uint8_t *sample;
  size_t size, capacity;
  uint8_t headers[3][256];
  size_t sizes[3];
};

static void profile_tier_level(struct video_bits *bits) {
  video_put(bits, 1, 8);                /* general_profile_space/tier_flag/profile_idc */
  video_put(bits, UINT32_C(1) << 30, 32); /* general_profile_compatibility_flag[1] */
  video_put(bits, 9, 4);                /* progressive and frame-only */
  video_put(bits, 0, 32);
  video_put(bits, 0, 12);
  video_put(bits, 153, 8);              /* Level 5.1 */
}

static void layer_ordering(struct video_bits *bits, const VAPictureParameterBufferHEVC *pic) {
  video_put(bits, 0, 1); /* sub_layer_ordering_info_present_flag */
  video_ue(bits, pic->sps_max_dec_pic_buffering_minus1);
  video_ue(bits, pic->pic_fields.bits.NoPicReorderingFlag ? 0 : pic->sps_max_dec_pic_buffering_minus1);
  video_ue(bits, 0); /* max_latency_increase_plus1 */
}

static size_t video_header(const VAPictureParameterBufferHEVC *pic, uint8_t vps[256]) {
  struct video_bits bits = {0};
  video_put(&bits, 0, 4); /* vps_video_parameter_set_id */
  video_put(&bits, 3, 2); /* base_layer_internal/available flags */
  video_put(&bits, 0, 6); /* vps_max_layers_minus1 */
  video_put(&bits, 0, 3); /* vps_max_sub_layers_minus1 */
  video_put(&bits, 1, 1); /* vps_temporal_id_nesting_flag */
  video_put(&bits, 0xffff, 16);
  profile_tier_level(&bits);
  layer_ordering(&bits, pic);
  video_put(&bits, 0, 6); /* vps_max_layer_id */
  video_ue(&bits, 0); /* vps_num_layer_sets_minus1 */
  video_put(&bits, 0, 2); /* no VPS timing or extension */
  return video_nal(vps, (const uint8_t[]){0x40, 1}, 2, &bits);
}

static size_t sequence_header(const VAPictureParameterBufferHEVC *pic, unsigned width,
                              unsigned height, uint8_t sps[256]) {
  struct video_bits bits = {0};
  video_put(&bits, 1, 8); /* VPS 0, one sub-layer, temporal nesting */
  profile_tier_level(&bits);
  video_ue(&bits, 0); /* sps_seq_parameter_set_id */
  video_ue(&bits, 1); /* 4:2:0 */
  video_ue(&bits, pic->pic_width_in_luma_samples);
  video_ue(&bits, pic->pic_height_in_luma_samples);
  unsigned right = (pic->pic_width_in_luma_samples - width) / 2;
  unsigned bottom = (pic->pic_height_in_luma_samples - height) / 2;
  video_put(&bits, right || bottom, 1);
  if (right || bottom) {
    video_ue(&bits, 0);
    video_ue(&bits, right);
    video_ue(&bits, 0);
    video_ue(&bits, bottom);
  }
  video_ue(&bits, 0); /* bit_depth_luma_minus8 */
  video_ue(&bits, 0); /* bit_depth_chroma_minus8 */
  video_ue(&bits, pic->log2_max_pic_order_cnt_lsb_minus4);
  layer_ordering(&bits, pic);
  video_ue(&bits, pic->log2_min_luma_coding_block_size_minus3);
  video_ue(&bits, pic->log2_diff_max_min_luma_coding_block_size);
  video_ue(&bits, pic->log2_min_transform_block_size_minus2);
  video_ue(&bits, pic->log2_diff_max_min_transform_block_size);
  video_ue(&bits, pic->max_transform_hierarchy_depth_inter);
  video_ue(&bits, pic->max_transform_hierarchy_depth_intra);
  video_put(&bits, 0, 1); /* scaling_list_enabled_flag */
  video_put(&bits, pic->pic_fields.bits.amp_enabled_flag, 1);
  video_put(&bits, pic->slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag, 1);
  video_put(&bits, 0, 1); /* pcm_enabled_flag */
  video_ue(&bits, 0); /* short-term reference picture sets are carried by slices */
  video_put(&bits, 0, 1); /* no long-term refs */
  video_put(&bits, pic->slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag, 1);
  video_put(&bits, pic->pic_fields.bits.strong_intra_smoothing_enabled_flag, 1);
  video_put(&bits, 0, 2); /* no VUI or SPS extension */
  return video_nal(sps, (const uint8_t[]){0x42, 1}, 2, &bits);
}

static size_t picture_header(const VAPictureParameterBufferHEVC *pic, unsigned id,
                             uint8_t pps[256]) {
  struct video_bits bits = {0};
  video_ue(&bits, id);
  video_ue(&bits, 0);
  video_put(&bits, pic->slice_parsing_fields.bits.dependent_slice_segments_enabled_flag, 1);
  video_put(&bits, pic->slice_parsing_fields.bits.output_flag_present_flag, 1);
  video_put(&bits, pic->num_extra_slice_header_bits, 3);
  video_put(&bits, pic->pic_fields.bits.sign_data_hiding_enabled_flag, 1);
  video_put(&bits, pic->slice_parsing_fields.bits.cabac_init_present_flag, 1);
  video_ue(&bits, pic->num_ref_idx_l0_default_active_minus1);
  video_ue(&bits, pic->num_ref_idx_l1_default_active_minus1);
  video_se(&bits, pic->init_qp_minus26);
  video_put(&bits, pic->pic_fields.bits.constrained_intra_pred_flag, 1);
  video_put(&bits, pic->pic_fields.bits.transform_skip_enabled_flag, 1);
  video_put(&bits, pic->pic_fields.bits.cu_qp_delta_enabled_flag, 1);
  if (pic->pic_fields.bits.cu_qp_delta_enabled_flag)
    video_ue(&bits, pic->diff_cu_qp_delta_depth);
  video_se(&bits, pic->pps_cb_qp_offset);
  video_se(&bits, pic->pps_cr_qp_offset);
  video_put(&bits, pic->slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag, 1);
  video_put(&bits, pic->pic_fields.bits.weighted_pred_flag, 1);
  video_put(&bits, pic->pic_fields.bits.weighted_bipred_flag, 1);
  video_put(&bits, pic->pic_fields.bits.transquant_bypass_enabled_flag, 1);
  video_put(&bits, 0, 1); /* tiles_enabled_flag */
  video_put(&bits, pic->pic_fields.bits.entropy_coding_sync_enabled_flag, 1);
  video_put(&bits, pic->pic_fields.bits.pps_loop_filter_across_slices_enabled_flag, 1);
  video_put(&bits, 1, 1); /* deblocking_filter_control_present_flag */
  video_put(&bits, pic->slice_parsing_fields.bits.deblocking_filter_override_enabled_flag, 1);
  video_put(&bits, pic->slice_parsing_fields.bits.pps_disable_deblocking_filter_flag, 1);
  if (!pic->slice_parsing_fields.bits.pps_disable_deblocking_filter_flag) {
    video_se(&bits, pic->pps_beta_offset_div2);
    video_se(&bits, pic->pps_tc_offset_div2);
  }
  video_put(&bits, 0, 1); /* pps_scaling_list_data_present_flag */
  video_put(&bits, pic->slice_parsing_fields.bits.lists_modification_present_flag, 1);
  video_ue(&bits, pic->log2_parallel_merge_level_minus2);
  video_put(&bits, pic->slice_parsing_fields.bits.slice_segment_header_extension_present_flag, 1);
  video_put(&bits, 0, 1); /* pps_extension_present_flag */
  return video_nal(pps, (const uint8_t[]){0x44, 1}, 2, &bits);
}

struct vaapi_hevc_decoder *vaapi_hevc_create(void) {
  return calloc(1, sizeof(struct vaapi_hevc_decoder));
}

static void close_session(struct vaapi_hevc_decoder *decoder) {
  if (decoder->session) {
    eom_video_request req = {.operation = EOM_VIDEO_CLOSE, .handle = decoder->session};
    vaapi_video_request(&req);
    decoder->session = 0;
  }
}

void vaapi_hevc_destroy(struct vaapi_hevc_decoder *decoder) {
  if (decoder) {
    close_session(decoder);
    free(decoder->sample);
    free(decoder);
  }
}

void vaapi_hevc_begin(struct vaapi_hevc_decoder *decoder) {
  decoder->size = 0;
  decoder->have_picture = 0;
  decoder->pending_slice = 0;
}

VAStatus vaapi_hevc_render(struct vaapi_hevc_decoder *decoder, VABufferType type,
                           const void *data, unsigned size, unsigned count) {
  if (count != 1)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  switch (type) {
  case VAPictureParameterBufferType:
    if (size < sizeof(decoder->picture))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->picture, data, sizeof(decoder->picture));
    decoder->have_picture = 1;
    return VA_STATUS_SUCCESS;
  case VASliceParameterBufferType: {
    const VASliceParameterBufferHEVC *slice = data;
    if (size < sizeof(*slice) || decoder->pending_slice || slice->slice_data_size < 3 ||
        slice->slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    decoder->pending_slice = 1;
    decoder->offset = slice->slice_data_offset;
    decoder->length = slice->slice_data_size;
    return VA_STATUS_SUCCESS;
  }
  case VASliceDataBufferType: {
    size_t len = decoder->length;
    if (!decoder->pending_slice || decoder->offset > size || len > size - decoder->offset ||
        decoder->size > EOM_VIDEO_MAX_BYTES - 4 || len > EOM_VIDEO_MAX_BYTES - 4 - decoder->size)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    size_t needed = decoder->size + 4 + len;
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
    out[0] = (uint8_t)(len >> 24);
    out[1] = (uint8_t)(len >> 16);
    out[2] = (uint8_t)(len >> 8);
    out[3] = (uint8_t)len;
    memcpy(out + 4, (const uint8_t *)data + decoder->offset, len);
    decoder->size = needed;
    decoder->pending_slice = 0;
    return VA_STATUS_SUCCESS;
  }
  default:
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
}

VAStatus vaapi_hevc_end(struct vaapi_hevc_decoder *decoder, unsigned width, unsigned height,
                        unsigned visible_width, unsigned visible_height, uint8_t *pixels) {
  if (!decoder->have_picture || decoder->pending_slice || decoder->size < 7)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  const VAPictureParameterBufferHEVC *pic = &decoder->picture;
  if (pic->bit_depth_luma_minus8 || pic->bit_depth_chroma_minus8 || pic->pic_fields.bits.pcm_enabled_flag ||
      pic->pic_fields.bits.scaling_list_enabled_flag || pic->pic_fields.bits.tiles_enabled_flag ||
      pic->pic_fields.bits.chroma_format_idc != 1 || pic->num_short_term_ref_pic_sets ||
      pic->slice_parsing_fields.bits.long_term_ref_pics_present_flag ||
      visible_width > pic->pic_width_in_luma_samples || visible_height > pic->pic_height_in_luma_samples)
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  const uint8_t *sample = decoder->sample;
  size_t first = (size_t)sample[0] << 24 | (size_t)sample[1] << 16 | (size_t)sample[2] << 8 | sample[3];
  unsigned nal_type = (sample[4] >> 1) & 63;
  if (nal_type > 31)
    return VA_STATUS_ERROR_DECODING_ERROR;
  int irap = nal_type >= 16 && nal_type <= 23;
  struct video_bit_reader bits = {.current = sample + 6, .end = sample + 4 + first};
  if (video_bit(&bits) != 1 || (irap && video_bit(&bits) < 0))
    return VA_STATUS_ERROR_DECODING_ERROR;
  int id = video_read_ue(&bits);
  if (id < 0 || id > 63)
    return VA_STATUS_ERROR_DECODING_ERROR;
  uint8_t headers[3][256];
  size_t sizes[] = {video_header(pic, headers[0]),
                    sequence_header(pic, visible_width, visible_height, headers[1]),
                    picture_header(pic, (unsigned)id, headers[2])};
  int changed = !decoder->session;
  for (unsigned i = 0; i < 3; i++)
    changed |= sizes[i] != decoder->sizes[i] || memcmp(headers[i], decoder->headers[i], sizes[i]);
  if (changed) {
    if (!irap)
      return VA_STATUS_ERROR_DECODING_ERROR;
    close_session(decoder);
    eom_video_request open = {.operation = EOM_VIDEO_OPEN_DECODER,
                              .profile = EOM_VIDEO_HEVC_MAIN,
                              .width = width, .height = height,
                              .vps = (uintptr_t)headers[0], .vps_size = sizes[0],
                              .input = (uintptr_t)headers[1], .input_size = sizes[1],
                              .pps = (uintptr_t)headers[2], .pps_size = sizes[2]};
    long handle = vaapi_video_request(&open);
    if (handle <= 0)
      return VA_STATUS_ERROR_DECODING_ERROR;
    decoder->session = (uint64_t)handle;
    for (unsigned i = 0; i < 3; i++) {
      decoder->sizes[i] = sizes[i];
      memcpy(decoder->headers[i], headers[i], sizes[i]);
    }
  }
  eom_video_request req = {.operation = EOM_VIDEO_DECODE, .handle = decoder->session,
                           .input = (uintptr_t)sample, .input_size = decoder->size,
                           .output = (uintptr_t)pixels, .output_size = (size_t)width * height * 3 / 2};
  return vaapi_video_request(&req) == 0 ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_DECODING_ERROR;
}

/* AV1 decode for the VideoToolbox VA-API shim.
 *
 * FFmpeg hands the driver the decoded picture parameters and the tile data,
 * but not the sequence or frame header OBUs. VideoToolbox wants a complete
 * temporal unit, so this file rebuilds both headers from the VA structures
 * and re-emits the tile groups with a known tile-size field width. */
#include "eom/bind/vaapi_av1.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <va/va_dec_av1.h>

#include "eom/video_bridge.h"

enum {
  MAX_TILE_PARAMS = 4096,
  MAX_TILE_GROUPS = 1024,
  MAX_TILE_COLS = 64,
  MAX_TILE_ROWS = 64,
  MAX_TILE_WIDTH = 4096,
  MAX_TILE_AREA = 4096 * 2304,
  SUPERRES_NUM = 8,
  SUPERRES_DENOM_MIN = 9,
  PRIMARY_REF_NONE = 7,
  GM_ABS_ALPHA_BITS = 12,
  GM_ALPHA_PREC_BITS = 15,
  GM_ABS_TRANS_ONLY_BITS = 9,
  GM_TRANS_ONLY_PREC_BITS = 3,
  GM_ABS_TRANS_BITS = 12,
  GM_TRANS_PREC_BITS = 6,
  WARPEDMODEL_PREC_BITS = 16,
  NUM_REF_FRAMES = 8,
  REFS_PER_FRAME = 7,
};

static int debug_enabled(void) {
  static int enabled = -1;
  if (enabled < 0)
    enabled = getenv("EOM_VAAPI_DEBUG") != NULL;
  return enabled;
}
#define DEBUG(...)                                                                                 \
  do {                                                                                             \
    if (debug_enabled())                                                                           \
      fprintf(stderr, "[VAAPI-AV1] " __VA_ARGS__);                                                  \
  } while (0)

static int ilog2u(unsigned value) { return value ? 31 - __builtin_clz(value) : 0; }

/* ---------------------------------------------------------------- bit writer */

struct bits {
  uint8_t *data;
  size_t capacity, count;
  int failed;
};

static void bits_grow(struct bits *bits, size_t extra) {
  size_t bytes = (bits->count + extra + 7) / 8;
  if (bytes <= bits->capacity)
    return;
  size_t capacity = bits->capacity ? bits->capacity : 64;
  while (capacity < bytes)
    capacity *= 2;
  uint8_t *data = realloc(bits->data, capacity);
  if (!data) {
    bits->failed = 1;
    return;
  }
  memset(data + bits->capacity, 0, capacity - bits->capacity);
  bits->data = data;
  bits->capacity = capacity;
}

static void bits_put(struct bits *bits, unsigned value, unsigned count) {
  if (!count)
    return;
  bits_grow(bits, count);
  if (bits->failed)
    return;
  while (count--) {
    size_t bit = bits->count++;
    bits->data[bit >> 3] |= ((value >> count) & 1) << (7 - (bit & 7));
  }
}

static void bits_signed(struct bits *bits, int value, unsigned width) {
  bits_put(bits, (unsigned)value & ((1u << width) - 1), width);
}

/* AV1 ns(n): uniform non-symmetric code for values in [0, n]. */
static void bits_ns(struct bits *bits, unsigned n, unsigned value) {
  if (!n) {
    bits_put(bits, 0, 0);
    return;
  }
  unsigned width = ilog2u(n) + 1;
  unsigned m = (1u << width) - n;
  if (value < m) {
    bits_put(bits, value, width - 1);
  } else {
    unsigned v = m + ((value - m) >> 1);
    bits_put(bits, v, width - 1);
    bits_put(bits, (value - m) & 1, 1);
  }
}

/* AV1 increment(value, min, max). */
static void bits_increment(struct bits *bits, unsigned value, unsigned min, unsigned max) {
  if (value < min)
    value = min;
  if (value > max)
    value = max;
  unsigned length = value == max ? max - min : value - min + 1;
  for (unsigned i = 0; i < length; i++)
    bits_put(bits, i == length - 1 && value != max ? 0 : 1, 1);
}

/* AV1 subexp(range_max), used by global motion parameters. */
static void bits_subexp(struct bits *bits, unsigned range_max, unsigned value) {
  unsigned max_len = ilog2u(range_max - 1) - 3;
  unsigned range_bits, range_offset, length;
  if (value < 8) {
    range_bits = 3;
    range_offset = 0;
    length = 0;
  } else {
    range_bits = ilog2u(value);
    length = range_bits - 2;
    if (length > max_len) {
      range_bits--;
      length = max_len;
    }
    range_offset = 1u << range_bits;
  }
  bits_increment(bits, length, 0, max_len);
  if (length < max_len)
    bits_put(bits, value - range_offset, range_bits);
  else
    bits_ns(bits, range_max - range_offset, value - range_offset);
}

static void bits_trailing(struct bits *bits) {
  bits_put(bits, 1, 1);
  while (bits->count & 7)
    bits_put(bits, 0, 1);
}

/* ------------------------------------------------------------- byte buffer */

struct bytes {
  uint8_t *data;
  size_t size, capacity;
};

static int bytes_append(struct bytes *bytes, const void *data, size_t size) {
  if (!size)
    return 0;
  if (bytes->size + size > bytes->capacity) {
    size_t capacity = bytes->capacity ? bytes->capacity : 256;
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

static void bytes_free(struct bytes *bytes) {
  free(bytes->data);
  memset(bytes, 0, sizeof(*bytes));
}

static int append_obu(struct bytes *out, unsigned type, const struct bits *payload) {
  uint8_t header = (uint8_t)((type << 3) | 0x02);
  if (bytes_append(out, &header, 1))
    return -1;
  size_t size = (payload->count + 7) / 8, value = size;
  uint8_t leb[8];
  unsigned length = 0;
  do {
    leb[length] = value & 0x7f;
    value >>= 7;
    if (value)
      leb[length] |= 0x80;
    length++;
  } while (value);
  return bytes_append(out, leb, length) || bytes_append(out, payload->data, size) ? -1 : 0;
}

static int append_temporal_delimiter(struct bytes *out) {
  static const uint8_t delimiter[] = {0x12, 0x00};
  return bytes_append(out, delimiter, sizeof(delimiter));
}

/* --------------------------------------------------------- sequence state */

struct seq_params {
  unsigned profile, order_hint_bits, bit_depth_idx, matrix_coefficients;
  unsigned still_picture, use_128x128, filter_intra, intra_edge_filter;
  unsigned interintra_compound, masked_compound, dual_filter;
  unsigned order_hint, jnt_comp, cdef, mono_chrome, color_range;
  unsigned subsampling_x, subsampling_y, film_grain_params_present;
  unsigned enable_restoration, enable_superres, separate_uv_delta_q;
  unsigned width, height;
};

static int seq_from_picture(struct seq_params *seq, const VADecPictureParameterBufferAV1 *pic,
                            unsigned width, unsigned height) {
  if (pic->profile != 0 || pic->bit_depth_idx != 0)
    return -1;
  memset(seq, 0, sizeof(*seq));
  seq->profile = pic->profile;
  seq->order_hint_bits = pic->order_hint_bits_minus_1 + 1;
  seq->bit_depth_idx = pic->bit_depth_idx;
  seq->matrix_coefficients = pic->matrix_coefficients;
  seq->still_picture = pic->seq_info_fields.fields.still_picture;
  seq->use_128x128 = pic->seq_info_fields.fields.use_128x128_superblock;
  seq->filter_intra = pic->seq_info_fields.fields.enable_filter_intra;
  seq->intra_edge_filter = pic->seq_info_fields.fields.enable_intra_edge_filter;
  seq->interintra_compound = pic->seq_info_fields.fields.enable_interintra_compound;
  seq->masked_compound = pic->seq_info_fields.fields.enable_masked_compound;
  seq->dual_filter = pic->seq_info_fields.fields.enable_dual_filter;
  seq->order_hint = pic->seq_info_fields.fields.enable_order_hint;
  seq->jnt_comp = pic->seq_info_fields.fields.enable_jnt_comp;
  seq->cdef = pic->seq_info_fields.fields.enable_cdef;
  seq->mono_chrome = pic->seq_info_fields.fields.mono_chrome;
  seq->color_range = pic->seq_info_fields.fields.color_range;
  seq->subsampling_x = pic->seq_info_fields.fields.subsampling_x;
  seq->subsampling_y = pic->seq_info_fields.fields.subsampling_y;
  seq->film_grain_params_present = pic->seq_info_fields.fields.film_grain_params_present;
  /* These sequence tools only add syntax whose frame-level values come
   * from the picture parameters. Keeping them enabled avoids a decoder
   * reset when a later frame starts using them. */
  seq->enable_restoration = 1;
  seq->enable_superres = 1;
  seq->separate_uv_delta_q = 1;
  seq->width = width;
  seq->height = height;
  /* NV12 surfaces can only carry 8-bit 4:2:0, non-monochrome pictures. */
  if (seq->bit_depth_idx || seq->mono_chrome || !seq->subsampling_x || !seq->subsampling_y)
    return -1;
  if (!seq->order_hint)
    seq->order_hint_bits = 0;
  return 0;
}

static int build_sequence_header(struct bytes *out, const struct seq_params *seq) {
  struct bits bits = {0};
  bits_put(&bits, seq->profile, 3);
  bits_put(&bits, seq->still_picture, 1);
  bits_put(&bits, 0, 1); /* reduced_still_picture_header */
  bits_put(&bits, 0, 1); /* timing_info_present_flag */
  bits_put(&bits, 0, 1); /* initial_display_delay_present_flag */
  bits_put(&bits, 0, 5); /* operating_points_cnt_minus_1 */
  bits_put(&bits, 0, 12); /* operating_point_idc */
  bits_put(&bits, 31, 5); /* seq_level_idx: high level accepts any size */
  bits_put(&bits, 0, 1); /* seq_tier (level > 7) */
  bits_put(&bits, 15, 4); /* frame_width_bits_minus_1 */
  bits_put(&bits, 15, 4); /* frame_height_bits_minus_1 */
  bits_put(&bits, seq->width - 1, 16);
  bits_put(&bits, seq->height - 1, 16);
  bits_put(&bits, 0, 1); /* frame_id_numbers_present_flag */
  bits_put(&bits, seq->use_128x128, 1);
  bits_put(&bits, seq->filter_intra, 1);
  bits_put(&bits, seq->intra_edge_filter, 1);
  bits_put(&bits, seq->interintra_compound, 1);
  bits_put(&bits, seq->masked_compound, 1);
  bits_put(&bits, 1, 1); /* enable_warped_motion */
  bits_put(&bits, seq->dual_filter, 1);
  bits_put(&bits, seq->order_hint, 1);
  if (seq->order_hint) {
    bits_put(&bits, seq->jnt_comp, 1);
    bits_put(&bits, 1, 1); /* enable_ref_frame_mvs */
  }
  bits_put(&bits, 1, 1); /* seq_choose_screen_content_tools */
  bits_put(&bits, 1, 1); /* seq_choose_integer_mv */
  if (seq->order_hint)
    bits_put(&bits, seq->order_hint_bits - 1, 3);
  bits_put(&bits, seq->enable_superres, 1);
  bits_put(&bits, seq->cdef, 1);
  bits_put(&bits, seq->enable_restoration, 1);
  /* color_config(): 8-bit, 4:2:0, unknown chroma position. */
  bits_put(&bits, 0, 1); /* high_bitdepth */
  bits_put(&bits, 0, 1); /* mono_chrome */
  bits_put(&bits, 0, 1); /* color_description_present_flag */
  bits_put(&bits, seq->color_range, 1);
  bits_put(&bits, 0, 2); /* chroma_sample_position */
  bits_put(&bits, seq->separate_uv_delta_q, 1);
  bits_put(&bits, 0, 1); /* film_grain_params_present */
  bits_trailing(&bits);
  int result = bits.failed ? -1 : append_obu(out, 1, &bits);
  free(bits.data);
  return result;
}

/* -------------------------------------------------------------- tile state */

struct tile_layout {
  unsigned sb_cols, sb_rows, max_tile_width_sb, max_tile_area_sb;
  int min_log2_cols, max_log2_cols, max_log2_rows, min_log2_tiles;
  unsigned cols, rows;
  int cols_log2, rows_log2;
  int uniform;
  unsigned coded_width, coded_height;
  unsigned tile_size_bytes_minus_1;
};

static int tile_log2(int block, int target) {
  int k = 0;
  while ((block << k) < target)
    k++;
  return k;
}

static int find_tile_log2(int sb, int min, int max, unsigned tiles, const uint16_t *sizes) {
  for (int log2 = min; log2 <= max; log2++) {
    int tile_sb = (sb + (1 << log2) - 1) >> log2;
    int count = (sb + tile_sb - 1) / tile_sb;
    if ((unsigned)count != tiles)
      continue;
    int start = 0, matches = 1;
    for (int i = 0; start < sb; i++, start += tile_sb) {
      int expected = i == count - 1 ? sb - (count - 1) * tile_sb - 1 : tile_sb - 1;
      if (sizes && sizes[i] && sizes[i] != expected) {
        matches = 0;
        break;
      }
    }
    if (matches)
      return log2;
  }
  return -1;
}

static int compute_layout(struct tile_layout *layout, const VADecPictureParameterBufferAV1 *pic,
                          unsigned use_128x128) {
  unsigned upscaled_width = pic->frame_width_minus1 + 1;
  unsigned denom = pic->pic_info_fields.bits.use_superres
                       ? pic->superres_scale_denominator
                       : SUPERRES_NUM;
  layout->coded_width = (upscaled_width * SUPERRES_NUM + denom / 2) / denom;
  layout->coded_height = pic->frame_height_minus1 + 1;
  if (!layout->coded_width || !layout->coded_height)
    return -1;
  int mi_cols = 2 * ((layout->coded_width + 7) >> 3);
  int mi_rows = 2 * ((layout->coded_height + 7) >> 3);
  int sb_shift = use_128x128 ? 5 : 4;
  int sb_size = sb_shift + 2;
  layout->sb_cols = (mi_cols + (1 << sb_shift) - 1) >> sb_shift;
  layout->sb_rows = (mi_rows + (1 << sb_shift) - 1) >> sb_shift;
  layout->max_tile_width_sb = MAX_TILE_WIDTH >> sb_size;
  layout->max_tile_area_sb = MAX_TILE_AREA >> (2 * sb_size);
  layout->min_log2_cols = tile_log2((int)layout->max_tile_width_sb, (int)layout->sb_cols);
  layout->max_log2_cols = tile_log2(1, (int)(layout->sb_cols < MAX_TILE_COLS ? layout->sb_cols
                                                                            : MAX_TILE_COLS));
  layout->max_log2_rows = tile_log2(1, (int)(layout->sb_rows < MAX_TILE_ROWS ? layout->sb_rows
                                                                            : MAX_TILE_ROWS));
  int area_log2 =
      tile_log2((int)layout->max_tile_area_sb, (int)(layout->sb_rows * layout->sb_cols));
  layout->min_log2_tiles =
      layout->min_log2_cols > area_log2 ? layout->min_log2_cols : area_log2;
  layout->uniform = pic->pic_info_fields.bits.uniform_tile_spacing_flag;
  if (layout->uniform) {
    int log2 = find_tile_log2((int)layout->sb_cols, layout->min_log2_cols, layout->max_log2_cols,
                              pic->tile_cols, pic->width_in_sbs_minus_1);
    int rows_min = layout->min_log2_tiles - log2;
    if (rows_min < 0)
      rows_min = 0;
    int rows_log2 = log2 < 0 ? -1 : find_tile_log2((int)layout->sb_rows, rows_min,
                                                  layout->max_log2_rows, pic->tile_rows,
                                                  pic->height_in_sbs_minus_1);
    if (log2 >= 0 && rows_log2 >= 0) {
      layout->cols_log2 = log2;
      layout->rows_log2 = rows_log2;
      layout->cols = pic->tile_cols;
      layout->rows = pic->tile_rows;
      return 0;
    }
    layout->uniform = 0;
  }
  int start = 0, cols = 0;
  while (start < (int)layout->sb_cols && cols < MAX_TILE_COLS) {
    int size = pic->width_in_sbs_minus_1[cols] + 1;
    if (!size || start + size > (int)layout->sb_cols)
      return -1;
    start += size;
    cols++;
  }
  if (start != (int)layout->sb_cols)
    return -1;
  start = 0;
  int rows = 0;
  while (start < (int)layout->sb_rows && rows < MAX_TILE_ROWS) {
    int size = pic->height_in_sbs_minus_1[rows] + 1;
    if (!size || start + size > (int)layout->sb_rows)
      return -1;
    start += size;
    rows++;
  }
  if (start != (int)layout->sb_rows)
    return -1;
  layout->cols = cols;
  layout->rows = rows;
  layout->cols_log2 = tile_log2(1, cols);
  layout->rows_log2 = tile_log2(1, rows);
  return 0;
}

/* ------------------------------------------------------------ frame state */

struct ref_state {
  uint32_t order_hint[NUM_REF_FRAMES];
  int32_t gm[NUM_REF_FRAMES][REFS_PER_FRAME][6];
};

static int relative_dist(const struct seq_params *seq, unsigned a, unsigned b) {
  int diff = (int)a - (int)b;
  int m = 1 << (seq->order_hint_bits - 1);
  return (diff & (m - 1)) - (diff & m);
}

static int inverse_recenter(int r, unsigned v) {
  if ((int)v > 2 * r)
    return (int)v;
  if (v & 1)
    return r - (int)((v + 1) >> 1);
  return r + (int)(v >> 1);
}

static int decode_unsigned_subexp(unsigned sub_exp, int mx, int r) {
  if ((r << 1) <= mx)
    return inverse_recenter(r, sub_exp);
  return mx - 1 - inverse_recenter(mx - 1 - r, sub_exp);
}

static int gm_parameter(int sub_exp, int abs_bits, int prec_bits, int idx, int prev) {
  int mx = 1 << abs_bits;
  int prec_diff = WARPEDMODEL_PREC_BITS - prec_bits;
  int sub = (idx % 3) == 2 ? (1 << prec_bits) : 0;
  int round = (idx % 3) == 2 ? (1 << WARPEDMODEL_PREC_BITS) : 0;
  int r = (prev >> prec_diff) - sub;
  int low = -mx;
  int decoded = decode_unsigned_subexp(sub_exp, mx + 1 + mx, r + mx) + low;
  return (decoded << prec_diff) + round;
}

static int gm_abs_bits(int type, int idx, int allow_high_precision) {
  if (idx >= 2)
    return GM_ABS_ALPHA_BITS;
  if (type == 1)
    return GM_ABS_TRANS_ONLY_BITS - !allow_high_precision;
  return GM_ABS_TRANS_BITS;
}

static int gm_prec_bits(int type, int idx, int allow_high_precision) {
  if (idx >= 2)
    return GM_ALPHA_PREC_BITS;
  if (type == 1)
    return GM_TRANS_ONLY_PREC_BITS - !allow_high_precision;
  return GM_TRANS_PREC_BITS;
}

/* Pick the subexp symbol whose decoded value is closest to the target. */
static unsigned gm_symbol(int target, int abs_bits, int prec_bits, int idx, int prev) {
  unsigned num_syms = 2u * (1u << abs_bits) + 1;
  unsigned best = 0;
  int best_error = -1;
  for (unsigned symbol = 0; symbol < num_syms; symbol++) {
    int value = gm_parameter((int)symbol, abs_bits, prec_bits, idx, prev);
    int error = value > target ? value - target : target - value;
    if (best_error < 0 || error < best_error) {
      best = symbol;
      best_error = error;
      if (!error)
        break;
    }
  }
  return best;
}

static void write_delta_q(struct bits *bits, int value) {
  bits_put(bits, value != 0, 1);
  if (value)
    bits_signed(bits, value, 7);
}

static int coded_lossless(const VADecPictureParameterBufferAV1 *pic) {
  for (unsigned i = 0; i < 8; i++) {
    int qindex = pic->base_qindex;
    if (pic->seg_info.feature_mask[i] & 1)
      qindex += pic->seg_info.feature_data[i][0];
    if (qindex < 0)
      qindex = 0;
    if (qindex > 255)
      qindex = 255;
    if (qindex || pic->y_dc_delta_q || pic->u_ac_delta_q || pic->u_dc_delta_q ||
        pic->v_ac_delta_q || pic->v_dc_delta_q)
      return 0;
  }
  return 1;
}

static int skip_mode_allowed(const struct seq_params *seq,
                             const VADecPictureParameterBufferAV1 *pic,
                             const struct ref_state *refs, int frame_is_intra,
                             int reference_select) {
  if (frame_is_intra || !reference_select || !seq->order_hint)
    return 0;
  int forward_idx = -1, backward_idx = -1, forward_hint = 0, backward_hint = 0;
  for (int i = 0; i < REFS_PER_FRAME; i++) {
    int hint = (int)refs->order_hint[pic->ref_frame_idx[i]];
    int dist = relative_dist(seq, (unsigned)hint, pic->order_hint);
    if (dist < 0) {
      if (forward_idx < 0 || relative_dist(seq, (unsigned)hint, (unsigned)forward_hint) > 0) {
        forward_idx = i;
        forward_hint = hint;
      }
    } else if (dist > 0) {
      if (backward_idx < 0 || relative_dist(seq, (unsigned)hint, (unsigned)backward_hint) < 0) {
        backward_idx = i;
        backward_hint = hint;
      }
    }
  }
  if (forward_idx < 0)
    return 0;
  if (backward_idx >= 0)
    return 1;
  int second_forward_idx = -1, second_forward_hint = 0;
  for (int i = 0; i < REFS_PER_FRAME; i++) {
    int hint = (int)refs->order_hint[pic->ref_frame_idx[i]];
    if (relative_dist(seq, (unsigned)hint, (unsigned)forward_hint) < 0) {
      if (second_forward_idx < 0 ||
          relative_dist(seq, (unsigned)hint, (unsigned)second_forward_hint) > 0) {
        second_forward_idx = i;
        second_forward_hint = hint;
      }
    }
  }
  return second_forward_idx >= 0;
}

static void write_tile_info(struct bits *bits, const VADecPictureParameterBufferAV1 *pic,
                            const struct tile_layout *layout) {
  if (layout->uniform) {
    bits_put(bits, 1, 1);
    bits_increment(bits, (unsigned)layout->cols_log2, (unsigned)layout->min_log2_cols,
                   (unsigned)layout->max_log2_cols);
    int rows_min = layout->min_log2_tiles - layout->cols_log2;
    if (rows_min < 0)
      rows_min = 0;
    bits_increment(bits, (unsigned)layout->rows_log2, (unsigned)rows_min,
                   (unsigned)layout->max_log2_rows);
  } else {
    bits_put(bits, 0, 1);
    int start = 0, widest = 0;
    for (int i = 0; start < (int)layout->sb_cols && i < MAX_TILE_COLS; i++) {
      int max_width = (int)layout->sb_cols - start;
      if (max_width > (int)layout->max_tile_width_sb)
        max_width = (int)layout->max_tile_width_sb;
      unsigned size = pic->width_in_sbs_minus_1[i];
      bits_ns(bits, (unsigned)max_width, size);
      start += size + 1;
      if ((int)(size + 1) > widest)
        widest = size + 1;
    }
    int max_area = layout->min_log2_tiles > 0
                       ? (int)(layout->sb_rows * layout->sb_cols) >> (layout->min_log2_tiles + 1)
                       : (int)(layout->sb_rows * layout->sb_cols);
    int max_height = max_area / widest;
    if (max_height < 1)
      max_height = 1;
    start = 0;
    for (int i = 0; start < (int)layout->sb_rows && i < MAX_TILE_ROWS; i++) {
      int max = (int)layout->sb_rows - start;
      if (max > max_height)
        max = max_height;
      bits_ns(bits, (unsigned)max, pic->height_in_sbs_minus_1[i]);
      start += pic->height_in_sbs_minus_1[i] + 1;
    }
  }
  if (layout->cols_log2 > 0 || layout->rows_log2 > 0) {
    unsigned id = pic->context_update_tile_id;
    if (id >= layout->cols * layout->rows)
      id = 0;
    bits_put(bits, id, (unsigned)(layout->cols_log2 + layout->rows_log2));
    bits_put(bits, layout->tile_size_bytes_minus_1, 2);
  }
}

static int build_frame_header(struct bytes *out, const VADecPictureParameterBufferAV1 *pic,
                              const struct seq_params *seq, const struct ref_state *refs,
                              const struct tile_layout *layout, unsigned refresh,
                              const int32_t gm[REFS_PER_FRAME][6]) {
  struct bits bits = {0};
  int frame_type = (int)pic->pic_info_fields.bits.frame_type;
  int show = pic->pic_info_fields.bits.show_frame;
  int error_resilient = pic->pic_info_fields.bits.error_resilient_mode;
  int frame_is_intra = frame_type == 0 || frame_type == 2;
  int allow_high_precision = 0;
  unsigned order_hint_bits = seq->order_hint ? seq->order_hint_bits : 0;
  if (frame_type == 3 || (frame_type == 0 && show))
    error_resilient = 1;

  bits_put(&bits, 0, 1); /* show_existing_frame */
  bits_put(&bits, (unsigned)frame_type, 2);
  bits_put(&bits, show, 1);
  if (!show)
    bits_put(&bits, pic->pic_info_fields.bits.showable_frame, 1);
  if (frame_type != 3 && !(frame_type == 0 && show))
    bits_put(&bits, error_resilient, 1);
  bits_put(&bits, pic->pic_info_fields.bits.disable_cdf_update, 1);
  bits_put(&bits, pic->pic_info_fields.bits.allow_screen_content_tools, 1);
  if (pic->pic_info_fields.bits.allow_screen_content_tools)
    bits_put(&bits, pic->pic_info_fields.bits.force_integer_mv, 1);
  int force_integer = pic->pic_info_fields.bits.allow_screen_content_tools &&
                      pic->pic_info_fields.bits.force_integer_mv;
  int override = frame_type == 3; /* switch frames infer frame_size_override_flag */
  if (frame_type != 3)
    bits_put(&bits, 0, 1); /* frame_size_override_flag */
  if (order_hint_bits)
    bits_put(&bits, pic->order_hint, order_hint_bits);
  if (!frame_is_intra && !error_resilient)
    bits_put(&bits, pic->primary_ref_frame, 3);
  if (frame_type == 3 || (frame_type == 0 && show)) {
    refresh = 255;
  } else {
    bits_put(&bits, refresh, 8);
  }
  if ((!frame_is_intra || refresh != 255) && seq->order_hint) {
    for (unsigned i = 0; i < NUM_REF_FRAMES; i++) {
      if (error_resilient)
        bits_put(&bits, refs->order_hint[i], order_hint_bits);
    }
  }

  if (frame_is_intra) {
    if (override) {
      bits_put(&bits, pic->frame_width_minus1, 16);
      bits_put(&bits, pic->frame_height_minus1, 16);
    }
    if (seq->enable_superres) {
      if (pic->pic_info_fields.bits.use_superres) {
        bits_put(&bits, 1, 1);
        bits_put(&bits, pic->superres_scale_denominator - SUPERRES_DENOM_MIN, 3);
      } else {
        bits_put(&bits, 0, 1);
      }
    }
    bits_put(&bits, 0, 1); /* render_and_frame_size_different */
    if (pic->pic_info_fields.bits.allow_screen_content_tools &&
        layout->coded_width == pic->frame_width_minus1 + 1)
      bits_put(&bits, pic->pic_info_fields.bits.allow_intrabc, 1);
  } else {
    if (seq->order_hint)
      bits_put(&bits, 0, 1); /* frame_refs_short_signaling */
    for (unsigned i = 0; i < REFS_PER_FRAME; i++)
      bits_put(&bits, pic->ref_frame_idx[i], 3);
    if (override && !error_resilient) {
      for (unsigned i = 0; i < REFS_PER_FRAME; i++)
        bits_put(&bits, 0, 1); /* found_ref */
    }
    if (override) {
      bits_put(&bits, pic->frame_width_minus1, 16);
      bits_put(&bits, pic->frame_height_minus1, 16);
    }
    if (seq->enable_superres) {
      if (pic->pic_info_fields.bits.use_superres) {
        bits_put(&bits, 1, 1);
        bits_put(&bits, pic->superres_scale_denominator - SUPERRES_DENOM_MIN, 3);
      } else {
        bits_put(&bits, 0, 1);
      }
    }
    bits_put(&bits, 0, 1); /* render_and_frame_size_different */
    if (!force_integer) {
      bits_put(&bits, pic->pic_info_fields.bits.allow_high_precision_mv, 1);
      allow_high_precision = pic->pic_info_fields.bits.allow_high_precision_mv;
    }
    if (pic->interp_filter == 4) {
      bits_put(&bits, 1, 1);
    } else {
      bits_put(&bits, 0, 1);
      bits_put(&bits, pic->interp_filter, 2);
    }
    bits_put(&bits, pic->pic_info_fields.bits.is_motion_mode_switchable, 1);
    if (!error_resilient)
      bits_put(&bits, pic->pic_info_fields.bits.use_ref_frame_mvs, 1);
  }

  if (!pic->pic_info_fields.bits.disable_cdf_update)
    bits_put(&bits, pic->pic_info_fields.bits.disable_frame_end_update_cdf, 1);

  write_tile_info(&bits, pic, layout);

  /* quantization_params() */
  bits_put(&bits, pic->base_qindex, 8);
  write_delta_q(&bits, pic->y_dc_delta_q);
  unsigned diff_uv = pic->u_dc_delta_q != pic->v_dc_delta_q ||
                     pic->u_ac_delta_q != pic->v_ac_delta_q;
  if (seq->separate_uv_delta_q)
    bits_put(&bits, diff_uv, 1);
  write_delta_q(&bits, pic->u_dc_delta_q);
  write_delta_q(&bits, pic->u_ac_delta_q);
  if (seq->separate_uv_delta_q && diff_uv) {
    write_delta_q(&bits, pic->v_dc_delta_q);
    write_delta_q(&bits, pic->v_ac_delta_q);
  }
  bits_put(&bits, pic->qmatrix_fields.bits.using_qmatrix, 1);
  if (pic->qmatrix_fields.bits.using_qmatrix) {
    bits_put(&bits, pic->qmatrix_fields.bits.qm_y, 4);
    bits_put(&bits, pic->qmatrix_fields.bits.qm_u, 4);
    if (seq->separate_uv_delta_q)
      bits_put(&bits, pic->qmatrix_fields.bits.qm_v, 4);
  }

  /* segmentation_params() */
  unsigned primary_none = frame_is_intra || error_resilient;
  bits_put(&bits, pic->seg_info.segment_info_fields.bits.enabled, 1);
  if (pic->seg_info.segment_info_fields.bits.enabled) {
    unsigned update_data;
    if (primary_none) {
      update_data = 1; /* update_map=1, temporal=0 inferred */
    } else {
      bits_put(&bits, pic->seg_info.segment_info_fields.bits.update_map, 1);
      if (pic->seg_info.segment_info_fields.bits.update_map)
        bits_put(&bits, pic->seg_info.segment_info_fields.bits.temporal_update, 1);
      update_data = pic->seg_info.segment_info_fields.bits.update_data;
      bits_put(&bits, update_data, 1);
    }
    static const unsigned widths[8] = {8, 6, 6, 6, 6, 3, 0, 0};
    static const unsigned signs[8] = {1, 1, 1, 1, 1, 0, 0, 0};
    for (unsigned i = 0; i < 8; i++) {
      for (unsigned j = 0; j < 8; j++) {
        if (!update_data)
          continue;
        unsigned enabled = (pic->seg_info.feature_mask[i] >> j) & 1;
        bits_put(&bits, enabled, 1);
        if (enabled && widths[j]) {
          int value = pic->seg_info.feature_data[i][j];
          if (signs[j])
            bits_signed(&bits, value, 1 + widths[j]);
          else
            bits_put(&bits, (unsigned)value, widths[j]);
        }
      }
    }
  }

  /* delta_q_params() and delta_lf_params() */
  int delta_q_present = pic->base_qindex > 0 &&
                        pic->mode_control_fields.bits.delta_q_present_flag;
  if (pic->base_qindex > 0)
    bits_put(&bits, pic->mode_control_fields.bits.delta_q_present_flag, 1);
  if (delta_q_present)
    bits_put(&bits, pic->mode_control_fields.bits.log2_delta_q_res, 2);
  int delta_lf_present = 0;
  if (delta_q_present) {
    if (!pic->pic_info_fields.bits.allow_intrabc) {
      delta_lf_present = pic->mode_control_fields.bits.delta_lf_present_flag;
      bits_put(&bits, delta_lf_present, 1);
    }
    if (delta_lf_present) {
      bits_put(&bits, pic->mode_control_fields.bits.log2_delta_lf_res, 2);
      bits_put(&bits, pic->mode_control_fields.bits.delta_lf_multi, 1);
    }
  }

  int lossless = coded_lossless(pic);
  int allow_intrabc = frame_is_intra && pic->pic_info_fields.bits.allow_screen_content_tools &&
                      pic->pic_info_fields.bits.allow_intrabc &&
                      layout->coded_width == pic->frame_width_minus1 + 1;
  int all_lossless = lossless && layout->coded_width == pic->frame_width_minus1 + 1;

  /* loop_filter_params() */
  if (!lossless && !allow_intrabc) {
    bits_put(&bits, pic->filter_level[0], 6);
    bits_put(&bits, pic->filter_level[1], 6);
    if (pic->filter_level[0] || pic->filter_level[1]) {
      bits_put(&bits, pic->filter_level_u, 6);
      bits_put(&bits, pic->filter_level_v, 6);
    }
    bits_put(&bits, pic->loop_filter_info_fields.bits.sharpness_level, 3);
    unsigned delta_enabled = pic->loop_filter_info_fields.bits.mode_ref_delta_enabled;
    bits_put(&bits, delta_enabled, 1);
    if (delta_enabled) {
      bits_put(&bits, 1, 1); /* mode_ref_delta_update */
      for (unsigned i = 0; i < 8; i++) {
        bits_put(&bits, 1, 1);
        bits_signed(&bits, pic->ref_deltas[i], 7);
      }
      for (unsigned i = 0; i < 2; i++) {
        bits_put(&bits, 1, 1);
        bits_signed(&bits, pic->mode_deltas[i], 7);
      }
    }
  }

  /* cdef_params() */
  if (!lossless && !allow_intrabc && seq->cdef) {
    bits_put(&bits, pic->cdef_damping_minus_3, 2);
    bits_put(&bits, pic->cdef_bits, 2);
    for (unsigned i = 0; i < (1u << pic->cdef_bits); i++) {
      bits_put(&bits, pic->cdef_y_strengths[i] >> 2, 4);
      bits_put(&bits, pic->cdef_y_strengths[i] & 3, 2);
      bits_put(&bits, pic->cdef_uv_strengths[i] >> 2, 4);
      bits_put(&bits, pic->cdef_uv_strengths[i] & 3, 2);
    }
  }

  /* lr_params() */
  if (!all_lossless && !allow_intrabc && seq->enable_restoration) {
    unsigned types[3] = {pic->loop_restoration_fields.bits.yframe_restoration_type,
                         pic->loop_restoration_fields.bits.cbframe_restoration_type,
                         pic->loop_restoration_fields.bits.crframe_restoration_type};
    int uses_lr = 0, uses_chroma_lr = 0;
    for (unsigned i = 0; i < 3; i++) {
      bits_put(&bits, types[i], 2);
      if (types[i]) {
        uses_lr = 1;
        if (i)
          uses_chroma_lr = 1;
      }
    }
    if (uses_lr) {
      bits_increment(&bits, pic->loop_restoration_fields.bits.lr_unit_shift,
                     seq->use_128x128 ? 1 : 0, 2);
      if (uses_chroma_lr)
        bits_put(&bits, pic->loop_restoration_fields.bits.lr_uv_shift, 1);
    }
  }

  /* read_tx_mode() */
  if (!lossless)
    bits_increment(&bits, pic->mode_control_fields.bits.tx_mode, 1, 2);

  /* frame_reference_mode() */
  if (!frame_is_intra)
    bits_put(&bits, pic->mode_control_fields.bits.reference_select, 1);

  /* skip_mode_params() */
  if (skip_mode_allowed(seq, pic, refs, frame_is_intra,
                        pic->mode_control_fields.bits.reference_select))
    bits_put(&bits, pic->mode_control_fields.bits.skip_mode_present, 1);

  /* allow_warped_motion */
  if (!frame_is_intra && !error_resilient)
    bits_put(&bits, pic->pic_info_fields.bits.allow_warped_motion, 1);

  bits_put(&bits, pic->mode_control_fields.bits.reduced_tx_set_used, 1);

  /* global_motion_params() */
  if (!frame_is_intra) {
    int primary_ref = error_resilient ? PRIMARY_REF_NONE : pic->primary_ref_frame;
    for (int ref = 1; ref <= 7; ref++) {
      const VAWarpedMotionParamsAV1 *wm = &pic->wm[ref - 1];
      int type = (int)wm->wmtype;
      int translation = type == 1;
      int rot_zoom = type == 2;
      int affine = type == 3;
      bits_put(&bits, type != 0, 1); /* is_global */
      if (type != 0) {
        bits_put(&bits, rot_zoom, 1);
        if (!rot_zoom)
          bits_put(&bits, translation, 1);
      }
      if (type >= 2) {
        for (int idx = 2; idx < (affine ? 6 : 4); idx++) {
          int prev = primary_ref == (int)PRIMARY_REF_NONE
                         ? ((idx % 3) == 2 ? 1 << WARPEDMODEL_PREC_BITS : 0)
                         : refs->gm[pic->ref_frame_idx[primary_ref]][ref - 1][idx];
          int abs_bits = gm_abs_bits(type, idx, allow_high_precision);
          int prec_bits = gm_prec_bits(type, idx, allow_high_precision);
          unsigned symbol = gm_symbol(wm->wmmat[idx], abs_bits, prec_bits, idx, prev);
          bits_subexp(&bits, 2u * (1u << abs_bits) + 1, symbol);
        }
      }
      if (type >= 1) {
        for (int idx = 0; idx < 2; idx++) {
          int prev = primary_ref == (int)PRIMARY_REF_NONE
                         ? ((idx % 3) == 2 ? 1 << WARPEDMODEL_PREC_BITS : 0)
                         : refs->gm[pic->ref_frame_idx[primary_ref]][ref - 1][idx];
          int abs_bits = gm_abs_bits(type, idx, allow_high_precision);
          int prec_bits = gm_prec_bits(type, idx, allow_high_precision);
          unsigned symbol = gm_symbol(wm->wmmat[idx], abs_bits, prec_bits, idx, prev);
          bits_subexp(&bits, 2u * (1u << abs_bits) + 1, symbol);
        }
      }
    }
  }

  bits_trailing(&bits);
  int result = bits.failed ? -1 : append_obu(out, 3, &bits);
  free(bits.data);
  (void)gm;
  return result;
}

/* --------------------------------------------------------------- decoder */

struct tile_param {
  uint32_t offset, size;
  uint16_t row, column;
};

struct pending_frame {
  int valid;
  VADecPictureParameterBufferAV1 picture;
  uint8_t *tiles;
  size_t tiles_size;
  VASurfaceID surface;
  uint32_t order_hint;
  int32_t gm[REFS_PER_FRAME][6];
  unsigned tile_size_bytes_minus_1;
};

struct vaapi_av1_decoder {
  uint64_t session;
  unsigned session_width, session_height;
  VADecPictureParameterBufferAV1 picture;
  int have_picture;
  struct tile_param params[MAX_TILE_PARAMS];
  unsigned param_count, param_start;
  struct tile_group {
    unsigned first, count;
    size_t data, size;
  } groups[MAX_TILE_GROUPS];
  unsigned group_count;
  struct bytes slice_data;
  struct bytes tiles;
  struct bytes sequence;
  struct seq_params sequence_params;
  int sequence_valid;
  struct ref_state refs;
  struct pending_frame pending;
  uint8_t *scratch;
  size_t scratch_size;
  unsigned dump_index;
};

struct vaapi_av1_decoder *vaapi_av1_create(void) {
  struct vaapi_av1_decoder *decoder = calloc(1, sizeof(*decoder));
  if (decoder) {
    decoder->refs.order_hint[0] = 0;
    for (unsigned i = 0; i < NUM_REF_FRAMES; i++)
      for (unsigned ref = 0; ref < REFS_PER_FRAME; ref++)
        for (unsigned idx = 0; idx < 6; idx++)
          decoder->refs.gm[i][ref][idx] =
              (idx % 3) == 2 ? 1 << WARPEDMODEL_PREC_BITS : 0;
  }
  return decoder;
}

static void close_session(struct vaapi_av1_decoder *decoder) {
  if (!decoder->session)
    return;
  eom_video_request req = {.operation = EOM_VIDEO_CLOSE, .handle = decoder->session};
  vaapi_video_request(&req);
  decoder->session = 0;
}

void vaapi_av1_destroy(struct vaapi_av1_decoder *decoder) {
  if (!decoder)
    return;
  close_session(decoder);
  bytes_free(&decoder->slice_data);
  bytes_free(&decoder->tiles);
  bytes_free(&decoder->sequence);
  free(decoder->pending.tiles);
  free(decoder->scratch);
  free(decoder);
}

void vaapi_av1_begin(struct vaapi_av1_decoder *decoder) {
  decoder->have_picture = 0;
  decoder->param_count = 0;
  decoder->param_start = 0;
  decoder->group_count = 0;
  decoder->slice_data.size = 0;
  decoder->tiles.size = 0;
}

static int append_tile_group(struct bytes *out, const VADecPictureParameterBufferAV1 *picture,
                             const struct tile_param *params, unsigned count,
                             const uint8_t *data, size_t data_size, unsigned width_bytes) {
  unsigned tiles = (unsigned)picture->tile_cols * picture->tile_rows;
  if (!tiles || !count)
    return -1;
  unsigned first = (unsigned)params[0].row * picture->tile_cols + params[0].column;
  unsigned last = (unsigned)params[count - 1].row * picture->tile_cols + params[count - 1].column;
  if (first > last || last >= tiles)
    return -1;
  struct bits header = {0};
  if (tiles > 1) {
    int present = first != 0 || last != tiles - 1;
    bits_put(&header, present, 1);
    if (present) {
      unsigned tile_bits = (unsigned)tile_log2(1, picture->tile_cols) +
                           (unsigned)tile_log2(1, picture->tile_rows);
      bits_put(&header, first, tile_bits);
      bits_put(&header, last, tile_bits);
    }
  }
  while (header.count & 7)
    bits_put(&header, 0, 1);
  struct bytes payload = {0};
  if (bytes_append(&payload, header.data, (header.count + 7) / 8)) {
    free(header.data);
    return -1;
  }
  free(header.data);
  for (unsigned i = 0; i < count; i++) {
    if (params[i].offset > data_size || params[i].size > data_size - params[i].offset) {
      bytes_free(&payload);
      return -1;
    }
    if (i + 1 < count) {
      unsigned size = params[i].size - 1;
      uint8_t field[4];
      for (unsigned j = 0; j < width_bytes; j++)
        field[j] = (uint8_t)(size >> (8 * j));
      if (bytes_append(&payload, field, width_bytes)) {
        bytes_free(&payload);
        return -1;
      }
    }
    if (bytes_append(&payload, data + params[i].offset, params[i].size)) {
      bytes_free(&payload);
      return -1;
    }
  }
  int result = -1;
  if (payload.size <= EOM_VIDEO_MAX_BYTES) {
    struct bits payload_bits = {.data = payload.data, .capacity = payload.size,
                                .count = payload.size * 8};
    result = append_obu(out, 4, &payload_bits);
  }
  bytes_free(&payload);
  return result;
}

VAStatus vaapi_av1_render(struct vaapi_av1_decoder *decoder, VABufferType type, const void *data,
                         unsigned size, unsigned count) {
  switch (type) {
  case VAPictureParameterBufferType:
    if (size < sizeof(decoder->picture) || count != 1)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    memcpy(&decoder->picture, data, sizeof(decoder->picture));
    decoder->have_picture = 1;
    return VA_STATUS_SUCCESS;
  case VASliceParameterBufferType: {
    const VASliceParameterBufferAV1 *slice = data;
    if (size < sizeof(*slice) || count > MAX_TILE_PARAMS - decoder->param_count) {
      DEBUG("slice param rejected: size=%u count=%u expected=%zu stored=%u\n", size, count,
            sizeof(*slice), decoder->param_count);
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    for (unsigned i = 0; i < count; i++) {
      if (slice[i].slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
      struct tile_param *param = &decoder->params[decoder->param_count++];
      param->offset = slice[i].slice_data_offset;
      param->size = slice[i].slice_data_size;
      param->row = slice[i].tile_row;
      param->column = slice[i].tile_column;
    }
    return VA_STATUS_SUCCESS;
  }
  case VASliceDataBufferType: {
    if (!decoder->have_picture || decoder->param_count == decoder->param_start ||
        decoder->group_count == MAX_TILE_GROUPS) {
      DEBUG("slice data without picture/params: picture=%d params=%u groups=%u\n",
            decoder->have_picture, decoder->param_count - decoder->param_start,
            decoder->group_count);
      return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    size_t bytes = (size_t)size * count;
    if (bytes_append(&decoder->slice_data, data, bytes))
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
    struct tile_group *group = &decoder->groups[decoder->group_count++];
    group->first = decoder->param_start;
    group->count = decoder->param_count - decoder->param_start;
    group->data = decoder->slice_data.size - bytes;
    group->size = bytes;
    decoder->param_start = decoder->param_count;
    return VA_STATUS_SUCCESS;
  }
  default:
    return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
  }
}

static int current_gm(const VADecPictureParameterBufferAV1 *picture,
                      int32_t gm[REFS_PER_FRAME][6]) {
  for (unsigned ref = 0; ref < REFS_PER_FRAME; ref++)
    for (unsigned idx = 0; idx < 6; idx++)
      gm[ref][idx] = picture->wm[ref].wmmat[idx];
  return 0;
}

static int decode_sample(struct vaapi_av1_decoder *decoder, const uint8_t *sample, size_t size,
                         uint8_t *output, size_t output_size) {
  eom_video_request req = {.operation = EOM_VIDEO_DECODE,
                           .handle = decoder->session,
                           .input = (uintptr_t)sample,
                           .input_size = size,
                           .output = (uintptr_t)output,
                           .output_size = output_size};
  return vaapi_video_request(&req) == 0 ? 0 : -1;
}

/* Replay the pending frame with the refresh flags the next picture reveals,
 * so the decoder's reference slots match the guest's DPB. */
static void clear_pending(struct vaapi_av1_decoder *decoder) {
  free(decoder->pending.tiles);
  decoder->pending.tiles = NULL;
  decoder->pending.tiles_size = 0;
  decoder->pending.valid = 0;
}

static int replay_pending(struct vaapi_av1_decoder *decoder,
                          const VADecPictureParameterBufferAV1 *next) {
  struct pending_frame *pending = &decoder->pending;
  if (!pending->valid)
    return 0;
  if (!decoder->session) {
    clear_pending(decoder);
    return 0;
  }
  unsigned refresh = 0;
  for (unsigned i = 0; i < NUM_REF_FRAMES; i++)
    if (next->ref_frame_map[i] == pending->surface)
      refresh |= 1u << i;
  struct tile_layout layout;
  if (compute_layout(&layout, &pending->picture, decoder->sequence_params.use_128x128)) {
    clear_pending(decoder);
    return -1;
  }
  layout.tile_size_bytes_minus_1 = pending->tile_size_bytes_minus_1;
  struct bytes header = {0};
  if (build_frame_header(&header, &pending->picture, &decoder->sequence_params, &decoder->refs,
                         &layout, refresh, pending->gm)) {
    bytes_free(&header);
    clear_pending(decoder);
    return -1;
  }
  struct bytes sample = {0};
  int result = -1;
  if (!append_temporal_delimiter(&sample) &&
      !bytes_append(&sample, header.data, header.size) &&
      !bytes_append(&sample, pending->tiles, pending->tiles_size)) {
    size_t needed = (size_t)(pending->picture.frame_width_minus1 + 1) *
                    (pending->picture.frame_height_minus1 + 1) * 3 / 2;
    if (needed > decoder->scratch_size) {
      uint8_t *scratch = realloc(decoder->scratch, needed);
      if (scratch) {
        decoder->scratch = scratch;
        decoder->scratch_size = needed;
      }
    }
    if (needed <= decoder->scratch_size &&
        !decode_sample(decoder, sample.data, sample.size, decoder->scratch, needed))
      result = 0;
  }
  if (!result) {
    for (unsigned i = 0; i < NUM_REF_FRAMES; i++) {
      if (!(refresh & (1u << i)))
        continue;
      decoder->refs.order_hint[i] = pending->order_hint;
      memcpy(decoder->refs.gm[i], pending->gm, sizeof(pending->gm));
    }
  } else {
    DEBUG("reference replay failed (refresh=%02x)\n", refresh);
  }
  bytes_free(&sample);
  bytes_free(&header);
  clear_pending(decoder);
  return result;
}

VAStatus vaapi_av1_end(struct vaapi_av1_decoder *decoder, VASurfaceID target, unsigned width,
                      unsigned height, uint8_t *pixels) {
  const VADecPictureParameterBufferAV1 *picture = &decoder->picture;
  if (!decoder->have_picture || !decoder->group_count ||
      decoder->param_count != decoder->param_start)
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  if (picture->pic_info_fields.bits.large_scale_tile)
    return VA_STATUS_ERROR_UNIMPLEMENTED;
  unsigned upscaled_width = picture->frame_width_minus1 + 1;
  unsigned upscaled_height = picture->frame_height_minus1 + 1;
  if (!width || !height)
    return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
  unsigned max_tile_size = 0;
  for (unsigned g = 0; g < decoder->group_count; g++) {
    const struct tile_group *group = &decoder->groups[g];
    for (unsigned i = group->first; i + 1 < group->first + group->count; i++)
      if (decoder->params[i].size > max_tile_size)
        max_tile_size = decoder->params[i].size;
  }
  unsigned width_bytes = 1;
  while (width_bytes < 4 && max_tile_size > (1u << (8 * width_bytes)))
    width_bytes++;
  for (unsigned g = 0; g < decoder->group_count; g++) {
    const struct tile_group *group = &decoder->groups[g];
    if (append_tile_group(&decoder->tiles, picture, &decoder->params[group->first],
                          group->count, decoder->slice_data.data + group->data, group->size,
                          width_bytes))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
  }
  struct seq_params seq;
  if (seq_from_picture(&seq, picture, upscaled_width, upscaled_height))
    return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
  struct bytes sequence = {0};
  if (build_sequence_header(&sequence, &seq)) {
    bytes_free(&sequence);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  int changed = !decoder->sequence_valid || decoder->sequence.size != sequence.size ||
                memcmp(decoder->sequence.data, sequence.data, sequence.size);
  if (changed) {
    DEBUG("new sequence %ux%u (order_hint=%u)\n", seq.width, seq.height, seq.order_hint);
    close_session(decoder);
    clear_pending(decoder);
    memset(decoder->refs.order_hint, 0, sizeof(decoder->refs.order_hint));
    for (unsigned i = 0; i < NUM_REF_FRAMES; i++)
      for (unsigned ref = 0; ref < REFS_PER_FRAME; ref++)
        for (unsigned idx = 0; idx < 6; idx++)
          decoder->refs.gm[i][ref][idx] =
              (idx % 3) == 2 ? 1 << WARPEDMODEL_PREC_BITS : 0;
    bytes_free(&decoder->sequence);
    decoder->sequence = sequence;
    decoder->sequence_params = seq;
    decoder->sequence_valid = 1;
  } else {
    bytes_free(&sequence);
  }
  if (replay_pending(decoder, picture))
    return VA_STATUS_ERROR_DECODING_ERROR;

  struct tile_layout layout;
  if (compute_layout(&layout, picture, seq.use_128x128))
    return VA_STATUS_ERROR_INVALID_PARAMETER;
  layout.tile_size_bytes_minus_1 = width_bytes - 1;
  int32_t gm[REFS_PER_FRAME][6];
  current_gm(picture, gm);
  struct bytes frame_header = {0};
  if (build_frame_header(&frame_header, picture, &seq, &decoder->refs, &layout, 0, gm)) {
    bytes_free(&frame_header);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
  }
  struct bytes sample = {0};
  int result = -1;
  if (!append_temporal_delimiter(&sample) &&
      (!changed || !bytes_append(&sample, decoder->sequence.data, decoder->sequence.size)) &&
      !bytes_append(&sample, frame_header.data, frame_header.size) &&
      !bytes_append(&sample, decoder->tiles.data, decoder->tiles.size))
    result = 0;
  bytes_free(&frame_header);
  if (result)
    goto done;
  const char *dump = getenv("EOM_VAAPI_AV1_DUMP");
  if (dump) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/av1-%04u.obu", dump, decoder->dump_index);
    FILE *file = fopen(path, "wb");
    if (file) {
      fwrite(sample.data, 1, sample.size, file);
      fclose(file);
    }
    snprintf(path, sizeof(path), "%s/tiles-%04u.bin", dump, decoder->dump_index);
    file = fopen(path, "wb");
    if (file) {
      fwrite(decoder->slice_data.data, 1, decoder->slice_data.size, file);
      fclose(file);
    }
    decoder->dump_index++;
  }
  if (!decoder->session) {
    eom_video_request open = {.operation = EOM_VIDEO_OPEN_DECODER,
                              .profile = EOM_VIDEO_AV1_PROFILE_0,
                              .width = width,
                              .height = height};
    long handle = vaapi_video_request(&open);
    if (handle <= 0)
      goto done;
    decoder->session = (uint64_t)handle;
    decoder->session_width = width;
    decoder->session_height = height;
  }
  if (decode_sample(decoder, sample.data, sample.size, pixels, (size_t)width * height * 3 / 2))
    goto done;
  result = 0;

  int frame_type = (int)picture->pic_info_fields.bits.frame_type;
  int show = picture->pic_info_fields.bits.show_frame;
  if ((frame_type == 0 || frame_type == 3) && show) {
    for (unsigned i = 0; i < NUM_REF_FRAMES; i++) {
      decoder->refs.order_hint[i] = picture->order_hint;
      memcpy(decoder->refs.gm[i], gm, sizeof(gm));
    }
  } else {
    struct pending_frame *pending = &decoder->pending;
    pending->valid = 1;
    pending->picture = *picture;
    pending->tiles = decoder->tiles.data;
    pending->tiles_size = decoder->tiles.size;
    pending->surface = target;
    pending->order_hint = picture->order_hint;
    pending->tile_size_bytes_minus_1 = width_bytes - 1;
    memcpy(pending->gm, gm, sizeof(gm));
    decoder->tiles.data = NULL;
    decoder->tiles.size = decoder->tiles.capacity = 0;
  }

done:
  bytes_free(&sample);
  if (decoder->tiles.data) {
    decoder->tiles.size = 0;
  }
  return result ? VA_STATUS_ERROR_DECODING_ERROR : VA_STATUS_SUCCESS;
}


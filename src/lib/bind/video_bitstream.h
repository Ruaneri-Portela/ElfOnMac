#ifndef EOM_VIDEO_BITSTREAM_H
#define EOM_VIDEO_BITSTREAM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct video_bits {
  uint8_t data[128];
  unsigned count;
};

static inline void video_put(struct video_bits *bits, unsigned value, unsigned count) {
  while (count) {
    unsigned bit = bits->count++;
    bits->data[bit / 8] |= ((value >> --count) & 1) << (7 - bit % 8);
  }
}

static inline void video_ue(struct video_bits *bits, unsigned value) {
  unsigned code = value + 1;
  unsigned width = 32 - __builtin_clz(code);
  video_put(bits, 0, width - 1);
  video_put(bits, code, width);
}

static inline void video_se(struct video_bits *bits, int value) {
  video_ue(bits, value <= 0 ? (unsigned)(-2 * value) : (unsigned)(2 * value - 1));
}

/* Output must have room for the header and the escaped RBSP. */
static inline size_t video_nal(uint8_t out[256], const uint8_t *header, size_t header_size,
                               struct video_bits *bits) {
  video_put(bits, 1, 1);
  memcpy(out, header, header_size);
  size_t size = header_size;
  unsigned zeros = 0;
  for (unsigned i = 0; i < (bits->count + 7) / 8; i++) {
    uint8_t byte = bits->data[i];
    if (zeros == 2 && byte <= 3) {
      out[size++] = 3;
      zeros = 0;
    }
    out[size++] = byte;
    zeros = byte ? 0 : zeros + 1;
  }
  return size;
}

struct video_bit_reader {
  const uint8_t *current, *end;
  unsigned byte, left, zeros;
};

static inline int video_bit(struct video_bit_reader *reader) {
  if (!reader->left) {
    if (reader->current == reader->end)
      return -1;
    unsigned byte = *reader->current++;
    if (reader->zeros == 2 && byte == 3) {
      if (reader->current == reader->end)
        return -1;
      reader->zeros = 0;
      byte = *reader->current++;
    }
    reader->zeros = byte ? 0 : reader->zeros + 1;
    reader->byte = byte;
    reader->left = 8;
  }
  return (reader->byte >> --reader->left) & 1;
}

static inline int video_read_ue(struct video_bit_reader *reader) {
  unsigned zeros = 0;
  int bit;
  while ((bit = video_bit(reader)) == 0)
    if (++zeros > 24)
      return -1;
  if (bit < 0)
    return -1;
  unsigned value = 1;
  while (zeros--) {
    bit = video_bit(reader);
    if (bit < 0)
      return -1;
    value = value * 2 + (unsigned)bit;
  }
  return (int)value - 1;
}

#endif

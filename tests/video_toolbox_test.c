#include "../src/lib/bind/graphics/video_toolbox.h"

#include <stdio.h>
#include <string.h>

enum { WIDTH = 320, HEIGHT = 240, PIXELS = WIDTH * HEIGHT, FRAME_BYTES = PIXELS * 3 / 2 };

/* The encoder writes four-byte Annex B start codes. Extract the first
 * parameter sets and convert the remaining NALs to length-prefixed samples. */
static size_t packetize(const uint8_t *packet, size_t size, uint8_t *sample, const uint8_t **sps,
                        size_t *sps_size, const uint8_t **pps, size_t *pps_size) {
  static const uint8_t start[] = {0, 0, 0, 1};
  size_t written = 0;
  for (size_t offset = 0; offset + 5 <= size;) {
    if (memcmp(packet + offset, start, sizeof(start)))
      return 0;
    offset += sizeof(start);
    size_t next = offset + 1;
    while (next + sizeof(start) <= size && memcmp(packet + next, start, sizeof(start)))
      next++;
    if (next + sizeof(start) > size)
      next = size;
    size_t len = next - offset;
    unsigned type = packet[offset] & 31;
    if (type == 7) {
      *sps = packet + offset;
      *sps_size = len;
    } else if (type == 8) {
      *pps = packet + offset;
      *pps_size = len;
    } else {
      sample[written++] = (uint8_t)(len >> 24);
      sample[written++] = (uint8_t)(len >> 16);
      sample[written++] = (uint8_t)(len >> 8);
      sample[written++] = (uint8_t)len;
      memcpy(sample + written, packet + offset, len);
      written += len;
    }
    offset = next;
  }
  return written;
}

int main(void) {
  static uint8_t input[FRAME_BYTES], output[FRAME_BYTES];
  static uint8_t packet[FRAME_BYTES], sample[FRAME_BYTES];
  eom_video_session *encoder =
      eom_video_encoder(EOM_VIDEO_H264_MAIN, WIDTH, HEIGHT, 25, 500000, 25, 0);
  if (!encoder) {
    puts("Hardware H.264 encoder unavailable");
    return 77;
  }
  eom_video_session *decoder = NULL;
  int rc = 1;
  for (int frame = 0; frame < 3; frame++) {
    unsigned level = 32 + frame * 30;
    memset(input, level, PIXELS);
    memset(input + PIXELS, 128, FRAME_BYTES - PIXELS);
    size_t written;
    if (eom_video_encode(encoder, input, sizeof(input), frame == 0, packet, sizeof(packet),
                              &written)) {
      fprintf(stderr, "Hardware encode failed at frame %d\n", frame);
      goto done;
    }
    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_size = 0, pps_size = 0;
    size_t len = packetize(packet, written, sample, &sps, &sps_size, &pps, &pps_size);
    if (!decoder)
      decoder = eom_video_h264_decoder(WIDTH, HEIGHT, sps, sps_size, pps, pps_size);
    if (!len || !decoder || eom_video_decode(decoder, sample, len, output, sizeof(output))) {
      fprintf(stderr, "Hardware decode failed at frame %d (%zu bytes)\n", frame, len);
      goto done;
    }
    unsigned luma = output[PIXELS / 2];
    if (luma + 8 < level || luma > level + 8 || output[PIXELS] < 120 || output[PIXELS] > 136) {
      fprintf(stderr, "Wrong decoded pixels at frame %d (Y=%u, expected ~%u)\n", frame, luma,
              level);
      goto done;
    }
    printf("H.264 frame %d: encoded %zu bytes, decoded NV12 luma %u\n", frame, written, luma);
  }
  rc = 0;
done:
  eom_video_session_destroy(decoder);
  eom_video_session_destroy(encoder);
  if (!rc) {
    struct {
      const char *name;
      enum eom_video_profile profile;
      eom_video_session *(*open)(unsigned, unsigned);
    } probes[] = {
        {"VP9", EOM_VIDEO_VP9_PROFILE_0, eom_video_vp9_decoder},
        {"AV1", EOM_VIDEO_AV1_PROFILE_0, eom_video_av1_decoder},
        {"JPEG", EOM_VIDEO_JPEG_BASELINE, eom_video_jpeg_decoder},
    };
    for (unsigned i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      eom_video_session *session = probes[i].open(WIDTH, HEIGHT);
      printf("%s decoder %s; capabilities 0x%x\n", probes[i].name,
             session ? "available" : "unavailable",
             eom_video_capabilities(probes[i].profile));
      eom_video_session_destroy(session);
    }
  }
  return rc;
}

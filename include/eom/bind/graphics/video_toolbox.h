#ifndef EOM_VIDEO_TOOLBOX_H
#define EOM_VIDEO_TOOLBOX_H

#include <stddef.h>
#include <stdint.h>
#include <CoreVideo/CoreVideo.h>
#include "eom/video_bridge.h"

typedef struct eom_video_session eom_video_session;

/* Sessions are single-threaded. Frames are tightly packed, 8-bit NV12. */
eom_video_session *eom_video_encoder(enum eom_video_profile profile, unsigned width,
                                    unsigned height, unsigned fps, unsigned bitrate, unsigned gop,
                                    int constant_bitrate);
eom_video_session *eom_video_h264_decoder(unsigned width, unsigned height, const uint8_t *sps,
                                          size_t sps_size, const uint8_t *pps, size_t pps_size);
/* Encode produces Annex B, including parameter sets on keyframes, for H.264
 * and HEVC; VP9 and AV1 produce their native elementary stream instead.
 * Decode accepts one access unit: four-byte, big-endian NAL sizes for H.264
 * and HEVC, a raw frame for VP9, and a temporal unit of OBUs for AV1. */
eom_video_session *eom_video_vp9_decoder(unsigned width, unsigned height);
eom_video_session *eom_video_av1_decoder(unsigned width, unsigned height);
eom_video_session *eom_video_jpeg_decoder(unsigned width, unsigned height);
eom_video_session *eom_video_hevc_decoder(unsigned width, unsigned height,
                                         const uint8_t *const parameters[3], const size_t sizes[3]);
int eom_video_encode(eom_video_session *session, const uint8_t *nv12, size_t nv12_size,
                     int keyframe, uint8_t *output, size_t capacity, size_t *written);
int eom_video_decode(eom_video_session *session, const uint8_t *access_unit, size_t size,
                     uint8_t *nv12, size_t nv12_size);
/* One decoded picture: a retained pixel buffer plus the presentation key
 * (picture order count) it was submitted with. */
typedef struct {
  CVPixelBufferRef image;
  int64_t pts;
} eom_video_decoded_frame;

/* Decodes one access unit. VideoToolbox can emit several reordered pictures
 * per call, so all outputs are appended to frames[] (up to capacity).
 * Returns the number written, or -1 on failure. */
int eom_video_decode_frames(eom_video_session *session, const uint8_t *access_unit,
                            size_t size, size_t nv12_size, int64_t pts,
                            eom_video_decoded_frame *frames, unsigned capacity);
/* A successful native decode returns a retained pixel buffer. */
CVPixelBufferRef eom_video_decode_frame(eom_video_session *session, const uint8_t *access_unit,
                                        size_t size, size_t nv12_size);
int eom_video_download_frame(eom_video_session *session, CVPixelBufferRef frame,
                             uint8_t *nv12, size_t nv12_size);
int eom_video_encode_frame(eom_video_session *session, CVPixelBufferRef frame, int keyframe,
                           uint8_t *output, size_t capacity, size_t *written);
int eom_video_frame_matches(eom_video_session *session, CVPixelBufferRef frame);
unsigned eom_video_capabilities(enum eom_video_profile profile);
void eom_video_session_destroy(eom_video_session *session);

#endif

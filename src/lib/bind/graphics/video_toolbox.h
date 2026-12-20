#ifndef EOM_VIDEO_TOOLBOX_H
#define EOM_VIDEO_TOOLBOX_H

#include <stddef.h>
#include <stdint.h>
#include "video_bridge.h"

typedef struct eom_video_session eom_video_session;

/* Sessions are single-threaded. Frames are tightly packed, 8-bit NV12. */
eom_video_session *eom_video_encoder(enum eom_video_profile profile, unsigned width,
                                    unsigned height, unsigned fps, unsigned bitrate, unsigned gop,
                                    int constant_bitrate);
eom_video_session *eom_video_h264_decoder(unsigned width, unsigned height, const uint8_t *sps,
                                          size_t sps_size, const uint8_t *pps, size_t pps_size);
/* Encode produces Annex B, including parameter sets on keyframes. Decode
 * accepts one access unit with four-byte, big-endian NAL sizes. */
eom_video_session *eom_video_vp9_decoder(unsigned width, unsigned height);
eom_video_session *eom_video_hevc_decoder(unsigned width, unsigned height,
                                         const uint8_t *const parameters[3], const size_t sizes[3]);
int eom_video_encode(eom_video_session *session, const uint8_t *nv12, size_t nv12_size,
                     int keyframe, uint8_t *output, size_t capacity, size_t *written);
int eom_video_decode(eom_video_session *session, const uint8_t *access_unit, size_t size,
                     uint8_t *nv12, size_t nv12_size);
unsigned eom_video_capabilities(enum eom_video_profile profile);
void eom_video_session_destroy(eom_video_session *session);

#endif

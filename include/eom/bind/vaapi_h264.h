#ifndef EOM_VAAPI_H264_H
#define EOM_VAAPI_H264_H

#include <va/va.h>
#include "eom/video_bridge.h"

struct vaapi_h264_decoder;
struct vaapi_h264_decoder *vaapi_h264_create(enum eom_video_profile profile);
void vaapi_h264_destroy(struct vaapi_h264_decoder *decoder);
void vaapi_h264_begin(struct vaapi_h264_decoder *decoder);
VAStatus vaapi_h264_render(struct vaapi_h264_decoder *decoder, VABufferType type, const void *data,
                           unsigned size, unsigned count);
VAStatus vaapi_h264_end(struct vaapi_h264_decoder *decoder, unsigned width, unsigned height,
                        unsigned visible_width, unsigned visible_height, uint8_t *pixels);

#endif

#ifndef EOM_VAAPI_HEVC_H
#define EOM_VAAPI_HEVC_H

#include <va/va.h>
#include "eom/video_bridge.h"

struct vaapi_hevc_decoder;
struct vaapi_hevc_decoder *vaapi_hevc_create(void);
void vaapi_hevc_destroy(struct vaapi_hevc_decoder *decoder);
void vaapi_hevc_begin(struct vaapi_hevc_decoder *decoder);
VAStatus vaapi_hevc_render(struct vaapi_hevc_decoder *decoder, VABufferType type,
                           const void *data, unsigned size, unsigned count);
VAStatus vaapi_hevc_end(struct vaapi_hevc_decoder *decoder, unsigned width, unsigned height,
                        unsigned visible_width, unsigned visible_height, uint8_t *pixels);

#endif

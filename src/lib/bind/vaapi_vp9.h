#ifndef EOM_VAAPI_VP9_H
#define EOM_VAAPI_VP9_H

#include <va/va.h>

struct vaapi_vp9_decoder;

struct vaapi_vp9_decoder *vaapi_vp9_create(void);
void vaapi_vp9_destroy(struct vaapi_vp9_decoder *decoder);
void vaapi_vp9_begin(struct vaapi_vp9_decoder *decoder);
VAStatus vaapi_vp9_render(struct vaapi_vp9_decoder *decoder, VABufferType type, const void *data,
                         unsigned size, unsigned count);
VAStatus vaapi_vp9_end(struct vaapi_vp9_decoder *decoder, unsigned width, unsigned height,
                      uint8_t *pixels);

#endif

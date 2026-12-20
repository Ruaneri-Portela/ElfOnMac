#ifndef EOM_VAAPI_AV1_H
#define EOM_VAAPI_AV1_H

#include <va/va.h>

struct vaapi_av1_decoder;

struct vaapi_av1_decoder *vaapi_av1_create(void);
void vaapi_av1_destroy(struct vaapi_av1_decoder *decoder);
void vaapi_av1_begin(struct vaapi_av1_decoder *decoder);
VAStatus vaapi_av1_render(struct vaapi_av1_decoder *decoder, VABufferType type, const void *data,
                         unsigned size, unsigned count);
VAStatus vaapi_av1_end(struct vaapi_av1_decoder *decoder, VASurfaceID target, unsigned width,
                      unsigned height, uint8_t *pixels);

#endif

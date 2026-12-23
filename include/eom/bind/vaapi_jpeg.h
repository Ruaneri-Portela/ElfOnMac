#ifndef EOM_VAAPI_JPEG_H
#define EOM_VAAPI_JPEG_H

#include <va/va.h>

struct vaapi_jpeg_decoder;

struct vaapi_jpeg_decoder *vaapi_jpeg_create(void);
void vaapi_jpeg_destroy(struct vaapi_jpeg_decoder *decoder);
void vaapi_jpeg_begin(struct vaapi_jpeg_decoder *decoder);
VAStatus vaapi_jpeg_render(struct vaapi_jpeg_decoder *decoder, VABufferType type, const void *data,
                          unsigned size, unsigned count);
VAStatus vaapi_jpeg_end(struct vaapi_jpeg_decoder *decoder, unsigned width, unsigned height,
                        uint8_t *pixels);

#endif

#ifndef EOM_GPU_INTEROP_H
#define EOM_GPU_INTEROP_H

/* Host GPU interop helpers (GPU-IN-INTEROP). */

/* Non-zero when a Metal device exists (headless CI may have none). */
int eom_gpu_metal_available(void);

/* Returns a cached BGRA IOSurface for one NV12 plane (Y in R, UV in R/G).
 * The cache owns it and rotates slots; import it into GL before converting. */
void *eom_gpu_nv12_plane_surface(unsigned plane, unsigned width, unsigned height);

/* Converts one NV12 plane of a CVPixelBuffer into an already imported
 * BGRA IOSurface with Metal. Returns 0 on success. */
int eom_gpu_nv12_plane_convert(void *pixel_buffer, unsigned plane, void *surface);

/* Creates a single-plane IOSurface matching one NV12 plane (R8 for Y, RG8 for
 * interleaved UV). Dimensions must match the plane. Returns a +1 IOSurface
 * released with eom_gpu_surface_release(); it is opaque to C callers and is
 * passed to the Vulkan bridge as a VK_EXT_metal_objects IOSurface. */
void *eom_gpu_nv12_plane_iosurface_create(unsigned plane, unsigned width, unsigned height);

/* GPU-copies one NV12 plane of the CVPixelBuffer into that IOSurface. Call it
 * after vkBindImageMemory: MoltenVK may re-initialize the IOSurface contents
 * during the bind. Returns 0 on success. */
int eom_gpu_nv12_plane_iosurface_fill(void *surface, void *pixel_buffer, unsigned plane,
                                     unsigned width, unsigned height);
/* Copies one NV12 plane from CPU memory into that IOSurface (row pitch is the
 * source pitch). Used when the DRM descriptor carries a CPU payload instead
 * of a native frame token (for example mpv's format probe). Returns 0 on
 * success. */
int eom_gpu_nv12_plane_iosurface_write(void *surface, const void *source, unsigned plane,
                                      unsigned width, unsigned height, unsigned pitch);
/* Locks one NV12 plane of the CVPixelBuffer read-only and returns its base
 * pointer and row pitch. Pair with eom_gpu_nv12_plane_unlock(). */
int eom_gpu_nv12_plane_pointer(void *pixel_buffer, unsigned plane, const void **base,
                               unsigned *pitch);
void eom_gpu_nv12_plane_unlock(void *pixel_buffer);
void eom_gpu_surface_release(void *surface);

/* Uploads one NV12 plane into `texture` (bound target `target`, usually
 * GL_TEXTURE_2D) on the calling thread without reading pixels on the CPU:
 * Metal converts the plane into the BGRA IOSurface, CGL imports it as a
 * GL_TEXTURE_RECTANGLE_ARB texture (the only target CGLTexImageIOSurface2D
 * accepts), and the result is copied with glCopyTexSubImage2D. Returns 0 on
 * success; on failure the destination texture is untouched and the caller
 * keeps its CPU upload fallback. Requires a current CGL context. */
int eom_gpu_nv12_plane_upload(void *pixel_buffer, unsigned plane, void *surface,
                             unsigned width, unsigned height, unsigned target,
                             unsigned texture);

/* Diagnostic only: runs the CGL IOSurface import on a fresh host pthread. */
int eom_gpu_probe_thread(void *surface, unsigned width, unsigned height);

#endif

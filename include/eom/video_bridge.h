#ifndef EOM_VIDEO_BRIDGE_H
#define EOM_VIDEO_BRIDGE_H

#include <stdint.h>

#define EOM_VIDEO_SYSCALL 0x6002
#define EOM_VIDEO_ABI 5
#define EOM_VIDEO_MAX_BYTES (128u * 1024 * 1024)

enum eom_video_operation {
  EOM_VIDEO_OPEN_ENCODER = 1,
  EOM_VIDEO_OPEN_DECODER,
  EOM_VIDEO_ENCODE,
  EOM_VIDEO_DECODE,
  EOM_VIDEO_CLOSE,
  EOM_VIDEO_PROBE,
  /* Optional ABI-3 extensions: output is the guest NV12 allocation/key. */
  EOM_VIDEO_REGISTER_SURFACE,
  EOM_VIDEO_DOWNLOAD_SURFACE,
  EOM_VIDEO_UNREGISTER_SURFACE,
  EOM_VIDEO_ALIAS_SURFACE,
  /* DRM PRIME interop: input is the surface key, handle is an existing
   * token or zero, output receives the stable host token. */
  EOM_VIDEO_EXPORT_SURFACE,
  EOM_VIDEO_RELEASE_TOKEN,
  /* vaPutSurface: present the surface into an X11 drawable. The rectangles
   * are the VA-API source/destination rectangles; cliprects/flags are not
   * forwarded. The drawable is a server XID, valid on the host connection
   * too because guest and host talk to the same XQuartz server. */
  EOM_VIDEO_PRESENT_SURFACE,
};

enum eom_video_profile {
  EOM_VIDEO_H264_MAIN = 1,
  EOM_VIDEO_H264_BASELINE,
  EOM_VIDEO_H264_HIGH,
  EOM_VIDEO_HEVC_MAIN,
  EOM_VIDEO_VP9_PROFILE_0,
  EOM_VIDEO_AV1_PROFILE_0,
  EOM_VIDEO_JPEG_BASELINE,
};

enum { EOM_VIDEO_CAN_ENCODE = 1, EOM_VIDEO_CAN_DECODE = 2 };

typedef struct {
  uint32_t abi, operation;
  uint64_t handle;
  uint32_t width, height, fps, bitrate, gop, keyframe;
  uint32_t profile, reserved; /* reserved: 1 requests a constant-bitrate encoder */
  uint64_t input, input_size;
  uint64_t output, output_size;
  uint64_t pps, pps_size;
  uint64_t vps, vps_size;
  /* Decode: picture order count of the target surface. VideoToolbox may
   * return pictures out of submission order, and each output carries this
   * value back so the bridge can route it to the right surface. */
  int64_t pts;
  /* EOM_VIDEO_PRESENT_SURFACE: target X11 window and source/destination
   * rectangles (destination is relative to the window, top-left origin). */
  uint64_t drawable;
  int32_t src_x, src_y, dst_x, dst_y;
  uint32_t src_w, src_h, dst_w, dst_h;
} eom_video_request;

/* Open returns a positive session handle, encode returns the length in bytes.
 * Close and decode return zero. All failures return a negative value. */
#ifdef __APPLE__
/* Resolve a token exported by EOM_VIDEO_EXPORT_SURFACE. The returned frame is
 * retained (opaque CVPixelBufferRef) and must be passed to
 * eom_video_token_release. */
int eom_video_token_retain(uint64_t token, void **frame, unsigned *width, unsigned *height);
void eom_video_token_release(void *frame);
/* Same retain, plus the IOSurface backing the frame (borrowed for the life of
 * the retained frame). Returns -1 when the token is unknown or has no
 * IOSurface-backed native frame. */
int eom_video_token_retain_iosurface(uint64_t token, void **frame, void **iosurface,
                                    unsigned *width, unsigned *height);
/* Registers a caller-owned frame under a fresh opaque token (the Vulkan bridge
 * re-exports an imported memory). The registry keeps its own reference; the
 * token stays resolvable until eom_video_token_unregister. Returns 0 when the
 * frame is invalid or the table is full. */
uint64_t eom_video_token_register(void *frame, unsigned width, unsigned height);
void eom_video_token_unregister(uint64_t token);
long eom_video_dispatch(uint64_t request);
int eom_host_video_active(void);
#else
long vaapi_video_request(eom_video_request *req);
#endif

#endif

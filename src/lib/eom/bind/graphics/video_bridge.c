#include "eom/video_bridge.h"
#include "eom/bind/graphics/opencl_memory.h"
#include "eom/bind/graphics/video_toolbox.h"
#include "eom/x11_window.h"
#include "eom/x18_abi.h"
#include <CoreVideo/CVPixelBufferIOSurface.h>

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic pid_t owner;
static uint64_t next_handle = 1;
static struct {
  uint64_t handle;
  eom_video_session *session;
  /* Diagnostic parallel decoder, fed the same access units with the
   * container's original SPS/PPS, to separate driver state from the
   * process environment. */
  eom_video_session *shadow;
} sessions[32];

int eom_host_video_active(void) { return atomic_load(&owner) != 0; }

static int valid_buffer(uint64_t address, uint64_t size, int writable) {
  return address && size && size <= EOM_VIDEO_MAX_BYTES &&
         eom_opencl_guest_range((uintptr_t)address, (size_t)size, writable);
}

/* The guest allocation is only a key until a CPU consumer requests its pixels.
 * Entries belong to the process and are protected by session_lock. */
struct native_surface {
  uint64_t address, size;
  unsigned width, height;
  CVPixelBufferRef frame;
};
static struct native_surface native_surfaces[512];

/* Pictures submitted to VideoToolbox but not returned yet. VT emits pictures
 * in presentation order, so each output is routed back to the surface that
 * was submitted with the same picture order count. */
#define EOM_VIDEO_MAX_PENDING 32
static struct {
  int64_t pts;
  struct native_surface *surface;
} pending[EOM_VIDEO_MAX_PENDING];
static unsigned pending_count;

static void pending_add(int64_t pts, struct native_surface *surface) {
  for (unsigned i = 0; i < pending_count; ++i)
    if (pending[i].pts == pts) {
      pending[i].surface = surface;
      return;
    }
  if (pending_count == EOM_VIDEO_MAX_PENDING) {
    memmove(pending, pending + 1, sizeof(pending[0]) * (pending_count - 1));
    pending_count--;
  }
  pending[pending_count].pts = pts;
  pending[pending_count].surface = surface;
  pending_count++;
  if (getenv("EOM_VAAPI_DEBUG"))
    fprintf(stderr, "[VIDEO-PENDING] add pts=%lld count=%u surface=%p\n", (long long)pts,
            pending_count, (void *)surface);
}

static struct native_surface *pending_take(int64_t pts) {
  for (unsigned i = 0; i < pending_count; ++i)
    if (pending[i].pts == pts) {
      struct native_surface *surface = pending[i].surface;
      pending[i] = pending[--pending_count];
      if (getenv("EOM_VAAPI_DEBUG"))
        fprintf(stderr, "[VIDEO-PENDING] take pts=%lld hit count=%u\n", (long long)pts,
                pending_count);
      return surface;
    }
  if (getenv("EOM_VAAPI_DEBUG"))
    fprintf(stderr, "[VIDEO-PENDING] take pts=%lld miss count=%u\n", (long long)pts,
            pending_count);
  return NULL;
}

static struct native_surface *find_surface(uint64_t address) {
  for (size_t i = 0; i < sizeof(native_surfaces) / sizeof(native_surfaces[0]); i++)
    if (native_surfaces[i].address == address)
      return &native_surfaces[i];
  return NULL;
}

/* Opaque tokens exported to guest DRM PRIME descriptors. The guest never
 * receives a native pointer: it gets a number that only this process can
 * resolve. Entries are per surface and updated by every export. */
#define EOM_VIDEO_MAX_TOKENS 64
static struct {
  uint64_t token;
  CVPixelBufferRef frame;
  unsigned width, height;
} exported_tokens[EOM_VIDEO_MAX_TOKENS];
static uint64_t next_token = 0x454f4d0000000001ull;
static pthread_mutex_t token_lock = PTHREAD_MUTEX_INITIALIZER;

static long export_surface(const eom_video_request *req) {
  struct native_surface *surface = find_surface(req->input);
  if (!surface || !surface->frame || !req->output || req->output_size < sizeof(uint64_t) ||
      !valid_buffer(req->output, sizeof(uint64_t), 1))
    return -1;
  long result = -1;
  pthread_mutex_lock(&token_lock);
  int slot = -1;
  for (int i = 0; i < EOM_VIDEO_MAX_TOKENS; i++) {
    if (req->handle ? exported_tokens[i].token == req->handle : !exported_tokens[i].token) {
      slot = i;
      break;
    }
  }
  if (slot >= 0) {
    if (!exported_tokens[slot].token)
      exported_tokens[slot].token = next_token++;
    if (exported_tokens[slot].frame)
      CVPixelBufferRelease(exported_tokens[slot].frame);
    exported_tokens[slot].frame = CVPixelBufferRetain(surface->frame);
    exported_tokens[slot].width = surface->width;
    exported_tokens[slot].height = surface->height;
    *(uint64_t *)(uintptr_t)req->output = exported_tokens[slot].token;
    result = 0;
  }
  pthread_mutex_unlock(&token_lock);
  return result;
}

static long release_token(uint64_t token) {
  long result = -1;
  pthread_mutex_lock(&token_lock);
  for (int i = 0; i < EOM_VIDEO_MAX_TOKENS; i++)
    if (exported_tokens[i].token == token) {
      if (exported_tokens[i].frame)
        CVPixelBufferRelease(exported_tokens[i].frame);
      exported_tokens[i].token = 0;
      exported_tokens[i].frame = NULL;
      exported_tokens[i].width = exported_tokens[i].height = 0;
      result = 0;
      break;
    }
  pthread_mutex_unlock(&token_lock);
  return result;
}

int eom_video_token_retain(uint64_t token, void **frame, unsigned *width, unsigned *height) {
  if (!frame)
    return -1;
  int result = -1;
  pthread_mutex_lock(&token_lock);
  for (int i = 0; i < EOM_VIDEO_MAX_TOKENS; i++)
    if (exported_tokens[i].token == token && exported_tokens[i].frame) {
      *frame = CVPixelBufferRetain(exported_tokens[i].frame);
      if (width)
        *width = exported_tokens[i].width;
      if (height)
        *height = exported_tokens[i].height;
      result = 0;
      break;
    }
  pthread_mutex_unlock(&token_lock);
  return result;
}

void eom_video_token_release(void *frame) {
  if (frame)
    CVPixelBufferRelease((CVPixelBufferRef)frame);
}

uint64_t eom_video_token_register(void *frame, unsigned width, unsigned height) {
  if (!frame)
    return 0;
  uint64_t token = 0;
  pthread_mutex_lock(&token_lock);
  for (int i = 0; i < EOM_VIDEO_MAX_TOKENS; i++)
    if (!exported_tokens[i].token) {
      exported_tokens[i].token = next_token++;
      exported_tokens[i].frame = CVPixelBufferRetain((CVPixelBufferRef)frame);
      exported_tokens[i].width = width;
      exported_tokens[i].height = height;
      token = exported_tokens[i].token;
      break;
    }
  pthread_mutex_unlock(&token_lock);
  return token;
}

void eom_video_token_unregister(uint64_t token) {
  if (!token)
    return;
  pthread_mutex_lock(&token_lock);
  for (int i = 0; i < EOM_VIDEO_MAX_TOKENS; i++)
    if (exported_tokens[i].token == token) {
      if (exported_tokens[i].frame)
        CVPixelBufferRelease(exported_tokens[i].frame);
      exported_tokens[i].token = 0;
      exported_tokens[i].frame = NULL;
      exported_tokens[i].width = exported_tokens[i].height = 0;
      break;
    }
  pthread_mutex_unlock(&token_lock);
}

int eom_video_token_retain_iosurface(uint64_t token, void **frame, void **iosurface,
                                    unsigned *width, unsigned *height) {
  if (!frame || !iosurface)
    return -1;
  *iosurface = NULL;
  if (eom_video_token_retain(token, frame, width, height))
    return -1;
  IOSurfaceRef surface = CVPixelBufferGetIOSurface((CVPixelBufferRef)*frame);
  if (!surface) {
    eom_video_token_release(*frame);
    *frame = NULL;
    return -1;
  }
  *iosurface = surface;
  return 0;
}

static void drop_frame(struct native_surface *surface) {
  if (surface->frame)
    CVPixelBufferRelease(surface->frame);
  surface->frame = NULL;
}

static int download_surface(struct native_surface *surface) {
  CVPixelBufferRef frame = surface->frame;
  if (!frame)
    return 0;
  if (!valid_buffer(surface->address, surface->size, 1) ||
      CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly))
    return -1;
  uint8_t *output = (uint8_t *)(uintptr_t)surface->address;
  int result = 0;
  for (unsigned plane = 0; plane < 2; plane++) {
    const uint8_t *input = CVPixelBufferGetBaseAddressOfPlane(frame, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(frame, plane);
    if (!input || stride < surface->width) {
      result = -1;
      break;
    }
    for (unsigned row = 0; row < (surface->height >> plane); row++) {
      memcpy(output, input, surface->width);
      output += surface->width;
      input += stride;
    }
  }
  CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
  if (!result) {
    if (getenv("EOM_VAAPI_DEBUG"))
      fprintf(stderr, "[VIDEO] native surface download\n");
    if (getenv("EOM_VIDEO_KEEP_DOWNLOADED"))
      ; /* diagnostic: keep the decoder frame alive with the surface */
    else
      drop_frame(surface); /* CPU storage is now authoritative, including future writes. */
  }
  return result;
}

/* Stores a decoded picture in its surface: native IOSurface-backed frame when
 * the layout matches, packed NV12 otherwise. Takes ownership of frame. */
static int deliver_frame(eom_video_session *session, struct native_surface *surface,
                         CVPixelBufferRef frame, size_t nv12_size) {
  if (surface->size == nv12_size &&
      CVPixelBufferGetWidth(frame) == surface->width &&
      CVPixelBufferGetHeight(frame) == surface->height &&
      eom_video_frame_matches(session, frame) && CVPixelBufferGetIOSurface(frame)) {
    drop_frame(surface);
    surface->frame = frame;
    if (getenv("EOM_VAAPI_DEBUG"))
      fprintf(stderr, "[VIDEO] native surface decode\n");
    return 0;
  }
  int rc = download_surface(surface);
  if (!rc)
    rc = eom_video_download_frame(session, frame, (uint8_t *)(uintptr_t)surface->address,
                                 surface->size);
  CVPixelBufferRelease(frame);
  return rc;
}

/* vaPutSurface compatibility path: NV12 -> BGRA (BT.601/709, limited range)
 * with nearest-neighbour scaling, presented through the shared X11 pixel
 * transport. It is a CPU conversion by design: a legacy API gets correct
 * pixels without claiming a GPU interop path. */
static uint8_t *present_pixels;
static size_t present_capacity;

static inline uint8_t clamp_u8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void nv12_to_bgra(const uint8_t *y_base, size_t y_pitch, const uint8_t *uv_base,
                        size_t uv_pitch, const eom_video_request *req, uint32_t *dst,
                        int bt709) {
  unsigned dx0 = (unsigned)req->src_x, dy0 = (unsigned)req->src_y;
  for (uint32_t y = 0; y < req->dst_h; y++) {
    unsigned sy = dy0 + (unsigned)((uint64_t)y * req->src_h / req->dst_h);
    const uint8_t *yrow = y_base + (size_t)sy * y_pitch;
    const uint8_t *uvrow = uv_base + (size_t)(sy / 2) * uv_pitch;
    for (uint32_t x = 0; x < req->dst_w; x++) {
      unsigned sx = dx0 + (unsigned)((uint64_t)x * req->src_w / req->dst_w);
      int c = (int)yrow[sx] - 16;
      int d = (int)uvrow[(sx / 2) * 2] - 128;
      int e = (int)uvrow[(sx / 2) * 2 + 1] - 128;
      if (c < 0)
        c = 0;
      int r, g, b;
      if (bt709) {
        r = (298 * c + 459 * e + 128) >> 8;
        g = (298 * c - 55 * d - 136 * e + 128) >> 8;
        b = (298 * c + 541 * d + 128) >> 8;
      } else {
        r = (298 * c + 409 * e + 128) >> 8;
        g = (298 * c - 100 * d - 208 * e + 128) >> 8;
        b = (298 * c + 516 * d + 128) >> 8;
      }
      dst[y * req->dst_w + x] =
          (uint32_t)clamp_u8(b) | ((uint32_t)clamp_u8(g) << 8) | ((uint32_t)clamp_u8(r) << 16) |
          0xff000000u;
    }
  }
}

static long present_surface(const eom_video_request *req) {
  struct native_surface *surface = find_surface(req->output);
  if (!surface || surface->size != req->output_size || !req->drawable || !req->src_w ||
      !req->src_h || !req->dst_w || !req->dst_h)
    return -1;
  unsigned sw = surface->width, sh = surface->height;
  if (req->src_x < 0 || req->src_y < 0 || (unsigned)req->src_x >= sw ||
      (unsigned)req->src_y >= sh || req->src_w > sw - (unsigned)req->src_x ||
      req->src_h > sh - (unsigned)req->src_y || req->dst_x < 0 || req->dst_y < 0 ||
      req->dst_w > 16384 || req->dst_h > 16384)
    return -1;
  size_t bytes = (size_t)req->dst_w * req->dst_h * 4;
  if (!bytes || bytes > ((size_t)1 << 30))
    return -1;
  if (bytes > present_capacity) {
    uint8_t *grown = realloc(present_pixels, bytes);
    if (!grown)
      return -1;
    present_pixels = grown;
    present_capacity = bytes;
  }
  const uint8_t *y_base, *uv_base;
  size_t y_pitch, uv_pitch;
  CVPixelBufferRef frame = surface->frame;
  int locked = 0, bt709 = 0;
  if (frame) {
    if (CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly))
      return -1;
    locked = 1;
    y_base = CVPixelBufferGetBaseAddressOfPlane(frame, 0);
    uv_base = CVPixelBufferGetBaseAddressOfPlane(frame, 1);
    y_pitch = CVPixelBufferGetBytesPerRowOfPlane(frame, 0);
    uv_pitch = CVPixelBufferGetBytesPerRowOfPlane(frame, 1);
    CFTypeRef matrix = CVBufferGetAttachment(frame, kCVImageBufferYCbCrMatrixKey, NULL);
    if (matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2))
      bt709 = 1;
  } else {
    y_base = (const uint8_t *)(uintptr_t)surface->address;
    uv_base = y_base + (size_t)sw * sh;
    y_pitch = uv_pitch = sw;
  }
  long result = -1;
  if (y_base && uv_base) {
    nv12_to_bgra(y_base, y_pitch, uv_base, uv_pitch, req, (uint32_t *)present_pixels, bt709);
    result = eom_x11_present_argb32_at(req->drawable, present_pixels, req->dst_w, req->dst_h,
                                       req->dst_x, req->dst_y)
                 ? 0
                 : -1;
  }
  if (locked)
    CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
  return result;
}

static long surface_request(const eom_video_request *req) {
  if (req->operation == EOM_VIDEO_EXPORT_SURFACE)
    return export_surface(req);
  if (req->operation == EOM_VIDEO_RELEASE_TOKEN)
    return release_token(req->handle);
  if (req->operation == EOM_VIDEO_PRESENT_SURFACE)
    return present_surface(req);
  if (!req->output)
    return -1;
  struct native_surface *surface = find_surface(req->output);
  if (req->operation == EOM_VIDEO_REGISTER_SURFACE) {
    if (!req->width || !req->height || req->width > 4096 || req->height > 4096 ||
        ((req->width | req->height) & 1) ||
        req->output_size != (uint64_t)req->width * req->height * 3 / 2 ||
        !valid_buffer(req->output, req->output_size, 1))
      return -1;
    if (surface)
      return surface->size == req->output_size && surface->width == req->width &&
                     surface->height == req->height ? 0 : -1;
    for (size_t i = 0; i < sizeof(native_surfaces) / sizeof(native_surfaces[0]); i++) {
      if (!native_surfaces[i].address) {
        native_surfaces[i] = (struct native_surface){
            .address = req->output, .size = req->output_size,
            .width = req->width, .height = req->height};
        return 0;
      }
    }
    return -1;
  }
  if (!surface || surface->size != req->output_size)
    return -1;
  if (req->operation == EOM_VIDEO_DOWNLOAD_SURFACE)
    return download_surface(surface);
  if (req->operation == EOM_VIDEO_ALIAS_SURFACE) {
    struct native_surface *source = req->input ? find_surface(req->input) : NULL;
    if (!source || !source->frame || source->size != req->input_size ||
        source->width != surface->width || source->height != surface->height)
      return -1;
    CVPixelBufferRef frame = CVPixelBufferRetain(source->frame);
    drop_frame(surface);
    surface->frame = frame;
    if (getenv("EOM_VAAPI_DEBUG"))
      fprintf(stderr, "[VIDEO] native surface VPP passthrough\n");
    return 0;
  }
  drop_frame(surface);
  *surface = (struct native_surface){0};
  return 0;
}

static int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static size_t parse_hex(const char *text, uint8_t *out, size_t capacity) {
  size_t count = 0;
  while (text && text[0] && text[1] && count < capacity) {
    int hi = hex_digit(text[0]), lo = hex_digit(text[1]);
    if (hi < 0 || lo < 0)
      break;
    out[count++] = (uint8_t)(hi << 4 | lo);
    text += 2;
  }
  return count;
}

/* Diagnostic: run the shadow decode on a plain pthread stack instead of the
 * guest JIT stack. */
struct shadow_job {
  eom_video_session *session;
  const uint8_t *input;
  size_t size, nv12_size;
  int64_t pts;
  int result;
};
static void *shadow_worker(void *opaque) {
  struct shadow_job *job = opaque;
  eom_video_decoded_frame frames[16];
  int count = eom_video_decode_frames(job->session, job->input, job->size, job->nv12_size,
                                      job->pts, frames, 16);
  for (int k = 0; k < count; k++)
    CFRelease(frames[k].image);
  job->result = count;
  return NULL;
}

static long open_session(const eom_video_request *req) {
  for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); i++) {
    if (sessions[i].session)
      continue;
    eom_video_session *session;
    if (req->operation == EOM_VIDEO_OPEN_ENCODER) {
      session = eom_video_encoder(req->profile, req->width, req->height, req->fps, req->bitrate,
                                  req->gop, req->reserved == 1);
    } else if (req->profile == EOM_VIDEO_VP9_PROFILE_0) {
      session = eom_video_vp9_decoder(req->width, req->height);
    } else if (req->profile == EOM_VIDEO_AV1_PROFILE_0) {
      session = eom_video_av1_decoder(req->width, req->height);
    } else if (req->profile == EOM_VIDEO_JPEG_BASELINE) {
      session = eom_video_jpeg_decoder(req->width, req->height);
    } else {
      if (req->input_size > UINT16_MAX || req->pps_size > UINT16_MAX ||
          !valid_buffer(req->input, req->input_size, 0) ||
          !valid_buffer(req->pps, req->pps_size, 0))
        return -1;
      const uint8_t *sps = (const uint8_t *)(uintptr_t)req->input;
      const uint8_t *pps = (const uint8_t *)(uintptr_t)req->pps;
      if (req->profile == EOM_VIDEO_HEVC_MAIN) {
        if (req->vps_size > UINT16_MAX || !valid_buffer(req->vps, req->vps_size, 0))
          return -1;
        const uint8_t *parameters[] = {(const uint8_t *)(uintptr_t)req->vps, sps, pps};
        const size_t sizes[] = {req->vps_size, req->input_size, req->pps_size};
        session = eom_video_hevc_decoder(req->width, req->height, parameters, sizes);
      } else if (req->profile >= EOM_VIDEO_H264_MAIN && req->profile <= EOM_VIDEO_H264_HIGH) {
        session = eom_video_h264_decoder(req->width, req->height, sps, req->input_size,
                                         pps, req->pps_size);
      } else {
        return -1;
      }
    }
    if (!session)
      return -1;
    sessions[i].session = session;
    sessions[i].handle = next_handle++;
    if (getenv("EOM_VIDEO_SHADOW") && req->operation == EOM_VIDEO_OPEN_DECODER &&
        req->profile >= EOM_VIDEO_H264_MAIN && req->profile <= EOM_VIDEO_H264_HIGH) {
      uint8_t shadow_sps[256], shadow_pps[256];
      size_t sn = parse_hex(getenv("EOM_VIDEO_SHADOW_SPS"), shadow_sps, sizeof(shadow_sps));
      size_t pn = parse_hex(getenv("EOM_VIDEO_SHADOW_PPS"), shadow_pps, sizeof(shadow_pps));
      if (sn && pn)
        sessions[i].shadow = eom_video_h264_decoder(req->width, req->height, shadow_sps, sn,
                                                   shadow_pps, pn);
      if (getenv("EOM_VAAPI_DEBUG"))
        fprintf(stderr, "[VIDEO-SHADOW] open %p\n", (void *)sessions[i].shadow);
    }
    return (long)sessions[i].handle;
  }
  return -1;
}

static long run_request(const eom_video_request *req) {
  if (req->operation >= EOM_VIDEO_REGISTER_SURFACE)
    return surface_request(req);
  if (req->operation == EOM_VIDEO_PROBE)
    return eom_video_capabilities(req->profile);
  if (req->operation == EOM_VIDEO_OPEN_ENCODER || req->operation == EOM_VIDEO_OPEN_DECODER)
    return open_session(req);
  for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); i++) {
    eom_video_session *session = sessions[i].session;
    if (!session || sessions[i].handle != req->handle)
      continue;
    if (req->operation == EOM_VIDEO_CLOSE) {
      if (sessions[i].shadow)
        eom_video_session_destroy(sessions[i].shadow);
      eom_video_session_destroy(session);
      sessions[i].session = NULL;
      sessions[i].shadow = NULL;
      return 0;
    }
    if (!valid_buffer(req->input, req->input_size, 0) ||
        !valid_buffer(req->output, req->output_size, 1))
      return -1;
    const uint8_t *input = (const uint8_t *)(uintptr_t)req->input;
    uint8_t *output = (uint8_t *)(uintptr_t)req->output;
    if (req->operation == EOM_VIDEO_ENCODE) {
      size_t written;
      struct native_surface *surface = find_surface(req->input);
      if (surface && surface->frame && surface->size == req->input_size &&
          eom_video_frame_matches(session, surface->frame)) {
        if (getenv("EOM_VAAPI_DEBUG"))
          fprintf(stderr, "[VIDEO] native surface encode\n");
        if (eom_video_encode_frame(session, surface->frame, req->keyframe, output,
                                   req->output_size, &written))
          return -1;
      } else {
        if (surface && download_surface(surface))
          return -1;
        if (eom_video_encode(session, input, req->input_size, req->keyframe, output,
                             req->output_size, &written))
          return -1;
      }
      return (long)written;
    }
    if (req->operation == EOM_VIDEO_DECODE) {
      if (sessions[i].shadow) {
        int shadow_count;
        if (getenv("EOM_VIDEO_SHADOW_THREAD")) {
          struct shadow_job job = {sessions[i].shadow, input, (size_t)req->input_size,
                                   (size_t)req->output_size, req->pts, -1};
          pthread_t worker;
          pthread_attr_t attr;
          pthread_attr_init(&attr);
          pthread_attr_setstacksize(&attr, 8u << 20);
          if (pthread_create(&worker, &attr, shadow_worker, &job) == 0)
            pthread_join(worker, NULL);
          pthread_attr_destroy(&attr);
          shadow_count = job.result;
        } else {
          eom_video_decoded_frame shadow_frames[16];
          shadow_count = eom_video_decode_frames(
              sessions[i].shadow, input, req->input_size, req->output_size, req->pts,
              shadow_frames, 16);
          for (int k = 0; k < shadow_count; k++)
            CFRelease(shadow_frames[k].image);
        }
        if (getenv("EOM_VAAPI_DEBUG"))
          fprintf(stderr,
                  "[VIDEO-SHADOW] size=%zu pts=%lld result=%d x18=%#llx host=%#llx "
                  "tp=%#llx host_tp=%#llx\n",
                  (size_t)req->input_size, (long long)req->pts, shadow_count,
                  (unsigned long long)eom_x18_current(),
                  (unsigned long long)eom_x18_host_reference(),
                  (unsigned long long)eom_tp_current(),
                  (unsigned long long)eom_tp_host_reference());
      }
      struct native_surface *surface = find_surface(req->output);
      if (!surface)
        return eom_video_decode(session, input, req->input_size, output, req->output_size);
      pending_add(req->pts, surface);
      eom_video_decoded_frame frames[16];
      int count = eom_video_decode_frames(session, input, req->input_size, req->output_size,
                                         req->pts, frames, 16);
      if (count < 0)
        return -1;
      int rc = 0;
      for (int i = 0; i < count; ++i) {
        struct native_surface *target = pending_take(frames[i].pts);
        if (!target) {
          if (getenv("EOM_VAAPI_DEBUG"))
            fprintf(stderr, "[VIDEO] no pending surface for pts=%lld\n",
                    (long long)frames[i].pts);
          CVPixelBufferRelease(frames[i].image);
          continue;
        }
        int delivered = deliver_frame(session, target, frames[i].image, req->output_size);
        if (delivered)
          rc = delivered;
      }
      return rc;
    }
    return -1;
  }
  return -1;
}

long eom_video_dispatch(uint64_t address) {
  if (!address || !valid_buffer(address, sizeof(eom_video_request), 0))
    return -1;
  eom_video_request req;
  memcpy(&req, (const void *)(uintptr_t)address, sizeof(req));
  if (req.abi != EOM_VIDEO_ABI || req.operation < EOM_VIDEO_OPEN_ENCODER ||
      req.operation > EOM_VIDEO_PRESENT_SURFACE)
    return -1;
  pid_t pid = getpid();
  pid_t expected = 0;
  /* VideoToolbox state belongs to the calling process and is not fork-safe. */
  if (!atomic_compare_exchange_strong(&owner, &expected, pid) && expected != pid)
    return -1;
  pthread_mutex_lock(&session_lock);
  long rc = run_request(&req);
  pthread_mutex_unlock(&session_lock);
  return rc;
}

#include "video_bridge.h"
#include "opencl_memory.h"
#include "video_toolbox.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic pid_t owner;
static uint64_t next_handle = 1;
static struct {
  uint64_t handle;
  eom_video_session *session;
} sessions[32];

int eom_host_video_active(void) { return atomic_load(&owner) != 0; }

static int valid_buffer(uint64_t address, uint64_t size, int writable) {
  return address && size && size <= EOM_VIDEO_MAX_BYTES &&
         eom_opencl_guest_range((uintptr_t)address, (size_t)size, writable);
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
    return (long)sessions[i].handle;
  }
  return -1;
}

static long run_request(const eom_video_request *req) {
  if (req->operation == EOM_VIDEO_PROBE)
    return eom_video_capabilities(req->profile);
  if (req->operation == EOM_VIDEO_OPEN_ENCODER || req->operation == EOM_VIDEO_OPEN_DECODER)
    return open_session(req);
  for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); i++) {
    eom_video_session *session = sessions[i].session;
    if (!session || sessions[i].handle != req->handle)
      continue;
    if (req->operation == EOM_VIDEO_CLOSE) {
      eom_video_session_destroy(session);
      sessions[i].session = NULL;
      return 0;
    }
    if (!valid_buffer(req->input, req->input_size, 0) ||
        !valid_buffer(req->output, req->output_size, 1))
      return -1;
    const uint8_t *input = (const uint8_t *)(uintptr_t)req->input;
    uint8_t *output = (uint8_t *)(uintptr_t)req->output;
    if (req->operation == EOM_VIDEO_ENCODE) {
      size_t written;
      if (eom_video_encode(session, input, req->input_size, req->keyframe, output,
                                req->output_size, &written))
        return -1;
      return (long)written;
    }
    if (req->operation == EOM_VIDEO_DECODE)
      return eom_video_decode(session, input, req->input_size, output, req->output_size);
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
      req.operation > EOM_VIDEO_PROBE)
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

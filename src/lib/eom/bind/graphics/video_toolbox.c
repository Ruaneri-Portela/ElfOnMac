#include "eom/bind/graphics/video_toolbox.h"

#include <VideoToolbox/VideoToolbox.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct eom_video_session {
  unsigned width, height, fps;
  CMVideoCodecType codec;
  int64_t frame_index;
  VTCompressionSessionRef encoder;
  VTDecompressionSessionRef decoder;
  CMVideoFormatDescriptionRef format;
  int counted;
};

/* VideoToolbox hardware decoders are a scarce per-process resource: on the
 * M4 Pro only two H.264 sessions can be open at once. */
static int open_vt_decoders;

static eom_video_session *session_create(unsigned width, unsigned height) {
  if (!width || !height || width > 8192 || height > 8192 || (width | height) & 1)
    return NULL;
  eom_video_session *session = calloc(1, sizeof(*session));
  if (session) {
    session->width = width;
    session->height = height;
  }
  return session;
}

static CFDictionaryRef hardware_spec(CFStringRef require_key) {
  const void *keys[] = {require_key};
  const void *values[] = {kCFBooleanTrue};
  return CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                            &kCFTypeDictionaryValueCallBacks);
}

/* Format description extension atoms ("av1C", "vpcC", ...) for a codec whose
 * configuration is a fixed record rather than in-band parameter sets. */
static CFDictionaryRef format_atoms(CFStringRef name, const uint8_t *record, size_t size) {
  CFDataRef config = CFDataCreate(kCFAllocatorDefault, record, (CFIndex)size);
  if (!config)
    return NULL;
  const void *atom_keys[] = {name};
  const void *atom_values[] = {config};
  CFDictionaryRef atoms = CFDictionaryCreate(kCFAllocatorDefault, atom_keys, atom_values, 1,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CFRelease(config);
  if (!atoms)
    return NULL;
  const void *keys[] = {kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms};
  const void *values[] = {atoms};
  CFDictionaryRef extensions = CFDictionaryCreate(
      kCFAllocatorDefault, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  CFRelease(atoms);
  return extensions;
}

static OSStatus set_number(VTCompressionSessionRef encoder, CFStringRef key, unsigned value) {
  int64_t number = value;
  CFNumberRef ref = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &number);
  if (!ref)
    return -1;
  OSStatus status = VTSessionSetProperty(encoder, key, ref);
  CFRelease(ref);
  return status;
}

/* VideoToolbox has no named CBR mode: a one-second data-rate window keeps
 * the average at the requested bitrate. */
static OSStatus set_data_rate(VTCompressionSessionRef encoder, unsigned bitrate) {
  int64_t limits[] = {(int64_t)(bitrate / 8), 1};
  CFNumberRef values[2];
  for (unsigned i = 0; i < 2; i++)
    if (!(values[i] = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &limits[i])))
      return -1;
  CFArrayRef array = CFArrayCreate(kCFAllocatorDefault, (const void **)values, 2,
                                  &kCFTypeArrayCallBacks);
  CFRelease(values[0]);
  CFRelease(values[1]);
  if (!array)
    return -1;
  OSStatus status = VTSessionSetProperty(encoder, kVTCompressionPropertyKey_DataRateLimits, array);
  CFRelease(array);
  return status;
}

eom_video_session *eom_video_encoder(enum eom_video_profile profile, unsigned width,
                                    unsigned height, unsigned fps, unsigned bitrate, unsigned gop,
                                    int constant_bitrate) {
  if (!fps || fps > INT_MAX || !bitrate || !gop)
    return NULL;
  CMVideoCodecType codec = kCMVideoCodecType_H264;
  CFStringRef level;
  switch (profile) {
  case EOM_VIDEO_H264_BASELINE: level = kVTProfileLevel_H264_ConstrainedBaseline_AutoLevel; break;
  case EOM_VIDEO_H264_MAIN: level = kVTProfileLevel_H264_Main_AutoLevel; break;
  case EOM_VIDEO_H264_HIGH: level = kVTProfileLevel_H264_High_AutoLevel; break;
  case EOM_VIDEO_HEVC_MAIN:
    codec = kCMVideoCodecType_HEVC;
    level = kVTProfileLevel_HEVC_Main_AutoLevel;
    break;
  case EOM_VIDEO_VP9_PROFILE_0:
    codec = kCMVideoCodecType_VP9;
    level = NULL;
    break;
  case EOM_VIDEO_AV1_PROFILE_0:
    codec = kCMVideoCodecType_AV1;
    level = NULL;
    break;
  case EOM_VIDEO_JPEG_BASELINE:
    codec = kCMVideoCodecType_JPEG;
    level = NULL;
    break;
  default: return NULL;
  }
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  session->fps = fps;
  session->codec = codec;
  CFDictionaryRef spec =
      hardware_spec(kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder);
  OSStatus status = spec ? VTCompressionSessionCreate(kCFAllocatorDefault, (int)width, (int)height,
                                                       codec, spec, NULL, NULL,
                                                      NULL, NULL, &session->encoder)
                         : -1;
  if (spec)
    CFRelease(spec);
  /* The JPEG encoder only implements the still-image properties; the rate
   * control and reordering keys are rejected with kVTVideoEncoderNotAvailableNowErr. */
  int still_image = profile == EOM_VIDEO_JPEG_BASELINE;
  if (status ||
      (level &&
       VTSessionSetProperty(session->encoder, kVTCompressionPropertyKey_ProfileLevel, level)) ||
      VTSessionSetProperty(session->encoder, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue) ||
      (!still_image &&
       (VTSessionSetProperty(session->encoder, kVTCompressionPropertyKey_AllowFrameReordering,
                             kCFBooleanFalse) ||
        set_number(session->encoder, kVTCompressionPropertyKey_ExpectedFrameRate, fps) ||
        set_number(session->encoder, kVTCompressionPropertyKey_AverageBitRate, bitrate) ||
        set_number(session->encoder, kVTCompressionPropertyKey_MaxKeyFrameInterval, gop) ||
        (constant_bitrate && set_data_rate(session->encoder, bitrate)))) ||
      VTCompressionSessionPrepareToEncodeFrames(session->encoder)) {
    eom_video_session_destroy(session);
    return NULL;
  }
  return session;
}

static int start_decoder(eom_video_session *session) {
  const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey};
  int32_t pixel_format = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  CFNumberRef pixel = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixel_format);
  CFDictionaryRef surface_properties = CFDictionaryCreate(
      kCFAllocatorDefault, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  const void *values[] = {pixel, surface_properties};
  CFDictionaryRef attributes =
      pixel && surface_properties ? CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
                                 &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks)
            : NULL;
  CFDictionaryRef spec;
  if (getenv("EOM_VIDEO_VT_FORCE_SOFTWARE")) {
    const void *spec_keys[] = {
        kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder,
        kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder};
    const void *spec_values[] = {kCFBooleanFalse, kCFBooleanFalse};
    spec = CFDictionaryCreate(kCFAllocatorDefault, spec_keys, spec_values, 2,
                              &kCFTypeDictionaryKeyCallBacks,
                              &kCFTypeDictionaryValueCallBacks);
  } else {
    spec = hardware_spec(
        getenv("EOM_VIDEO_VT_ALLOW_SOFTWARE")
            ? kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder
            : kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder);
  }
  int failed = !attributes || !spec ||
                VTDecompressionSessionCreate(kCFAllocatorDefault, session->format, spec, attributes,
                                            NULL, &session->decoder);
  if (spec)
    CFRelease(spec);
  if (attributes)
    CFRelease(attributes);
  if (pixel)
    CFRelease(pixel);
  if (surface_properties)
    CFRelease(surface_properties);
  return failed ? -1 : 0;
}

eom_video_session *eom_video_h264_decoder(unsigned width, unsigned height, const uint8_t *sps,
                                          size_t sps_size, const uint8_t *pps, size_t pps_size) {
  if (!sps || !pps || !sps_size || !pps_size || sps_size > UINT16_MAX || pps_size > UINT16_MAX ||
      !VTIsHardwareDecodeSupported(kCMVideoCodecType_H264))
    return NULL;
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  const uint8_t *parameters[] = {sps, pps};
  const size_t sizes[] = {sps_size, pps_size};
  if (CMVideoFormatDescriptionCreateFromH264ParameterSets(
          kCFAllocatorDefault, 2, parameters, sizes, 4, &session->format) ||
      start_decoder(session)) {
    eom_video_session_destroy(session);
    return NULL;
  }
  open_vt_decoders++;
  session->counted = 1;
  if (getenv("EOM_VAAPI_DEBUG"))
    fprintf(stderr, "[VIDEO] H.264 decoder open (%d live)\n", open_vt_decoders);
  return session;
}

eom_video_session *eom_video_hevc_decoder(unsigned width, unsigned height,
                                         const uint8_t *const parameters[3], const size_t sizes[3]) {
  if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC))
    return NULL;
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  if (CMVideoFormatDescriptionCreateFromHEVCParameterSets(
          kCFAllocatorDefault, 3, parameters, sizes, 4, NULL, &session->format) ||
      start_decoder(session)) {
    eom_video_session_destroy(session);
    return NULL;
  }
  return session;
}

eom_video_session *eom_video_vp9_decoder(unsigned width, unsigned height) {
  VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
  if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_VP9))
    return NULL;
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  /* VPCodecConfigurationRecord: profile 0, level unset, 8-bit 4:2:0,
   * unspecified color metadata and no codec initialization bytes. */
  static const uint8_t record[] = {1, 0, 0, 0, 0, 0, 0x82, 2, 2, 2, 0, 0};
  CFDictionaryRef extensions = format_atoms(CFSTR("vpcC"), record, sizeof(record));
  int failed = !extensions ||
      CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_VP9, (int)width,
                                     (int)height, extensions, &session->format) ||
      start_decoder(session);
  if (extensions)
    CFRelease(extensions);
  if (failed) {
    eom_video_session_destroy(session);
    return NULL;
  }
  return session;
}

eom_video_session *eom_video_av1_decoder(unsigned width, unsigned height) {
  VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_AV1);
  if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_AV1))
    return NULL;
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  /* AV1CodecConfigurationRecord: profile 0 (Main), level 0, 8-bit 4:2:0,
   * no initial presentation delay. The sequence header travels in-band. */
  static const uint8_t record[] = {0x81, 0x00, 0x0c, 0x00};
  CFDictionaryRef extensions = format_atoms(CFSTR("av1C"), record, sizeof(record));
  int failed = !extensions ||
      CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_AV1, (int)width,
                                     (int)height, extensions, &session->format) ||
      start_decoder(session);
  if (extensions)
    CFRelease(extensions);
  if (failed) {
    eom_video_session_destroy(session);
    return NULL;
  }
  return session;
}

eom_video_session *eom_video_jpeg_decoder(unsigned width, unsigned height) {
  if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_JPEG))
    return NULL;
  eom_video_session *session = session_create(width, height);
  if (!session)
    return NULL;
  if (CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_JPEG, (int)width,
                                     (int)height, NULL, &session->format) ||
      start_decoder(session)) {
    eom_video_session_destroy(session);
    return NULL;
  }
  return session;
}

unsigned eom_video_capabilities(enum eom_video_profile profile) {
  unsigned caps = 0;
  if (profile == EOM_VIDEO_VP9_PROFILE_0 || profile == EOM_VIDEO_AV1_PROFILE_0 ||
      profile == EOM_VIDEO_JPEG_BASELINE) {
    eom_video_session *probe = profile == EOM_VIDEO_VP9_PROFILE_0
                                   ? eom_video_vp9_decoder(320, 240)
                               : profile == EOM_VIDEO_AV1_PROFILE_0
                                   ? eom_video_av1_decoder(320, 240)
                                   : eom_video_jpeg_decoder(320, 240);
    if (probe)
      caps |= EOM_VIDEO_CAN_DECODE;
    eom_video_session_destroy(probe);
    probe = eom_video_encoder(profile, 320, 240, 30, 500000, 30, 0);
    if (probe)
      caps |= EOM_VIDEO_CAN_ENCODE;
    eom_video_session_destroy(probe);
    return caps;
  }
  if (profile >= EOM_VIDEO_H264_MAIN && profile <= EOM_VIDEO_H264_HIGH &&
      VTIsHardwareDecodeSupported(kCMVideoCodecType_H264))
    caps |= EOM_VIDEO_CAN_DECODE;
  if (profile == EOM_VIDEO_HEVC_MAIN && VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC))
    caps |= EOM_VIDEO_CAN_DECODE;
  eom_video_session *probe = eom_video_encoder(profile, 320, 240, 30, 500000, 30, 0);
  if (probe)
    caps |= EOM_VIDEO_CAN_ENCODE;
  eom_video_session_destroy(probe);
  return caps;
}

static int copy_nv12(CVPixelBufferRef image, unsigned width, unsigned height, uint8_t *data,
                     int upload) {
  CVPixelBufferLockFlags flags = upload ? 0 : kCVPixelBufferLock_ReadOnly;
  if (!image || CVPixelBufferGetPlaneCount(image) != 2 || CVPixelBufferGetWidth(image) < width ||
      CVPixelBufferGetHeight(image) < height || CVPixelBufferLockBaseAddress(image, flags))
    return -1;
  for (size_t plane = 0; plane < 2; plane++) {
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(image, plane);
    uint8_t *pixels = CVPixelBufferGetBaseAddressOfPlane(image, plane);
    for (size_t row = 0; row < (height >> plane); row++) {
      if (upload)
        memcpy(pixels, data, width);
      else
        memcpy(data, pixels, width);
      pixels += stride;
      data += width;
    }
  }
  CVPixelBufferUnlockBaseAddress(image, flags);
  return 0;
}

static int append_nal(uint8_t **output, size_t *remaining, const uint8_t *bytes, size_t size) {
  static const uint8_t start[] = {0, 0, 0, 1};
  if (*remaining < sizeof(start) || size > *remaining - sizeof(start))
    return -1;
  memcpy(*output, start, sizeof(start));
  if (bytes)
    memcpy(*output + sizeof(start), bytes, size);
  *output += sizeof(start) + size;
  *remaining -= sizeof(start) + size;
  return 0;
}

static int copy_annex_b(CMVideoCodecType codec, CMSampleBufferRef sample, uint8_t *out,
                        size_t cap, size_t *written) {
  CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
  CMBlockBufferRef data = CMSampleBufferGetDataBuffer(sample);
  if (!format || !data)
    return -1;
  size_t sets;
  int nal_length_size;
  typeof(&CMVideoFormatDescriptionGetH264ParameterSetAtIndex) parameter_at =
      codec == kCMVideoCodecType_HEVC ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex
                                      : CMVideoFormatDescriptionGetH264ParameterSetAtIndex;
  if (parameter_at(format, 0, NULL, NULL, &sets, &nal_length_size) ||
      nal_length_size != 4)
    return -1;
  size_t remaining = cap;
  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
  CFDictionaryRef metadata =
      attachments && CFArrayGetCount(attachments) ? CFArrayGetValueAtIndex(attachments, 0) : NULL;
  if (!metadata || !CFDictionaryContainsKey(metadata, kCMSampleAttachmentKey_NotSync)) {
    for (size_t i = 0; i < sets; i++) {
      const uint8_t *parameter;
      size_t size;
      if (parameter_at(format, i, &parameter, &size, NULL, NULL) ||
          append_nal(&out, &remaining, parameter, size))
        return -1;
    }
  }
  size_t length = CMBlockBufferGetDataLength(data);
  for (size_t offset = 0; offset < length;) {
    uint8_t field[4];
    if (length - offset < sizeof(field) ||
        CMBlockBufferCopyDataBytes(data, offset, sizeof(field), field))
      return -1;
    size_t size =
        (size_t)field[0] << 24 | (size_t)field[1] << 16 | (size_t)field[2] << 8 | field[3];
    offset += sizeof(field);
    if (!size || size > length - offset)
      return -1;
    uint8_t *nal = out;
    if (append_nal(&out, &remaining, NULL, size) ||
        CMBlockBufferCopyDataBytes(data, offset, size, nal + sizeof(field)))
      return -1;
    offset += size;
  }
  *written = cap - remaining;
  return *written ? 0 : -1;
}

static int copy_sample(CMSampleBufferRef sample, uint8_t *out, size_t cap, size_t *written) {
  CMBlockBufferRef data = CMSampleBufferGetDataBuffer(sample);
  if (!data)
    return -1;
  size_t length = CMBlockBufferGetDataLength(data);
  if (!length || length > cap || CMBlockBufferCopyDataBytes(data, 0, length, out))
    return -1;
  *written = length;
  return 0;
}

int eom_video_encode(eom_video_session *session, const uint8_t *nv12, size_t nv12_size,
                          int keyframe, uint8_t *output, size_t capacity, size_t *written) {
  if (!session || !session->encoder || !nv12 || !output || !capacity || !written ||
      nv12_size != (size_t)session->width * session->height * 3 / 2)
    return -1;
  *written = 0;
  CVPixelBufferRef frame = NULL;
  if (CVPixelBufferCreate(kCFAllocatorDefault, session->width, session->height,
                          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, NULL, &frame))
    return -1;
  if (copy_nv12(frame, session->width, session->height, (uint8_t *)nv12, 1)) {
    CVPixelBufferRelease(frame);
    return -1;
  }
  int rc = eom_video_encode_frame(session, frame, keyframe, output, capacity, written);
  CVPixelBufferRelease(frame);
  return rc;
}

int eom_video_frame_matches(eom_video_session *session, CVPixelBufferRef frame) {
  return session && frame && CVPixelBufferGetPlaneCount(frame) == 2 &&
         CVPixelBufferGetPixelFormatType(frame) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
         CVPixelBufferGetWidth(frame) == session->width &&
         CVPixelBufferGetHeight(frame) == session->height;
}

int eom_video_encode_frame(eom_video_session *session, CVPixelBufferRef frame, int keyframe,
                           uint8_t *output, size_t capacity, size_t *written) {
  if (!session || !session->encoder || !eom_video_frame_matches(session, frame) ||
      !output || !capacity || !written)
    return -1;
  *written = 0;
  CFDictionaryRef options =
      keyframe && session->codec != kCMVideoCodecType_JPEG
          ? hardware_spec(kVTEncodeFrameOptionKey_ForceKeyFrame)
          : NULL;
  __block CMSampleBufferRef encoded = NULL;
  CMTime time = CMTimeMake(session->frame_index++, (int32_t)session->fps);
  OSStatus status = VTCompressionSessionEncodeFrameWithOutputHandler(
      session->encoder, frame, time, CMTimeMake(1, (int32_t)session->fps), options, NULL,
      ^(OSStatus result, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
        if (!result && !(flags & kVTEncodeInfo_FrameDropped) && sample)
          encoded = (CMSampleBufferRef)CFRetain(sample);
      });
  if (options)
    CFRelease(options);
  if (!status)
    status = VTCompressionSessionCompleteFrames(session->encoder, time);
  int rc = status || !encoded ? -1
      : (session->codec == kCMVideoCodecType_H264 || session->codec == kCMVideoCodecType_HEVC)
            ? copy_annex_b(session->codec, encoded, output, capacity, written)
            : copy_sample(encoded, output, capacity, written);
  if (encoded)
    CFRelease(encoded);
  return rc;
}

int eom_video_decode_frames(eom_video_session *session, const uint8_t *access_unit,
                            size_t size, size_t nv12_size, int64_t pts,
                            eom_video_decoded_frame *frames, unsigned capacity) {
  if (!session || !session->decoder || !access_unit || !size ||
      nv12_size != (size_t)session->width * session->height * 3 / 2 || !frames || !capacity)
    return -1;
  CMBlockBufferRef data = NULL;
  CMSampleBufferRef sample = NULL;
  OSStatus status =
      CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, size, kCFAllocatorDefault, NULL,
                                         0, size, kCMBlockBufferAssureMemoryNowFlag, &data);
  if (!status)
    status = CMBlockBufferReplaceDataBytes(access_unit, data, 0, size);
  if (!status)
    status = CMSampleBufferCreateReady(kCFAllocatorDefault, data, session->format, 1, 0, NULL, 1,
                                       &size, &sample);
  if (!status)
    status = CMSampleBufferSetOutputPresentationTimeStamp(sample, CMTimeMake(pts, 1));
  __block unsigned count = 0;
  __block OSStatus decode_status = 0;
  if (!status) {
    status = VTDecompressionSessionDecodeFrameWithOutputHandler(
        session->decoder, sample, 0, NULL,
        ^(OSStatus result, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime out_pts,
          CMTime duration) {
          (void)duration;
          if (result) {
            decode_status = result;
          } else if (!(flags & kVTDecodeInfo_FrameDropped) && image) {
            if (count < capacity) {
              frames[count].image = (CVPixelBufferRef)CFRetain(image);
              frames[count].pts = out_pts.value;
              count++;
            }
          }
        });
    /* The output handler runs on a VideoToolbox dispatch queue: wait for it
     * before reading the results or releasing the sample. */
    if (!status)
      status = VTDecompressionSessionWaitForAsynchronousFrames(session->decoder);
  }
  if (getenv("EOM_VAAPI_DEBUG"))
    fprintf(stderr,
            "[VIDEO] decode %zu bytes pts=%lld: status=%d callback=%d frames=%u\n", size,
            (long long)pts, (int)status, (int)decode_status, count);
  if (sample)
    CFRelease(sample);
  if (data)
    CFRelease(data);
  if (status || decode_status) {
    for (unsigned i = 0; i < count; i++)
      CFRelease(frames[i].image);
    return -1;
  }
  return (int)count;
}

CVPixelBufferRef eom_video_decode_frame(eom_video_session *session,
                                        const uint8_t *access_unit, size_t size, size_t nv12_size) {
  eom_video_decoded_frame frames[4];
  int count = eom_video_decode_frames(session, access_unit, size, nv12_size, 0, frames, 4);
  if (count <= 0)
    return NULL;
  for (int i = 1; i < count; i++)
    CFRelease(frames[i].image);
  return frames[0].image;
}

int eom_video_download_frame(eom_video_session *session, CVPixelBufferRef frame,
                             uint8_t *nv12, size_t nv12_size) {
  if (!session || !nv12 || nv12_size != (size_t)session->width * session->height * 3 / 2)
    return -1;
  return copy_nv12(frame, session->width, session->height, nv12, 0);
}

int eom_video_decode(eom_video_session *session, const uint8_t *access_unit, size_t size,
                     uint8_t *nv12, size_t nv12_size) {
  if (!nv12)
    return -1;
  CVPixelBufferRef frame = eom_video_decode_frame(session, access_unit, size, nv12_size);
  if (!frame)
    return -1;
  int rc = eom_video_download_frame(session, frame, nv12, nv12_size);
  CVPixelBufferRelease(frame);
  return rc;
}

void eom_video_session_destroy(eom_video_session *session) {
  if (!session)
    return;
  if (session->encoder) {
    VTCompressionSessionInvalidate(session->encoder);
    CFRelease(session->encoder);
  }
  if (session->decoder) {
    if (session->counted)
      open_vt_decoders--;
    if (getenv("EOM_VAAPI_DEBUG"))
      fprintf(stderr, "[VIDEO] H.264 decoder close (%d live)\n", open_vt_decoders);
    VTDecompressionSessionInvalidate(session->decoder);
    CFRelease(session->decoder);
  }
  if (session->format)
    CFRelease(session->format);
  free(session);
}

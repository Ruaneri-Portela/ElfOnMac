/* Sound Manager extended PCM headers. Only the guest thread touches guest memory. */
typedef struct {
  uint32_t token, callback, command[2], volume, pitch, rate, frames, channels;
  uint64_t position;
  int16_t *pcm;
} sound_voice_t;

static SDL_AudioDeviceID sound_device;
static sound_voice_t voices[64];
static uint64_t sound_frames, sound_nonzero, sound_callbacks;

static void sound_mix(void *unused, Uint8 *buffer, int bytes) {
  (void)unused;
  float *out = (float *)buffer;
  int frames = bytes / (2 * sizeof(float));
  memset(buffer, 0, bytes);
  for (size_t i = 0; i < SDL_arraysize(voices); ++i) {
    sound_voice_t *v = &voices[i];
    if (!v->pcm || !v->frames)
      continue;
    uint64_t step = (uint64_t)v->rate * v->pitch / 44100;
    float left = (v->volume & 65535) / (256.f * 32768.f);
    float right = (v->volume >> 16) / (256.f * 32768.f);
    for (int j = 0; j < frames && (v->position >> 16) < v->frames; ++j) {
      const int16_t *s = v->pcm + (v->position >> 16) * v->channels;
      out[2 * j] += s[0] * left;
      out[2 * j + 1] += s[v->channels - 1] * right;
      v->position += step;
    }
    if ((v->position >> 16) >= v->frames)
      v->frames = 0;
  }
  sound_frames += frames;
  for (int i = 0; i < frames * 2; ++i) {
    if (out[i] != 0)
      ++sound_nonzero;
    out[i] = SDL_clamp(out[i], -1.f, 1.f);
  }
}

static int sound_open(void) {
  if (sound_device)
    return 1;
  if (SDL_InitSubSystem(SDL_INIT_AUDIO))
    return 0;
  SDL_AudioSpec spec = {
      .freq = 44100, .channels = 2, .format = AUDIO_F32SYS, .samples = 512, .callback = sound_mix};
  sound_device = SDL_OpenAudioDevice(NULL, 0, &spec, NULL, 0);
  if (sound_device)
    SDL_PauseAudioDevice(sound_device, 0);
  else
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
  return sound_device != 0;
}

static void sound_reset(void) {
  if (sound_device) {
    SDL_CloseAudioDevice(sound_device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    sound_device = 0;
  }
  for (size_t i = 0; i < SDL_arraysize(voices); ++i)
    free(voices[i].pcm);
  memset(voices, 0, sizeof(voices));
  sound_frames = sound_nonzero = sound_callbacks = 0;
}

static uint32_t sound_poll(mom_process_t *p, uint32_t stack) {
  uint32_t callback = 0;
  SDL_LockAudioDevice(sound_device);
  for (size_t i = 0; i < SDL_arraysize(voices); ++i) {
    sound_voice_t *v = &voices[i];
    if (!v->command[0] || !v->callback)
      continue;
    /* Keep a small device queue ahead of the cooperative guest. */
    if (v->frames && v->frames - (v->position >> 16) > v->rate / 16)
      continue;
    uint32_t args[2] = {v->token, stack + 8};
    if (!mom_process_write(p, stack, args, 8) && !mom_process_write(p, stack + 8, v->command, 8))
      callback = v->callback;
    v->command[0] = 0;
    ++sound_callbacks;
    break;
  }
  uint64_t frames = sound_frames, nonzero = sound_nonzero;
  SDL_UnlockAudioDevice(sound_device);
  if (callback && (sound_callbacks % 32 == 1))
    MRC_LOGD("mom", "Sound Manager frames=%llu nonzero=%llu callbacks=%llu", frames, nonzero,
             sound_callbacks);
  return callback;
}

static int sound_command(mom_process_t *p, unsigned op, const uint64_t *a) {
  sound_voice_t *v = NULL;
  for (size_t i = 0; i < SDL_arraysize(voices); ++i)
    if (a[0] && voices[i].token == a[0])
      v = &voices[i];
  if (!v)
    return paramErr;
  if (op == SOUND_STATUS) {
    uint8_t status[24] = {0};
    SDL_LockAudioDevice(sound_device);
    status[12] = v->frames != 0 || v->command[0] != 0;
    SDL_UnlockAudioDevice(sound_device);
    return mom_process_write(p, a[2], status, MIN(sizeof(status), a[1])) ? paramErr : noErr;
  }
  uint32_t cmd[2] = {0};
  if (op != SOUND_DISPOSE && mom_process_read(p, a[1], cmd, 8))
    return paramErr;
  uint16_t kind = cmd[0];
  if (kind == 81) {
    uint32_t hdr[13], frames;
    if (mom_process_read(p, cmd[1], hdr, sizeof(hdr)))
      return paramErr;
    memcpy(&frames, (uint8_t *)hdr + 22, 4);
    if ((hdr[5] & 255) != 255 || (hdr[12] & 65535) != 16 || (hdr[1] != 1 && hdr[1] != 2) ||
        !(hdr[2] >> 16) || frames > (1u << 22))
      return paramErr;
    size_t bytes = frames * hdr[1] * 2;
    if (!frames)
      return paramErr;
    const void *source = bridge_pointer(p, hdr[0], bytes, 0);
    if (!source)
      return paramErr;
    size_t stride = hdr[1] * sizeof(int16_t);
    uint32_t rate = hdr[2] >> 16;
    int16_t *pcm = malloc(bytes + (rate / 16) * stride);
    if (!pcm)
      return memFullErr;
    SDL_LockAudioDevice(sound_device);
    int16_t *old = v->pcm;
    size_t queued = 0;
    if (op == SOUND_QUEUE && v->frames && v->channels == hdr[1] && v->rate == rate) {
      queued = v->frames - (v->position >> 16);
      if (queued > rate / 16) {
        SDL_UnlockAudioDevice(sound_device);
        free(pcm);
        return -203; /* queueFull */
      }
      memcpy(pcm, old + (v->position >> 16) * v->channels, queued * stride);
    }
    memcpy(pcm + queued * hdr[1], source, bytes);
    v->pcm = pcm;
    v->position = queued ? v->position & 65535 : 0;
    v->frames = frames + queued;
    v->channels = hdr[1];
    v->rate = rate;
    SDL_UnlockAudioDevice(sound_device);
    free(old);
    return noErr;
  }
  int rc = noErr;
  SDL_LockAudioDevice(sound_device);
  if (op == SOUND_DISPOSE) {
    free(v->pcm);
    *v = (sound_voice_t){0};
  } else
    switch (kind) {
    case 3:
    case 4:
      v->frames = v->command[0] = 0;
      break;
    case 13:
      memcpy(v->command, cmd, 8);
      break;
    case 46:
      v->volume = cmd[1];
      break;
    case 86:
      v->pitch = cmd[1];
      break;
    default:
      rc = unimpErr;
      break;
    }
  SDL_UnlockAudioDevice(sound_device);
  if (op == SOUND_DISPOSE)
    bridge_free(p, a[0]);
  return rc;
}

/* AudioQueue callbacks run on a host thread. Publish completions only;
 * the i386 clock thunk dispatches guest code on the emulation thread. */
typedef struct {
    AudioQueueBufferRef host;
    uint32_t guest;
    atomic_bool completed;
    bool nonzero;
} mom_audio_buffer_t;

typedef struct {
    AudioQueueRef host;
    uint32_t token, callback, user, listener, context;
    atomic_bool changed;
    unsigned played, nonzero;
    mom_audio_buffer_t buffers[256];
} mom_audio_queue_t;

static mom_audio_queue_t queues[4];
static atomic_bool audio_pending;

static void audio_done(void *opaque, AudioQueueRef queue, AudioQueueBufferRef buffer) {
    (void)opaque;
    (void)queue;
    mom_audio_buffer_t *b = buffer->mUserData;
    atomic_store(&b->completed, true);
    atomic_store(&audio_pending, true);
}

static void audio_changed(void *opaque, AudioQueueRef queue, AudioQueuePropertyID property) {
    (void)queue;
    (void)property;
    mom_audio_queue_t *q = opaque;
    atomic_store(&q->changed, true);
    atomic_store(&audio_pending, true);
}

static void audio_queues_reset(void) {
    for (unsigned i = 0; i < 4; i++) {
        if (queues[i].host) AudioQueueDispose(queues[i].host, true);
    }
    memset(queues, 0, sizeof(queues));
    atomic_store(&audio_pending, false);
}

static int64_t audio_queue_call(mom_process_t *p, unsigned op, const uint64_t a[8]) {
    if (op == AQ_POLL) {
        if (current_thread || !atomic_load(&audio_pending)) return 0;
        /* Clear before scanning so a concurrent completion schedules another pass. */
        atomic_store(&audio_pending, false);
        for (unsigned i = 0; i < 4; i++) {
            mom_audio_queue_t *q = &queues[i];
            if (!q->host) continue;
            if (q->listener && atomic_exchange(&q->changed, false)) {
                uint32_t args[] = {q->context, q->token, kAudioQueueProperty_IsRunning};
                atomic_store(&audio_pending, true);
                if (mom_process_write(p, a[0], args, sizeof(args)) == MRC_OK) return q->listener;
            }
            for (unsigned j = 0; j < 256; j++) {
                mom_audio_buffer_t *b = &q->buffers[j];
                if (!b->host || !atomic_load(&b->completed) ||
                    !atomic_exchange(&b->completed, false)) continue;
                uint32_t args[] = {q->user, q->token, b->guest};
                q->played++;
                if (b->nonzero) q->nonzero++;
                if (q->played == 1 || q->played == 128 || (b->nonzero && q->nonzero == 1))
                    MRC_LOGD("mom", "AudioQueue played=%u nonzero=%u", q->played, q->nonzero);
                atomic_store(&audio_pending, true);
                if (mom_process_write(p, a[0], args, sizeof(args)) == MRC_OK) return q->callback;
            }
        }
        return 0;
    }
    if (op == AQ_NEW) {
        uint32_t args[7];
        AudioStreamBasicDescription format;
        if (mom_process_read(p, a[0], args, sizeof(args)) != MRC_OK ||
            mom_process_read(p, args[0], &format, sizeof(format)) != MRC_OK ||
            !args[1] || args[3] || args[4] || args[5] ||
            !bridge_pointer(p, args[6], 4, 1) || format.mFormatID != kAudioFormatLinearPCM)
            return paramErr;
        for (unsigned i = 0; i < 4; i++) {
            mom_audio_queue_t *q = &queues[i];
            if (q->host) continue;
            OSStatus rc = AudioQueueNewOutput(&format, audio_done, q, NULL, NULL, 0, &q->host);
            MRC_LOGD("mom", "AudioQueueNewOutput %.0f Hz %u channels rc=%d",
                     format.mSampleRate, format.mChannelsPerFrame, (int)rc);
            if (rc) return rc;
            q->token = 0x41510000u + i;
            q->callback = args[1];
            q->user = args[2];
            mom_process_write(p, args[6], &q->token, 4);
            return noErr;
        }
        return memFullErr;
    }
    unsigned index = a[0] - 0x41510000u;
    if (index >= 4 || !queues[index].host) return paramErr;
    mom_audio_queue_t *q = &queues[index];
    switch (op) {
    case AQ_ALLOC:
        if (!a[1] || a[1] > (1u << 22) || !bridge_pointer(p, a[2], 4, 1)) return paramErr;
        for (unsigned j = 0; j < 256; j++) {
            mom_audio_buffer_t *b = &q->buffers[j];
            if (b->host) continue;
            b->guest = bridge_malloc(p, 28 + a[1]);
            if (!b->guest) return memFullErr;
            OSStatus rc = AudioQueueAllocateBuffer(q->host, a[1], &b->host);
            if (rc) {
                bridge_free(p, b->guest);
                return rc;
            }
            b->host->mUserData = b;
            uint32_t desc[7] = {a[1], b->guest + 28};
            mom_process_write(p, b->guest, desc, sizeof(desc));
            mom_process_write(p, a[2], &b->guest, 4);
            return noErr;
        }
        return memFullErr;
    case AQ_ENQUEUE:
    case AQ_FREE:
        for (unsigned j = 0; j < 256; j++) {
            mom_audio_buffer_t *b = &q->buffers[j];
            if (!b->host || b->guest != a[1]) continue;
            if (op == AQ_FREE) {
                OSStatus rc = AudioQueueFreeBuffer(q->host, b->host);
                if (!rc) {
                    bridge_free(p, b->guest);
                    memset(b, 0, sizeof(*b));
                }
                return rc;
            }
            uint32_t desc[3];
            if (a[2] || mom_process_read(p, a[1], desc, sizeof(desc)) != MRC_OK ||
                desc[2] > b->host->mAudioDataBytesCapacity ||
                mom_process_read(p, desc[1], b->host->mAudioData, desc[2]) != MRC_OK)
                return paramErr;
            b->host->mAudioDataByteSize = desc[2];
            const uint8_t *samples = b->host->mAudioData;
            b->nonzero = false;
            for (unsigned n = 0; n < desc[2]; n++) {
                if (!samples[n]) continue;
                b->nonzero = true;
                break;
            }
            return AudioQueueEnqueueBuffer(q->host, b->host, 0, NULL);
        }
        return paramErr;
    case AQ_PARAM: return AudioQueueSetParameter(q->host, a[1], float_from_word(a[2]));
    case AQ_START: return a[1] ? paramErr : AudioQueueStart(q->host, NULL);
    case AQ_STOP: return AudioQueueStop(q->host, !!a[1]);
    case AQ_PAUSE: return AudioQueuePause(q->host);
    case AQ_PRIME: {
        UInt32 frames = 0;
        OSStatus rc = AudioQueuePrime(q->host, a[1], &frames);
        if (a[2] && mom_process_write(p, a[2], &frames, 4) != MRC_OK) return paramErr;
        return rc;
    }
    case AQ_ADD:
    case AQ_REMOVE: {
        if (a[1] != kAudioQueueProperty_IsRunning) return paramErr;
        if (op == AQ_REMOVE) {
            if (!q->listener || q->listener != a[2] || q->context != a[3])
                return paramErr;
            OSStatus rc = AudioQueueRemovePropertyListener(q->host, a[1], audio_changed, q);
            if (!rc) {
                q->listener = 0;
                q->context = 0;
                atomic_store(&q->changed, false);
            }
            return rc;
        }
        /* This bridge supports one listener per queue. Never overwrite it
         * or publish a guest callback if host registration fails. */
        if (!a[2] || q->listener) return paramErr;
        atomic_store(&q->changed, false);
        OSStatus rc = AudioQueueAddPropertyListener(q->host, a[1], audio_changed, q);
        if (!rc) {
            q->listener = a[2];
            q->context = a[3];
        }
        return rc;
    }
    case AQ_GET: {
        UInt32 value = 0, bytes;
        if (a[1] != kAudioQueueProperty_IsRunning ||
            mom_process_read(p, a[3], &bytes, 4) != MRC_OK || bytes < sizeof(value))
            return paramErr;
        bytes = sizeof(value);
        OSStatus rc = AudioQueueGetProperty(q->host, a[1], &value, &bytes);
        if (mom_process_write(p, a[2], &value, 4) != MRC_OK ||
            mom_process_write(p, a[3], &bytes, 4) != MRC_OK) return paramErr;
        return rc;
    }
    case AQ_DISPOSE: {
        OSStatus rc = AudioQueueDispose(q->host, true);
        if (!rc) {
            for (unsigned j = 0; j < 256; j++)
                if (q->buffers[j].host) bridge_free(p, q->buffers[j].guest);
            memset(q, 0, sizeof(*q));
        }
        return rc;
    }
    default: return paramErr;
    }
}

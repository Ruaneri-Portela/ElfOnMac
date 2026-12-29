/* Darwin i386 libc++ basic_string<char>, default (non-alternate) layout. */
static uint32_t libcxx_string(mom_process_t *p, unsigned op, const uint64_t *a) {
    uint32_t w[3] = {0}, other[3];
    int init = op == CPP_STRING_INIT || op == CPP_STR_CAP || op == CPP_STR_COPY || op == CPP_STR_SUBSTR;
    if (!init && mom_process_read(p, a[0], w, sizeof(w))) return 0;
    uint32_t heap = w[0] & 1, cap = heap ? (w[0] & ~1u) : 11;
    size_t old = heap ? w[1] : (w[0] & 255) >> 1;
    if (old >= cap) return 0;
    if (op == CPP_STR_ERASE) {
        size_t pos = a[1];
        if (pos > old) return 0;
        size_t count = MIN(a[2], old - pos);
        size_t len = old - count;
        uint32_t data_addr = heap ? w[2] : a[0] + 1;
        char *buf = bridge_pointer(p, data_addr, old + 1, 1);
        if (!buf || !bridge_pointer(p, a[0], sizeof(w), 1)) return 0;
        memmove(buf + pos, buf + pos + count, old - pos - count + 1);
        uint32_t length = len;
        uint8_t small = len << 1;
        if (heap) mom_process_write(p, a[0] + 4, &length, 4);
        else mom_process_write(p, a[0], &small, 1);
        return a[0];
    }
    size_t keep = 0, add = a[2], reserve = 0;
    uint32_t src = a[1];
    char *copy = NULL;
    switch (op) {
    case CPP_STR_CAP: reserve = a[3]; break;
    case CPP_STR_COPY: case CPP_STR_ASSIGN: case CPP_STR_SUBSTR:
        if (mom_process_read(p, src, other, sizeof(other))) return 0;
        add = other[0] & 1 ? other[1] : (other[0] & 255) >> 1;
        src = other[0] & 1 ? other[2] : src + 1;
        if (op == CPP_STR_SUBSTR) {
            if (a[2] > add || a[2] > UINT32_MAX - src) return 0;
            src += a[2];
            add = MIN(add - a[2], a[3]);
        }
        break;
    case CPP_STR_APPEND:
        copy = guest_string_copy(p, src, NULL);
        if (!copy) return 0;
        add = strlen(copy);
        keep = old;
        break;
    case CPP_STR_ASSIGN_CSTR:
        copy = guest_string_copy(p, src, NULL);
        if (!copy) return 0;
        add = strlen(copy);
        break;
    case CPP_STR_APPEND_N: keep = old; break;
    case CPP_STR_APPEND_FILL: keep = old; add = a[1]; break;
    case CPP_STR_PUSH: keep = old; add = 1; break;
    case CPP_STR_RESIZE: keep = MIN(old, a[1]); add = a[1] - keep; break;
    case CPP_STR_RESERVE: keep = old; add = 0; reserve = a[1]; break;
    }
    size_t len = keep + add, need = MAX(len, reserve);
    uint32_t dst = 0;
    if (need >= INT32_MAX) goto done;
    if (need >= cap) {
        cap = (need + 16) & ~15u;
        dst = bridge_malloc(p, cap);
        if (!dst) goto done;
    }
    uint32_t prev = heap ? w[2] : a[0] + 1;
    char *buf = bridge_pointer(p, dst ? dst : prev, len + 1, 1);
    if (!buf || (dst && keep && mom_process_read(p, prev, buf, keep))) goto done;
    if (op == CPP_STR_RESIZE || op == CPP_STR_PUSH || op == CPP_STR_APPEND_FILL)
        memset(buf + keep, op == CPP_STR_PUSH ? a[1] : a[2], add);
    else if (add) {
        const void *bytes = copy ? copy : bridge_pointer(p, src, add, 0);
        if (!bytes) goto done;
        memmove(buf + keep, bytes, add);
    }
    buf[len] = 0;
    uint32_t record[] = {cap | 1, len, dst ? dst : prev};
    uint8_t small = len << 1;
    if (heap || dst) {
        if (mom_process_write(p, a[0], record, sizeof(record))) goto done;
    } else if (mom_process_write(p, a[0], &small, 1)) goto done;
    if (dst && heap) bridge_free(p, prev);
    if (len >= 6 && len < 180 && getenv("MOM_TRACE_PROTO") &&
        !memcmp(buf + len - 6, ".proto", 6))
        MRC_LOGD("mom", "proto string op=%u this=%#x data=%#x length=%zu %.*s",
                 op, (unsigned)a[0], dst ? dst : prev, len, (int)len, buf);
    free(copy);
    return a[0];
done:
    if (dst) bridge_free(p, dst);
    free(copy);
    return 0;
}

static uint32_t libcxx_find(mom_process_t *p, const uint64_t *a, int reverse) {
    uint32_t w[3];
    if (mom_process_read(p, a[0], w, sizeof(w))) return UINT32_MAX;
    size_t len = w[0] & 1 ? w[1] : (w[0] & 255) >> 1;
    if (!len) return UINT32_MAX;
    size_t pos = a[2];
    const uint8_t *data = bridge_pointer(p, w[0] & 1 ? w[2] : a[0] + 1, len, 0);
    if (!data) return UINT32_MAX;
    if (!reverse) {
        if (pos >= len) return UINT32_MAX;
        const uint8_t *found = memchr(data + pos, (uint8_t)a[1], len - pos);
        return found ? (uint32_t)(found - data) : UINT32_MAX;
    }
    if (pos >= len) pos = len - 1;
    for (size_t i = pos + 1; i-- > 0;)
        if (data[i] == (a[1] & 0xff)) return (uint32_t)i;
    return UINT32_MAX;
}

static int libcxx_compare_cstr(mom_process_t *p, const uint64_t *a) {
    uint32_t w[3];
    if (mom_process_read(p, a[0], w, sizeof(w))) return 0;
    size_t len = w[0] & 1 ? w[1] : (w[0] & 255) >> 1;
    char *other = guest_string_copy(p, a[1], NULL);
    if (!other) return 0;
    size_t olen = strlen(other), count = MIN(len, olen);
    const void *x = bridge_pointer(p, w[0] & 1 ? w[2] : a[0] + 1, count, 0);
    int cmp = count && x ? memcmp(x, other, count) : 0;
    free(other);
    return cmp ? cmp : (len > olen) - (len < olen);
}

/* Persistent AOT metadata cache. See include/aot_cache.h. */
#include "eom/aot_cache.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- SHA-256 (FIPS 180-4) ------------------------------------------ */

static const uint32_t k256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

typedef struct {
  uint32_t h[8];
  uint64_t total;
  uint8_t buf[64];
  size_t used;
} sha256_t;

static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(sha256_t *s, const uint8_t *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
           (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
  uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25);
    uint32_t ch = (e & f) ^ (~e & g);
    uint32_t t1 = h + S1 + ch + k256[i] + w[i];
    uint32_t S0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
  s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_init(sha256_t *s) {
  static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  memcpy(s->h, iv, sizeof(iv));
  s->total = 0;
  s->used = 0;
}

static void sha256_update(sha256_t *s, const void *data, size_t n) {
  const uint8_t *p = data;
  s->total += n;
  while (n) {
    size_t take = 64 - s->used;
    if (take > n)
      take = n;
    memcpy(s->buf + s->used, p, take);
    s->used += take;
    p += take;
    n -= take;
    if (s->used == 64) {
      sha256_block(s, s->buf);
      s->used = 0;
    }
  }
}

static void sha256_final(sha256_t *s, uint8_t out[32]) {
  uint64_t bits = s->total * 8;
  uint8_t pad = 0x80;
  sha256_update(s, &pad, 1);
  uint8_t zero = 0;
  while (s->used != 56)
    sha256_update(s, &zero, 1);
  uint8_t len[8];
  for (int i = 0; i < 8; i++)
    len[i] = (uint8_t)(bits >> (56 - 8 * i));
  sha256_update(s, len, 8);
  for (int i = 0; i < 8; i++) {
    out[4 * i] = (uint8_t)(s->h[i] >> 24);
    out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
    out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
    out[4 * i + 3] = (uint8_t)s->h[i];
  }
}

void eom_sha256(const void *data, size_t len, uint8_t out[EOM_AOT_DIGEST_LEN]) {
  sha256_t s;
  sha256_init(&s);
  sha256_update(&s, data, len);
  sha256_final(&s, out);
}

int eom_sha256_fd(int fd, uint8_t out[EOM_AOT_DIGEST_LEN]) {
  if (fd < 0 || !out)
    return -1;
  sha256_t s;
  sha256_init(&s);
  uint8_t buf[65536];
  off_t off = 0;
  for (;;) {
    ssize_t n = pread(fd, buf, sizeof(buf), off);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (!n)
      break;
    sha256_update(&s, buf, (size_t)n);
    off += n;
  }
  sha256_final(&s, out);
  return 0;
}

/* ---- cache files --------------------------------------------------- */

#define AOT_MAGIC "EOMAOT\1\0"
#define AOT_HEAD 56 /* magic + schema + isa + count + reserved + digest */
#define AOT_TAIL 8  /* FNV-1a over everything before it */

static uint64_t fnv1a(const void *data, size_t n) {
  const uint8_t *p = data;
  uint64_t h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < n; i++)
    h = (h ^ p[i]) * 0x100000001b3ULL;
  return h;
}

int eom_aot_enabled(void) {
  /* Opt-in until the regression and benchmark gates pass (the brief's rule
   * for an optional fast path). EOM_AOT_CACHE=1 turns it on. */
  const char *on = getenv("EOM_AOT_CACHE");
  return on && *on && strcmp(on, "0");
}

static int aot_dir(char *out, size_t cap) {
  const char *forced = getenv("EOM_AOT_CACHE_DIR");
  if (forced && *forced) {
    snprintf(out, cap, "%s", forced);
    if (mkdir(out, 0700) && errno != EEXIST)
      return -1;
    return 0;
  }
  const char *home = getenv("HOME");
  if (!home || !*home)
    return -1;
  snprintf(out, cap, "%s/Library/Caches/ElfOnMac", home);
  if (mkdir(out, 0700) && errno != EEXIST)
    return -1;
  snprintf(out, cap, "%s/Library/Caches/ElfOnMac/aot", home);
  if (mkdir(out, 0700) && errno != EEXIST)
    return -1;
  return 0;
}

static int aot_path(const uint8_t digest[32], uint32_t isa, char *out, size_t cap) {
  char dir[1024];
  if (aot_dir(dir, sizeof(dir)))
    return -1;
  char hex[65];
  static const char dg[] = "0123456789abcdef";
  for (int i = 0; i < 32; i++) {
    hex[2 * i] = dg[digest[i] >> 4];
    hex[2 * i + 1] = dg[digest[i] & 15];
  }
  hex[64] = 0;
  snprintf(out, cap, "%s/%u-%s.aot", dir, isa, hex);
  return 0;
}

int eom_aot_load(const uint8_t digest[EOM_AOT_DIGEST_LEN], uint32_t isa,
                 void **data, size_t *len) {
  if (data)
    *data = NULL;
  if (len)
    *len = 0;
  if (!digest || !data || !len || !eom_aot_enabled())
    return -1;
  char path[1200];
  if (aot_path(digest, isa, path, sizeof(path)))
    return -1;
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return -1;
  struct stat st;
  uint8_t head[AOT_HEAD];
  int ok = fstat(fd, &st) == 0 && st.st_size >= AOT_HEAD + AOT_TAIL &&
           pread(fd, head, sizeof(head), 0) == (ssize_t)sizeof(head) &&
           !memcmp(head, AOT_MAGIC, 8);
  uint32_t schema = 0, cached_isa = 0, n = 0;
  if (ok) {
    memcpy(&schema, head + 8, 4);
    memcpy(&cached_isa, head + 12, 4);
    memcpy(&n, head + 16, 4);
    ok = schema == EOM_AOT_SCHEMA && cached_isa == isa && n <= (64u << 20) &&
         st.st_size == (off_t)(AOT_HEAD + (uint64_t)n + AOT_TAIL) &&
         !memcmp(head + 24, digest, 32);
  }
  uint8_t *blob = NULL;
  if (ok && n) {
    blob = malloc(n);
    ok = blob && pread(fd, blob, n, AOT_HEAD) == (ssize_t)n;
  }
  uint64_t stored = 0;
  if (ok)
    ok = pread(fd, &stored, 8, AOT_HEAD + (off_t)n) == 8;
  if (ok) {
    /* Recompute the checksum over head + payload. */
    uint64_t h = fnv1a(head, sizeof(head));
    for (uint32_t i = 0; i < n; i++)
      h = (h ^ blob[i]) * 0x100000001b3ULL;
    ok = h == stored;
  }
  close(fd);
  if (!ok) {
    free(blob);
    return -1;
  }
  *data = blob;
  *len = n;
  return 0;
}

int eom_aot_store(const uint8_t digest[EOM_AOT_DIGEST_LEN], uint32_t isa,
                  const void *data, size_t len) {
  if (!digest || (len && !data) || len > (64u << 20) || !eom_aot_enabled())
    return -1;
  char path[1200];
  if (aot_path(digest, isa, path, sizeof(path)))
    return -1;
  char tmpl[1300];
  snprintf(tmpl, sizeof(tmpl), "%s.XXXXXX", path);
  int fd = mkstemp(tmpl);
  if (fd < 0)
    return -1;
  uint8_t head[AOT_HEAD];
  memcpy(head, AOT_MAGIC, 8);
  uint32_t schema = EOM_AOT_SCHEMA, n = (uint32_t)len;
  memcpy(head + 8, &schema, 4);
  memcpy(head + 12, &isa, 4);
  memcpy(head + 16, &n, 4);
  uint32_t reserved = 0;
  memcpy(head + 20, &reserved, 4);
  memcpy(head + 24, digest, 32);
  uint64_t h = fnv1a(head, sizeof(head));
  const uint8_t *bytes = data;
  for (size_t i = 0; i < len; i++)
    h = (h ^ bytes[i]) * 0x100000001b3ULL;
  int ok = write(fd, head, sizeof(head)) == (ssize_t)sizeof(head) &&
           (!len || write(fd, data, len) == (ssize_t)len) &&
           write(fd, &h, 8) == 8 && fsync(fd) == 0;
  close(fd);
  if (!ok || rename(tmpl, path)) {
    unlink(tmpl);
    return -1;
  }
  return 0;
}

size_t eom_aot_validate(uint64_t *sites, size_t count, uintptr_t seg_base,
                        uint64_t seg_vaddr, size_t seg_size,
                        const uint8_t *opcode, size_t opcode_len) {
  if (!sites || (!opcode_len))
    return 0;
  size_t kept = 0;
  for (size_t i = 0; i < count; i++) {
    uint64_t va = sites[i];
    if (va < seg_vaddr || va - seg_vaddr > seg_size ||
        opcode_len > seg_size - (size_t)(va - seg_vaddr))
      continue;
    uintptr_t host = seg_base + (uintptr_t)(va - seg_vaddr);
    if (!memcmp((const void *)host, opcode, opcode_len))
      sites[kept++] = va;
  }
  return kept;
}

/* Host unit test for the persistent AOT metadata cache: digest, roundtrip,
 * corrupt/stale entries and validation against loaded bytes. */
#include "eom/aot_cache.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void digest_of(const char *text, uint8_t out[32]) {
  char tmpl[] = "/tmp/eom-aot-digest.XXXXXX";
  int fd = mkstemp(tmpl);
  assert(fd >= 0);
  assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
  assert(eom_sha256_fd(fd, out) == 0);
  close(fd);
  unlink(tmpl);
}

static void corrupt_byte(const char *path, off_t at, unsigned char x) {
  int fd = open(path, O_RDWR);
  assert(fd >= 0);
  unsigned char old;
  assert(pread(fd, &old, 1, at) == 1);
  assert(pwrite(fd, &x, 1, at) == 1);
  close(fd);
}

static char g_path[1200];

static void path_for(const uint8_t digest[32], uint32_t isa) {
  char dir[] = "/tmp/eom-aot-test.XXXXXX";
  static char root[1200];
  if (!root[0]) {
    assert(mkdtemp(dir));
    setenv("EOM_AOT_CACHE_DIR", dir, 1);
    snprintf(root, sizeof(root), "%s", dir);
  }
  static const char dg[] = "0123456789abcdef";
  char hex[65];
  for (int i = 0; i < 32; i++) {
    hex[2 * i] = dg[digest[i] >> 4];
    hex[2 * i + 1] = dg[digest[i] & 15];
  }
  hex[64] = 0;
  snprintf(g_path, sizeof(g_path), "%s/%u-%s.aot", root, isa, hex);
}

int main(void) {
  setenv("EOM_AOT_CACHE", "1", 1);
  assert(eom_aot_enabled());
  uint8_t d1[32], d2[32];
  digest_of("abc", d1);
  /* FIPS 180-4 test vector for "abc". */
  static const uint8_t abc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
                                 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                                 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
                                 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
  assert(!memcmp(d1, abc, 32));
  digest_of("different content", d2);

  path_for(d1, 62); /* point EOM_AOT_CACHE_DIR at a scratch directory */
  uint64_t sites[3] = {0x401000, 0x402000, 0x403000};
  assert(eom_aot_store(d1, 62, sites, sizeof(sites)) == 0);
  void *blob = NULL;
  size_t n = 99;
  assert(eom_aot_load(d1, 62, &blob, &n) == 0 && n == sizeof(sites) &&
         !memcmp(blob, sites, sizeof(sites)));
  uint64_t *got = blob;
  free(blob);
  /* Wrong digest and wrong ISA are misses. */
  blob = NULL;
  assert(eom_aot_load(d2, 62, &blob, &n) != 0 && blob == NULL && n == 0);
  assert(eom_aot_load(d1, 183, &blob, &n) != 0);
  /* ARM64 candidate metadata has its own ISA key and never overwrites x64. */
  uint64_t arm_offsets[] = {0, 4, 4096};
  assert(eom_aot_store(d1, 183, arm_offsets, sizeof(arm_offsets)) == 0);
  assert(eom_aot_load(d1, 183, &blob, &n) == 0 && n == sizeof(arm_offsets) &&
         !memcmp(blob, arm_offsets, n));
  free(blob);
  assert(eom_aot_load(d1, 62, &blob, &n) == 0 && !memcmp(blob, sites, n));
  free(blob);

  /* Corrupt entries fall back to discovery. */
  corrupt_byte(g_path, 0, 'X'); /* magic */
  assert(eom_aot_load(d1, 62, &blob, &n) != 0);
  assert(eom_aot_store(d1, 62, sites, sizeof(sites)) == 0); /* republish */
  corrupt_byte(g_path, 8, 9); /* schema */
  assert(eom_aot_load(d1, 62, &blob, &n) != 0);
  assert(eom_aot_store(d1, 62, sites, sizeof(sites)) == 0);
  corrupt_byte(g_path, 56, 0x7f); /* payload -> checksum mismatch */
  assert(eom_aot_load(d1, 62, &blob, &n) != 0);
  assert(eom_aot_store(d1, 62, sites, sizeof(sites)) == 0);
  assert(truncate(g_path, 40) == 0); /* truncated */
  assert(eom_aot_load(d1, 62, &blob, &n) != 0);

  /* Validation against loaded bytes: only 0f 05 sites survive. */
  assert(eom_aot_store(d1, 62, sites, sizeof(sites)) == 0);
  assert(eom_aot_load(d1, 62, &blob, &n) == 0 && n == sizeof(sites));
  got = blob;
  size_t size = 0x3000;
  uint8_t *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(mem != MAP_FAILED);
  mem[0x1000 - 0x1000] = 0x0f;
  mem[0x1001 - 0x1000 + 0] = 0x05; /* site 0x401000 is valid */
  /* 0x402000 invalid, 0x403000 outside */
  const uint8_t op[2] = {0x0f, 0x05};
  size_t kept = eom_aot_validate(got, n / sizeof(*got), (uintptr_t)mem, 0x401000, 0x2000, op, 2);
  assert(kept == 1 && got[0] == 0x401000);
  free(blob);
  munmap(mem, size);

  /* Disabled by the environment. */
  setenv("EOM_AOT_CACHE", "0", 1);
  assert(!eom_aot_enabled());
  assert(eom_aot_store(d1, 62, sites, 3) != 0);
  assert(eom_aot_load(d1, 62, &blob, &n) != 0);
  unsetenv("EOM_AOT_CACHE");

  puts("aot cache regression tests passed");
  return 0;
}

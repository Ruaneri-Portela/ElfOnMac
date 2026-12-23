/* Probe for a native 32-bit FS base via the LDT. See include/fs_ldt.h. */
#include "eom/fs_ldt.h"

#if defined(__x86_64__) && defined(__APPLE__)
#include <architecture/i386/desc.h>
#include <architecture/i386/table.h>
#include <errno.h>
#include <i386/user_ldt.h>
#include <string.h>
#include <sys/sysctl.h>

static int g_ldt_result = -2; /* not probed yet */

/* Rosetta aborts the process on i386_set_ldt ("not supported"), so the
 * translator must be detected before the call, not by its return value. */
static int running_translated(void) {
  int translated = 0;
  size_t len = sizeof(translated);
  if (sysctlbyname("sysctl.proc_translated", &translated, &len, NULL, 0) < 0)
    return 0; /* the key only exists on Apple Silicon */
  return translated == 1;
}

int eom_ldt_probe(void) {
  if (g_ldt_result != -2)
    return g_ldt_result;
  g_ldt_result = 0;
  if (running_translated())
    return g_ldt_result;
  const unsigned base = 0x12345000u;
  union ldt_entry entry, got;
  memset(&entry, 0, sizeof(entry));
  entry.data.limit00 = 0xffff;
  entry.data.base00 = base & 0xffff;
  entry.data.base16 = (base >> 16) & 0xff;
  entry.data.type = DESC_DATA_WRITE;
  entry.data.dpl = 3;
  entry.data.present = 1;
  entry.data.limit16 = 0xf;
  entry.data.stksz = DESC_DATA_32B;
  entry.data.granular = DESC_GRAN_BYTE;
  entry.data.base24 = (base >> 24) & 0xff;
  errno = 0;
  int sel = i386_set_ldt((int)LDT_AUTO_ALLOC, &entry, 1);
  if (sel < 0)
    return g_ldt_result; /* ENOSYS under Rosetta, or no LDT support */
  memset(&got, 0, sizeof(got));
  int ok = 0;
  if (i386_get_ldt(sel, &got, 1) == 0) {
    unsigned readback = (unsigned)got.data.base00 | ((unsigned)got.data.base16 << 16) |
                        ((unsigned)got.data.base24 << 24);
    ok = readback == base;
  }
  /* Release the entry whatever the readback said. */
  if (i386_set_ldt(sel, NULL, 0) < 0)
    ok = 0;
  g_ldt_result = ok;
  return g_ldt_result;
}
#else
int eom_ldt_probe(void) { return -1; }
#endif

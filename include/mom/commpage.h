#ifndef MOM_COMMPAGE_H
#define MOM_COMMPAGE_H

#include <stddef.h>
#include <stdint.h>

#include "mom/process.h"
#include "mrc/status.h"

/* Darwin commpage for x86-64 guests.
 *
 * The data page lives at the fixed address the guest ABI expects and carries
 * the signature, version, CPU/memory/page-size facts and a monotonic time
 * base. The text page (commpage routines) is not implemented yet. */

#define MOM_COMMPAGE_X86_64_BASE UINT64_C(0x7fffffe00000)
#define MOM_COMMPAGE_WINDOW_DEFAULT UINT64_C(0x700000000000)
#define MOM_COMMPAGE_DATA_SIZE 4096u
#define MOM_COMMPAGE_VERSION 14

typedef struct mom_commpage mom_commpage_t;

mrc_status_t mom_commpage_create(mom_commpage_t **out);
/* Map at an explicit address (tests / hosts where the ABI address is free). */
mrc_status_t mom_commpage_create_at(uint64_t address, mom_commpage_t **out);
void mom_commpage_destroy(mom_commpage_t *commpage);
uint64_t mom_commpage_base(const mom_commpage_t *commpage);
size_t mom_commpage_size(const mom_commpage_t *commpage);
/* Register the read-only data page in the guest process address space. */
mrc_status_t mom_commpage_register(mom_commpage_t *commpage,
                                   mom_process_t *process);
/* Rewrite absolute references to the x86-64 ABI commpage address so they
 * point at this commpage's window instead. Returns the number of patched
 * sites. Used when the ABI address is reserved by the host. */
size_t mom_commpage_patch(mom_process_t *process, const mom_macho_t *image,
                          uint64_t window);
/* Patch a raw (already mapped) range, toggling it writable while scanning. */
size_t mom_commpage_patch_region(uint64_t base, uint64_t size, uint64_t window);

#endif

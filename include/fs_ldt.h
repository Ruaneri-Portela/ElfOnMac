/* Capability probe for a native 32-bit FS base through the x86 LDT.
 *
 * Stock macOS cannot write a 64-bit FS base, but a 64-bit task can still own
 * an LDT entry whose 32-bit data-segment base is loaded into FS. The probe
 * tests that facility without committing the runtime to it: integration is
 * only justified if the probe succeeds on the target host.
 */
#ifndef EOM_FS_LDT_H
#define EOM_FS_LDT_H

/* 1: an LDT data descriptor was installed, read back and released.
 * 0: the host refused (no LDT, or Rosetta does not implement it).
 * -1: not applicable on this architecture. */
int eom_ldt_probe(void);

#endif

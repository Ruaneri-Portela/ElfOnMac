/* Reserve Linux's conventional ET_EXEC address range before dyld/Rosetta
 * allocate their own memory. The section is zero-fill, not file payload;
 * pure_instructions makes the segment maxprot RWX so the loader can
 * mprotect guest segments. */
.section __GUEST,__image,zerofill,pure_instructions
.p2align 12
.globl _eom_x86_image
_eom_x86_image:
.space 0x4000000

/* Pointer form used by loader.c: its value is the reservation base. */
.data
.p2align 3
.globl _eom_x86_image_base
_eom_x86_image_base:
.quad _eom_x86_image

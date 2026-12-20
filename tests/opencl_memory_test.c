#include "../src/lib/bind/graphics/opencl_memory.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void) {
  char readable[] = "guest";
  size_t string_size = 0;
  assert(eom_opencl_guest_range((uintptr_t)readable, sizeof(readable), 0));
  assert(eom_opencl_guest_range((uintptr_t)readable, sizeof(readable), 1));
  assert(eom_opencl_guest_string((uintptr_t)readable, sizeof(readable), &string_size));
  assert(string_size == 5);
  assert(!eom_opencl_guest_range(0, sizeof(readable), 0));
  assert(eom_opencl_guest_range(0, 0, 0));
  assert(!eom_opencl_guest_range(UINTPTR_MAX - 3, 8, 0));
  assert(!eom_opencl_guest_string(1, 64, NULL));
  char unterminated[] = {'n', 'o', 'n', 'e'};
  assert(!eom_opencl_guest_string((uintptr_t)unterminated, sizeof(unterminated), NULL));

  long page_size = sysconf(_SC_PAGESIZE);
  assert(page_size > 0);
  void *page = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(page != MAP_FAILED);
  memcpy(page, "ok", 3);
  assert(eom_opencl_guest_string((uintptr_t)page, 3, &string_size));
  assert(string_size == 2);
  assert(mprotect(page, (size_t)page_size, PROT_READ) == 0);
  assert(eom_opencl_guest_range((uintptr_t)page, 3, 0));
  assert(!eom_opencl_guest_range((uintptr_t)page, 3, 1));
  assert(!eom_opencl_guest_string((uintptr_t)page + page_size, 1, NULL));
  assert(munmap(page, (size_t)page_size) == 0);
  puts("OpenCL guest memory validation PASS");
  return 0;
}

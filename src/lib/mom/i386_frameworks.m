#include "i386_frameworks.h"

#include "mom/fex_backend.h"

#import <AppKit/AppKit.h>
#import <objc/objc-sync.h>

#include <errno.h>
#include <string.h>

enum {
    THUNK_OFFSET = 0x200,
    THUNK_SIZE = 40,
    GLOBAL_OFFSET = 0x800,
};

enum framework_call {
    CF_GET_TYPE,
    CF_RELEASE,
    CF_ARRAY_TYPE,
    CF_DICTIONARY_TYPE,
    CF_STRING_LENGTH,
    CF_STRING_GET_CSTR,
    CF_STRING_COMPARE,
    CF_STRING_ENCODING,
    CF_STRING_MAX_SIZE,
    NS_POINT_IN_RECT,
    OBJC_SYNC_ENTER,
    OBJC_SYNC_EXIT,
    CALL_COUNT,
};

static const struct {
    const char *name;
    uint8_t words;
} calls[CALL_COUNT] = {
    [CF_GET_TYPE] = {"_CFGetTypeID", 1},
    [CF_RELEASE] = {"_CFRelease", 1},
    [CF_ARRAY_TYPE] = {"_CFArrayGetTypeID", 0},
    [CF_DICTIONARY_TYPE] = {"_CFDictionaryGetTypeID", 0},
    [CF_STRING_LENGTH] = {"_CFStringGetLength", 1},
    [CF_STRING_GET_CSTR] = {"_CFStringGetCString", 4},
    [CF_STRING_COMPARE] = {"_CFStringCompare", 3},
    [CF_STRING_ENCODING] = {"_CFStringGetSystemEncoding", 0},
    [CF_STRING_MAX_SIZE] = {"_CFStringGetMaximumSizeForEncoding", 2},
    [NS_POINT_IN_RECT] = {"_NSPointInRect", 6},
    [OBJC_SYNC_ENTER] = {"_objc_sync_enter", 1},
    [OBJC_SYNC_EXIT] = {"_objc_sync_exit", 1},
};

#define OBJECT_GLOBAL(name) {"_" #name, &name}
/* Legacy guests import NSStringPboardType as well as its modern replacement. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static const struct {
    const char *name;
    const void *host_slot; /* Storage for a constant CF/Objective-C reference. */
} globals[] = {
    OBJECT_GLOBAL(kCFAllocatorDefault),
    OBJECT_GLOBAL(kCFBooleanFalse),
    OBJECT_GLOBAL(kCFBooleanTrue),
    OBJECT_GLOBAL(kCFRunLoopCommonModes),
    OBJECT_GLOBAL(kCFRunLoopDefaultMode),
    OBJECT_GLOBAL(NSPasteboardTypeString),
    OBJECT_GLOBAL(NSStringPboardType),
    OBJECT_GLOBAL(NSDefaultRunLoopMode),
    OBJECT_GLOBAL(NSDeviceRGBColorSpace),
    OBJECT_GLOBAL(NSApplicationDidBecomeActiveNotification),
    OBJECT_GLOBAL(NSWindowDidBecomeKeyNotification),
    OBJECT_GLOBAL(NSWindowDidDeminiaturizeNotification),
    OBJECT_GLOBAL(NSWindowDidExposeNotification),
    OBJECT_GLOBAL(NSWindowDidMiniaturizeNotification),
    OBJECT_GLOBAL(NSWindowDidMoveNotification),
    OBJECT_GLOBAL(NSWindowDidResignKeyNotification),
    OBJECT_GLOBAL(NSWindowDidResizeNotification),
    {"_NSZeroPoint", NULL}, /* Two zero CGFloat values (float in i386). */
};
#pragma clang diagnostic pop
#undef OBJECT_GLOBAL

enum { GLOBAL_COUNT = sizeof(globals) / sizeof(globals[0]) };
_Static_assert(THUNK_OFFSET + THUNK_SIZE * CALL_COUNT <= GLOBAL_OFFSET,
               "framework thunks overlap globals");
_Static_assert(GLOBAL_OFFSET + 8 * GLOBAL_COUNT <= 4096,
               "framework globals exceed the stub page");

static CFTypeRef host_constant(size_t index) {
    CFTypeRef object = NULL;
    if (globals[index].host_slot)
        memcpy(&object, globals[index].host_slot, sizeof(object));
    return object;
}

void mom_i386_frameworks_init(uint8_t *page, uint32_t guest_base) {
    /* Darwin i386 cdecl -> MOM host trap registers. Preserve the four
     * callee-saved registers before loading any argument words. */
    static const uint8_t save[] = {0x55, 0x57, 0x56, 0x53};
    static const uint8_t restore[] = {0x5b, 0x5e, 0x5f, 0x5d, 0xc3};
    static const uint8_t registers[] = {3, 1, 2, 6, 7, 5};
    for (size_t i = 0; i < CALL_COUNT; i++) {
        uint8_t *code = page + THUNK_OFFSET + i * THUNK_SIZE;
        memcpy(code, save, sizeof(save));
        code += sizeof(save);
        for (uint8_t word = 0; word < calls[i].words; word++) {
            *code++ = 0x8b; /* mov reg, [esp + disp8] */
            *code++ = 0x44 | (registers[word] << 3);
            *code++ = 0x24;
            *code++ = 20 + 4 * word;
        }
        uint32_t trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + i;
        *code++ = 0xb8; /* mov eax, imm32 */
        memcpy(code, &trap, sizeof(trap));
        code += sizeof(trap);
        *code++ = 0xcd; /* int $0x80 */
        *code++ = 0x80;
        memcpy(code, restore, sizeof(restore));
    }
    for (size_t i = 0; i < GLOBAL_COUNT; i++) {
        CFTypeRef object = host_constant(i);
        if (!object) continue;
        size_t canonical = 0;
        while (canonical < i && host_constant(canonical) != object) canonical++;
        uint32_t offset = GLOBAL_OFFSET + 8 * i;
        uint32_t token = guest_base + GLOBAL_OFFSET + 8 * canonical;
        memcpy(page + offset, &token, sizeof(token));
    }
}

static uint64_t stub_base(const mom_process_t *process) {
    uint64_t window = mom_process_window_base(process);
    uint64_t stub = mom_process_return_stub(process);
    return window && stub > window ? stub - window : 0;
}

uint64_t mom_i386_framework_symbol(const mom_process_t *process,
                                   const char *name) {
    uint64_t base = stub_base(process);
    if (!base) return 0;
    for (size_t i = 0; i < CALL_COUNT; i++)
        if (!strcmp(name, calls[i].name))
            return base + THUNK_OFFSET + THUNK_SIZE * i;
    for (size_t i = 0; i < GLOBAL_COUNT; i++)
        if (!strcmp(name, globals[i].name))
            return base + GLOBAL_OFFSET + 8 * i;
    return 0;
}

static CFTypeRef guest_constant(uint64_t base, uint64_t token) {
    uint64_t start = base + GLOBAL_OFFSET;
    if (token < start || token >= start + GLOBAL_COUNT * 8 ||
        (token - start) % 8)
        return NULL;
    return host_constant((token - start) / 8);
}

static CFStringRef guest_string(uint64_t base, uint64_t token) {
    CFTypeRef object = guest_constant(base, token);
    return object && CFGetTypeID(object) == CFStringGetTypeID() ? object : NULL;
}

static CGFloat cgfloat_from_word(uint64_t word) {
    uint32_t bits = (uint32_t)word;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

int64_t mom_i386_framework_call(mom_process_t *process, uint64_t operation,
                                const uint64_t args[8]) {
    uint64_t base = stub_base(process);
    if (!base) return -ENOSYS;
    switch (operation - MOM_I386_FRAMEWORK_FIRST_OP) {
    case CF_GET_TYPE: {
        CFTypeRef object = guest_constant(base, args[0]);
        return object ? (uint32_t)CFGetTypeID(object) : 0;
    }
    case CF_RELEASE:
        /* This bridge exposes only borrowed, process-lifetime constants. */
        return guest_constant(base, args[0]) ? 0 : -EINVAL;
    case CF_ARRAY_TYPE:
        return (uint32_t)CFArrayGetTypeID();
    case CF_DICTIONARY_TYPE:
        return (uint32_t)CFDictionaryGetTypeID();
    case CF_STRING_LENGTH: {
        CFStringRef string = guest_string(base, args[0]);
        return string ? CFStringGetLength(string) : -1;
    }
    case CF_STRING_GET_CSTR: {
        CFStringRef string = guest_string(base, args[0]);
        int32_t size = (int32_t)args[2];
        if (!string || size <= 0 ||
            !mom_process_check_range(process, args[1], (size_t)size, 1))
            return 0;
        char *buffer = (char *)(uintptr_t)mom_process_guest_to_host(process, args[1]);
        return CFStringGetCString(string, buffer, size, (CFStringEncoding)args[3]);
    }
    case CF_STRING_COMPARE: {
        CFStringRef left = guest_string(base, args[0]);
        CFStringRef right = guest_string(base, args[1]);
        return left && right ? CFStringCompare(left, right, (uint32_t)args[2]) : -1;
    }
    case CF_STRING_ENCODING:
        return CFStringGetSystemEncoding();
    case CF_STRING_MAX_SIZE: {
        int32_t length = (int32_t)args[0];
        if (length < 0) return -1;
        CFIndex size = CFStringGetMaximumSizeForEncoding(length,
                                                         (CFStringEncoding)args[1]);
        return size <= INT32_MAX ? size : -1;
    }
    case NS_POINT_IN_RECT: {
        NSPoint point = NSMakePoint(cgfloat_from_word(args[0]),
                                    cgfloat_from_word(args[1]));
        NSRect rect = NSMakeRect(cgfloat_from_word(args[2]), cgfloat_from_word(args[3]),
                                 cgfloat_from_word(args[4]), cgfloat_from_word(args[5]));
        return NSPointInRect(point, rect);
    }
    case OBJC_SYNC_ENTER:
    case OBJC_SYNC_EXIT: {
        CFTypeRef object = guest_constant(base, args[0]);
        if (args[0] && !object) return OBJC_SYNC_NOT_OWNING_THREAD_ERROR;
        if (operation - MOM_I386_FRAMEWORK_FIRST_OP == OBJC_SYNC_ENTER)
            return objc_sync_enter((id)object);
        return objc_sync_exit((id)object);
    }
    default:
        return -ENOSYS;
    }
}

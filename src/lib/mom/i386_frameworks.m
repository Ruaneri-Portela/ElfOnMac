#include "i386_frameworks.h"

#include "mom/fex_backend.h"
#include "mom/fex_host.h"
#include "mom/fd_table.h"
#include <CFNetwork/CFNetwork.h>
#include <AudioToolbox/AudioToolbox.h>
#include <Security/Security.h>
#include <dlfcn.h>
#include "mrc/log.h"
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/gliDispatch.h>

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <CoreText/CoreText.h>
#import <IOKit/IOKitLib.h>
#import <objc/objc-sync.h>

#include <ctype.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <iconv.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <limits.h>
#include <locale.h>
#include <wchar.h>
#include <xlocale.h>
#include <mach/mach_time.h>
#include <servers/bootstrap.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <time.h>
#include <termios.h>
#include <unistd.h>
#ifdef MOM_HOST_SDL2
#include <SDL.h>
#endif

enum {
    BSEARCH_OFFSET = 0x2000,
    THUNK_OFFSET = 0x2050,
    THUNK_BASE_BYTES = 16, /* save + mov eax + int + restore */
    RETURN_FIXUP_BYTES = 6,
    GLOBAL_OFFSET = 0xE00,
    HANDLE_OFFSET = MOM_I386_HANDLE_OFFSET,
    HANDLE_COUNT = 1024,
    SCRATCH_OFFSET = 8,
    RUNE_OFFSET = 0x1000,
    SCAN_OFFSET = 0x1c80,
    INT_TYPEINFO_OFFSET = 0x1d00,
    BAD_ALLOC_TYPEINFO = 0x1d20,
    BAD_ALLOC_VTABLE = 0x1d60,
    RTTI_CLASS = 0x1d80,
    RTTI_SINGLE = 0x1da0,
    RTTI_MULTIPLE = 0x1dc0,
    EMPTY_STRING_REP = MOM_I386_BRIDGE_HEAP_BASE + 64,
    EXIT_OFFSET = 0x1e00,
    SHELL_EXIT_OFFSET = 0x1e30,
    FINALIZE_OFFSET = 0x1e40,
    THREAD_EXIT_OFFSET = 0x1e80,
    AUDIO_PUMP_OFFSET = 0x1ea0,
    MOD_RUN_OFFSET = 0x1ed1, /* after the plain ret at MOM_I386_STUB_RET_OFFSET */
    SORT_OFFSET = 0x1f00,
    STRCMP_OFFSET = 0x1f60,
    SETJMP_OFFSET = 0x1f80,
    LONGJMP_OFFSET = 0x1fc0,
    DTOR_HEAD = MOM_I386_BRIDGE_HEAP_BASE + 16,
    STRING_LIMIT = 1u << 20,
};

enum framework_return {
    RET_INT = 0,
    RET_DOUBLE,
    RET_FLOAT,
    RET_U64,
    RET_CONTEXT,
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
    CF_STRING_CREATE_WITH_CSTRING,
    CF_ARRAY_GET_COUNT,
    CF_ARRAY_GET_VALUE_AT_INDEX,
    CF_DICTIONARY_GET_VALUE,
    CF_DICTIONARY_GET_VALUE_IF_PRESENT,
    CF_NUMBER_GET_VALUE,
    CF_NUMBER_CREATE,
    CF_BUNDLE_GET_MAIN_BUNDLE, BUNDLE_EXEC_URL, URL_FS_REP,
    BUNDLE_URL, BUNDLE_RESOURCE, BUNDLE_KEY, URL_REF, REF_URL, REF_PATH,
    REF_CATALOG, PB_CATALOG, REF_FOLDER, REF_COMPARE, REF_CHILD, GLU_CHECK,
    PB_VOLUME, CLASSIC_FOLDER, SPEC_REF, NEW_CLEAR, BUNDLE_FUNCTION,
    URL_FROM_PATH, URL_PARENT, URL_LAST, URL_STRING, URL_APPEND, URL_FROM_BYTES, URL_COPY_PATH,
    CF_UUID_CREATE, CF_STRING_MUTABLE, CF_ARRAY_MUTABLE, CF_STRING_FS, CF_BUNDLE_ID,
    FORK_NAME, FORK_OPEN, FORK_CLOSE, FORK_READ, FORK_WRITE, FORK_SEEK,
    FORK_TELL, FORK_SIZE, FORK_TRUNCATE, REF_CREATE,
    ITER_OPEN, ITER_CLOSE, ITER_BULK,
    VOL_INFO, REF_RENAME, REF_DELETE, CF_CHARSET, CF_MEMBER,
    CF_BUNDLE_GET_INFO_DICTIONARY,
    CF_RUNLOOP_GET_CURRENT,
    NS_SEARCH_PATH_FOR_DIRECTORIES,
    C_STRLEN,
    C_STRCMP,
    C_STRNCMP,
    C_STRCASECMP,
    C_STRNCASECMP,
    C_STRCHR,
    C_STRRCHR,
    C_STRSTR,
    C_STRSPN,
    C_STRCSPN,
    C_STRPBRK,
    C_STRTOK,
    C_STRTOK_R,
    C_STRLCPY,
    C_STRLCAT,
    C_MEMCPY,
    C_MEMMOVE,
    C_MEMSET,
    C_MEMCMP,
    C_MEMMOVE_CHK,
    C_MEMSET_CHK,
    C_ATOI,
    C_STRTOL,
    C_STRTOUL,
    C_ABS,
    C_TOLOWER,
    C_TOUPPER,
    C_MACH_TIMEBASE_INFO,
    C_MALLOC,
    C_MALLOC_SIZE,
    C_FREE,
    C_CALLOC,
    C_REALLOC,
    C_STRDUP,
    C_GETENV,
    C_SETENV, C_UNSETENV, C_GETEUID, C_PAGESIZE, C_VFPRINTF,
    C_NANOSLEEP,
    C_ERROR,
    C_GETTIMEOFDAY,
    C_SYSCONF,
    CF_ABSOLUTE_TIME,
    MACH_ABSOLUTE_TIME,
    C_SIN,
    C_COS, C_COSH, C_SINH, C_TANH, C_FABS,
    C_SINF,
    C_COSF,
    C_ATAN,
    C_ATAN2,
    C_CEIL,
    C_FLOOR,
    C_LOG,
    C_POW,
    C_POWF,
    C_ACOS,
    C_ACOSF,
    C_ASIN,
    C_ASINF,
    C_ATANF,
    C_ATAN2F,
    C_TAN,
    C_TANF,
    C_CEILF,
    C_FLOORF,
    C_RINT,
    C_LDEXP,
    C_EXP,
    C_EXPF,
    C_LOGF,
    C_FMOD,
    C_FMODF,
    C_FMAXF,
    C_FMINF,
    C_ROUNDF,
    C_LOG10,
    C_FREXP,
    C_MODF,
    C_SCALBN,
    C_ATOF,
    C_STRTOD,
    C_STRTOLL,
    C_STRTOULL,
    C_DIVDI3,
    C_MODDI3,
    C_UDIVDI3,
    C_UMODDI3,
    C_OSATOMIC_CAS32_BARRIER,
    C_SCHED_GET_PRIORITY_MAX,
    C_SCHED_GET_PRIORITY_MIN,
    C_SYSCTL,
    C_SYSCTLBYNAME,
    C_MKDIR, C_REMOVE,
    C_STAT_LEGACY, C_LSTAT_LEGACY, C_FSTAT_LEGACY, C_LSEEK,
    C_FOPEN,
    C_POPEN,
    C_FWRITE,
    C_FREAD,
    C_FGETS,
    C_FCLOSE,
    C_FFLUSH,
    C_FERROR,
    C_FSEEK,
    C_FTELL,
    C_MASKRUNE,
    C_DLOPEN,
    C_DLSYM,
    C_DLCLOSE,
    C_EXIT,
    GXX_PERSONALITY,
    CXA_ATEXIT,
    CXA_GUARD_ACQUIRE, CXA_ALLOC_EXC, CXA_FREE_EXC,
    CXA_GUARD_RELEASE,
    CXA_GUARD_ABORT,
    LIBCXX_THREAD_STRUCT_CTOR,
    LIBCXX_THREAD_LOCAL_DATA,
    THREAD_SELF,
    KEY_CREATE,
    KEY_DELETE,
    KEY_SET,
    KEY_GET,
    MUTEX_ATTR_INIT,
    MUTEX_ATTR_TYPE,
    MUTEX_ATTR_DESTROY,
    MUTEX_INIT,
    MUTEX_LOCK,
    MUTEX_TRY,
    MUTEX_UNLOCK,
    MUTEX_DESTROY,
    C_USLEEP,
    C_GETPID,
    C_MACH_THREAD_SELF,
    C_PTHREAD_ATFORK, C_FORK,
    C_ATEXIT,
    C_IOCTL,
    C_TIME,
    C_RAND,
    C_SRAND,
    C_FIXUNSDFDI,
    C_ATOLL,
    C_ATOMIC_CAS64,
    C_FGETC,
    C_YIELD,
    C_STRCPY, C_STPCPY, C_STRCAT_CHK, C_ADD32, C_GETGID, C_GETEGID, C_FPUTC,
    C_STRNCPY,
    C_STRCAT,
    C_STRNCAT,
    C_BZERO,
    COND_ATTR_INIT, COND_ATTR_DESTROY, COND_INIT,
    COND_DESTROY,
    COND_SIGNAL,
    COND_BROADCAST,
    C_STAT,
    C_FSTAT,
    C_ACCESS,
    C_CHDIR,
    C_GETCWD,
    C_OPEN,
    C_CLOSE,
    C_INET_ADDR,
    C_FINITE,
    C_ISNANF,
    C_ISATTY,
    C_GETRUSAGE,
    C_GETLOADAVG,
    C_GETUID,
    C_SHM_OPEN,
    C_CHMOD,
    C_OPENDIR, C_READDIR, C_READDIR_R, C_CLOSEDIR,
    KEYMGR_DWARF2, KEYMGR_GET, KEYMGR_GET2, KEYMGR_SET,
    RIPEMD_INIT, RIPEMD_UPDATE, RIPEMD_FINAL, RIPEMD_ONE,
    QD_ADD_PT, QD_SUB_PT, QD_EQUAL_PT, QD_PT_IN_RECT, QD_OFFSET_RECT,
    QD_EMPTY_RECT, QD_EQUAL_RECT, QD_SET_RECT, QD_PIN_RECT,
    QD_BACK_COLOR, QD_FORE_COLOR, QD_RGB_BACK, QD_RGB_FORE, QD_PEN_NORMAL,
    QD_INIT_CURSOR, QD_HIDE_CURSOR, QD_SHOW_CURSOR, QD_SET_CURSOR,
    QD_BEGIN_UPDATE, QD_END_UPDATE, QD_FILL_RECT, QD_ERASE_RECT,
    QD_PAINT_RECT, QD_FRAME_RECT, QD_INVERT_RECT, QD_CLIP_RECT,
    QD_GET_PORT_BOUNDS, QD_SYS_BEEP, QD_HIDE_MENUBAR, QD_SHOW_MENUBAR,
    WIN_CLASSIC, WIN_CREATE, WIN_CREATE_NIB, WIN_DISPOSE, WIN_SHOW, WIN_HIDE,
    WIN_ACTIVATE, WIN_SELECT, WIN_BRING_FRONT, WIN_FRONT_WINDOW, WIN_NEXT,
    WIN_BOUNDS, WIN_SET_BOUNDS, WIN_SET_TITLE, WIN_VISIBLE, WIN_KIND,
    WIN_GET_PORT, WIN_FROM_PORT, WIN_GET_REFCON, WIN_SET_REFCON,
    WIN_EVENT_TARGET, PORT_GET, PORT_SET,
    EVT_RECEIVE, EVT_WAIT_NEXT, EVT_CLASS, EVT_KIND, EVT_PARAM,
    EVT_SET_PARAM, EVT_RELEASE, EVT_RETAIN, EVT_INSTALL, EVT_ADD_TYPES,
    EVT_REMOVE_TYPES, EVT_CALL_NEXT, EVT_SEND, EVT_CONVERT, EVT_RUN_LOOP,
    EVT_QUIT_LOOP, EVT_GET_LOOP, EVT_APP_TARGET, EVT_IS_CONTEXT,
    KEY_TICKCOUNT, KEY_GET_MOUSE, KEY_GLOBAL_MOUSE, KEY_GET_KEYS, KEY_DBL_TIME,
    MENU_COUNT, MENU_ENABLE, MENU_DISABLE, MENU_CHECK, MENU_APPEND,
    MENU_DELETE, MENU_GET_HANDLE,
    DLG_CREATE_ALERT, DLG_RUN_ALERT, DLG_ALERT_PARAMS, DLG_MODAL,
    DLG_NEW, DLG_ITEM, DLG_STOP,
    DLG_DISPOSE, DLG_GET_WINDOW, DLG_GET_ITEM_TEXT, DLG_SET_ITEM_TEXT,
    AGL_CHOOSE, AGL_CREATE, AGL_DESTROY, AGL_SET_CURRENT, AGL_GET_CURRENT,
    AGL_SET_DRAWABLE, AGL_GET_DRAWABLE, AGL_SWAP, AGL_SET_INT, AGL_GET_INT,
    SCREEN_FIRST, SCREEN_NEXT, SCREEN_ID, SCREEN_DEVICE, RENDERER_FREE,
    DM_LIST, DM_INDEX, DM_FREE, DM_UPP, DM_UPP_FREE, MODE_BEST, MODE_RATE, MODE_CURRENT, MODE_SET,
    SOUND_NEW, SOUND_DISPOSE, SOUND_STATUS, SOUND_QUEUE, SOUND_NOW,
    KEY_TRANSLATE, MOUSE_WARP,
    KEY_MODIFIERS, KEY_BUTTON,
    AGL_ERROR, AGL_VERSION, AGL_NEXT_RENDERER, AGL_QUERY_RENDERER,
    AGL_DESCRIBE, AGL_SET_FULLSCREEN, AGL_GET_VSCREEN, AGL_CREATE_PBUFFER,
    AGL_SET_PBUFFER, AGL_DESTROY_PBUFFER, AGL_TEX_IMAGE, AGL_UPDATE,
    CARBON_CF_RETAIN, CF_BOOLEAN_GET, CF_SHOW_X, CF_STRING_CHARS,
    CF_STRING_CHAR_AT, CF_STRING_CREATE_CHARS, CF_STRING_LOWER,
    CF_DATA_TYPEID_X, CF_DATA_BYTES, CF_PREFS_COPY, CF_PREFS_SET, CF_PREFS_SYNC,
    C_BCOPY_X, C_PSTRCPY, C_CSTRCPY, C_MEMCHR_X, C_TOUPPER_PLAIN, C_ABORT_X,
    DYLD_FUNC_LOOKUP,
    GLI_MISSING, STUB_FALLBACK_OP,
    QD_GET_TIME, QD_DATE_SECONDS, QD_SECONDS_DATE, CF_STRING_BYTES,
    PSTRING_COMPARE,
    RES_OPEN, RES_CLOSE, TEXT_CONTROL, HANDLER_UPP,
    MOD_NEXT,
    CARBON_END,
    C_SELECT, C_PIPE, C_FCNTL,
    C_SOCKETPAIR, C_POLL, C_SEND, C_RECV,
    C_TCGETATTR,
    C_TCSETATTR,
    C_ICONV_OPEN,
    C_ICONV,
    C_ICONV_CLOSE,
    C_GETHOSTNAME,
    C_GETHOSTBYNAME,
    C_FCHMOD,
    C_READ,
    C_WRITE,
    C_UNLINK,
    C_VSNPRINTF,
    C_VSNPRINTF_CHK,
    C_VSWPRINTF,
    C_VASPRINTF, C_ASPRINTF, C_SNPRINTF,
    C_SWPRINTF,
    C_SPRINTF,
    C_PRINTF,
    C_FPRINTF,
    C_SWSCANF,
    C_SSCANF,
    C_MKTIME, C_VPRINTF, C_PUTS, C_LOCALTIME_R, C_LOCALTIME, C_GMTIME_R, C_GMTIME,
    C_ALPHASORT,
    C_SCANDIR,
    CPP_IO_INIT,
    CPP_IO_FINI,
    CPP_BAD_ALLOC_DESTROY,
    CPP_BAD_ALLOC_DELETE,
    CPP_BAD_ALLOC_WHAT, CPP_STRING_DESTROY, CPP_STRING_INIT, TLV_BOOTSTRAP,
    CPP_STR_CAP, CPP_STR_APPEND, CPP_STR_APPEND_N, CPP_STR_COPY, CPP_STR_RESIZE,
    CPP_STR_ASSIGN, CPP_STR_RESERVE, CPP_STR_PUSH, CPP_STR_ASSIGN_N, CPP_STR_SUBSTR,
    CPP_STR_ASSIGN_CSTR, CPP_STR_APPEND_FILL, CPP_STR_ERASE, CPP_STR_FIND, CPP_STR_RFIND,
    CPP_STR_COMPARE_CSTR, CPP_STR_AT,
    CPP_NEXT_PRIME, CPP_STR_COMPARE, OS_BARRIER,
    CPP_STEADY, CPP_SYSTEM, CPP_WAIT, CPP_RECURSIVE, THREAD_EQUAL,
    CPP_EXCHANGE_ADD,
    CPP_SET_NEW_HANDLER,
    CPP_UNCAUGHT,
    CPP_DYNAMIC_CAST,
    THREAD_CREATE,
    THREAD_SUSPENDED, THREAD_RESUME, THREAD_POLICY,
    THREAD_EXIT,
    THREAD_JOIN,
    THREAD_DETACH,
    COND_WAIT,
    COND_TIMEDWAIT,
    WSTRING_INIT, WSTRING_RESIZE, WSTRING_BEGIN, WSTRING_END, WSTRING_SIZE, WSTRING_FINI,
    STRING_INIT,
    STRING_COPY,
    STRING_ASSIGN,
    STRING_APPEND,
    STRING_APPEND_BYTES,
    STRING_APPEND_CHARS,
    STRING_RESERVE,
    STRING_FINI,
    STRING_FREE_REP,
    C_SIGNAL,
    C_RAISE,
    C_SIGACTION,
    C_DUP,
    C_FLOCK,
    C_DLERROR,
    C_LOCALE,
    C_MBSTOWCS,
    C_WCSTOMBS,
    C_WCSLEN,
    C_WCSCMP,
    C_WCSNCMP,
    C_WCSCHR,
    C_WCSSTR,
    C_WCSCOLL,
    C_WCSTOD,
    C_WCSTOL,
    C_WCSTOLL,
    C_WCSCPY,
    C_WCSNCPY,
    C_WCSNCAT,
    C_WCSCAT,
    THREAD_SIGMASK,
    C_SIGPROCMASK,
    C_CLOCK,
    C_SLEEP,
    C_FEOF,
    C_REWIND,
    C_FTELLO,
    C_FSEEKO,
    C_FPUTS,
    C_PATTERN16,
    ATTR_INIT,
    ATTR_DESTROY,
    ATTR_STACK_SIZE,
    ATTR_DETACH,
    THREAD_MACH,
    THREAD_FROM_MACH,
    THREAD_GET_SCHED,
    THREAD_SET_SCHED,
    DISPLAY_ID,
    DISPLAY_ACTIVE,
    DISPLAY_PORT,
    DISPLAY_MAIN,
    DISPLAY_WIDE, DISPLAY_HIGH,
    DISPLAY_MODES, CG_COLORSPACE_RGB, CG_COLORSPACE_RELEASE, CG_BITMAP_CREATE,
    CG_BITMAP_GET_DATA, CG_CONTEXT_CLEAR_RECT, CG_CONTEXT_FLUSH, CG_CONTEXT_RELEASE,
    CG_CTX_SET_ALLOW_AA, CG_CTX_SET_LINE_WIDTH, CG_CTX_SET_RGB_STROKE,
    CG_CTX_SET_SHOULD_AA, CG_CTX_SET_TEXT_MODE,
    CF_STRING_CREATE_WITH_BYTES, CF_CHARSET_PREDEFINED, CF_CHARSET_IS_LONG_MEMBER,
    DISPLAY_ACTIVE_LIST, VM_MAP, VM_UNMAP,
    DISPLAY_TRANSFER,
    DISPLAY_MASK,
    IO_MATCH,
    IO_MASTER, IO_CLASS_NAME, IO_ITERATOR, IO_DICT_SET, MOUNT_INFO,
    IO_SERVICES,
    IO_NEXT,
    IO_RELEASE,
    IO_PARENT,
    IO_PROPERTY,
    IO_SEARCH,
    DATA_PTR,
    DATA_LENGTH,
    DATA_CREATE,
    PASTE_CREATE,
    PASTE_SYNC,
    PASTE_COUNT,
    CGL_QUERY,
    CGL_DESCRIBE,
    CGL_FREE_RENDERER,
    GL_STRING,
    GL_ERROR,
    GL_INTEGERS,
    GESTALT,
    QT_ENTER, QT_OPEN_FILE, QT_MOVIE_DONE,
    BOOTSTRAP_LOOKUP,
    NS_SYMBOL_DEFINED,
    NS_EXEC_PATH,
    MP_NEW_REGION, MP_DEL_REGION, MP_ENTER, MP_LEAVE,
    MP_NEW_SEM, MP_DEL_SEM, MP_SIGNAL, MP_WAIT,
    MP_TASK, MP_EVENT, MP_SET_EVENT, MP_WAIT_EVENT, MP_QUEUE, MP_WAIT_QUEUE,
    MP_UPTIME, MP_DURATION, MP_ADD_DURATION, MP_DELAY,
    TF2_SHADER,
    FONT_CREATE, FONT_NOP, FONT_DRAW, FONT_ABC, FONT_HEIGHT, FONT_ASCENT,
    FONT_MAX, FONT_FLAGS, FONT_UNDERLINE, FONT_NAME, FONT_WEIGHT, FONT_KERN, FONT_VALID,
    OSX_FONT_CREATE, OSX_FONT_ABC, OSX_FONT_KERN,
    FS_PATH_MAKE_REF,
    ATS_ACTIVATE_FILE, ATS_FONT_FIND_NAME, ATS_FONT_FIND_PS, ATS_FONT_HMETRICS,
    ATS_FONT_VMETRICS, ATSU_CREATE_STYLE, ATSU_DISPOSE_STYLE, ATSU_SET_ATTRIBUTES,
    ATSU_CREATE_LAYOUT, ATSU_DISPOSE_LAYOUT, ATSU_SET_TEXT_PTR, ATSU_SET_RUN_STYLE,
    ATSU_SET_CONTROLS, ATSU_SET_TRANSIENT, ATSU_GET_BOUNDS, ATSU_GLYPH_IDEAL,
    ATSU_GLYPH_SCREEN, ATSU_DIRECT_DATA, ATSU_DIRECT_RELEASE, ATSU_DRAW_TEXT,
    CGL_CURRENT,
    CGL_SET_CURRENT,
    CGL_PARAM,
    CGL_SET_PARAM,
    CGL_ENABLE,
    CGL_CHOOSE,
    CGL_FREE_FORMAT,
    CGL_CREATE,
    CGL_DESTROY,
    OBJC_MESSAGE,
    AU_FIND,
    AQ_NEW, AQ_ALLOC, AQ_FREE, AQ_ENQUEUE, AQ_PRIME, AQ_START, AQ_STOP, AQ_PAUSE,
    AQ_PARAM, AQ_ADD, AQ_REMOVE, AQ_GET, AQ_DISPOSE, AQ_POLL,
    AU_OPEN,
    AU_CLOSE,
    AU_SET,
    AU_GET,
    AU_INIT,
    AU_UNINIT,
    AU_START,
    AU_STOP,
    AUDIO_HW_GET,
    AUDIO_DEVICE_GET,
    AUDIO_DEVICE_INFO,
    AUDIO_OBJECT_GET,
    CONVERTER_NEW,
    CONVERTER_FREE,
    CONVERTER_SET,
    STEAM_INIT,
    STEAM_INTERNAL_INIT,
    STEAM_SHUTDOWN,
    STEAM_PIPE,
    STEAM_USER,
    STEAM_RUN,
    STEAM_APPID,
    STEAM_TRY_CATCH,
#define GL_CALL(name, words, ...) HOST_##name,
#include "i386_gl.def"
#undef GL_CALL
    GL_CALL_END,
#ifdef MOM_HOST_SDL2
#define SDL_CALL(name, words) HOST_SDL_##name,
#include "i386_sdl.def"
#undef SDL_CALL
#endif
    CALL_COUNT,
};

static const struct {
    const char *name;
    uint8_t words;
    uint8_t kind;
} calls[CALL_COUNT] = {
#define GL_CALL(name, words, ...) [HOST_##name] = {"_" #name, 1, RET_INT},
#include "i386_gl.def"
#undef GL_CALL
    [GL_CALL_END] = {"", 0, RET_INT},
#ifdef MOM_HOST_SDL2
#define SDL_CALL(name, words) [HOST_SDL_##name] = {"_SDL_" #name, words, RET_INT},
#include "i386_sdl.def"
#undef SDL_CALL
#endif
    [CF_GET_TYPE] = {"_CFGetTypeID", 1, RET_INT},
    [CF_RELEASE] = {"_CFRelease", 1, RET_INT},
    [CF_ARRAY_TYPE] = {"_CFArrayGetTypeID", 0, RET_INT},
    [CF_DICTIONARY_TYPE] = {"_CFDictionaryGetTypeID", 0, RET_INT},
    [CF_STRING_LENGTH] = {"_CFStringGetLength", 1, RET_INT},
    [CF_STRING_GET_CSTR] = {"_CFStringGetCString", 4, RET_INT},
    [CF_STRING_COMPARE] = {"_CFStringCompare", 3, RET_INT},
    [CF_STRING_ENCODING] = {"_CFStringGetSystemEncoding", 0, RET_INT},
    [CF_STRING_MAX_SIZE] = {"_CFStringGetMaximumSizeForEncoding", 2,
                            RET_INT},
    [NS_POINT_IN_RECT] = {"_NSPointInRect", 6, RET_INT},
    [OBJC_SYNC_ENTER] = {"_objc_sync_enter", 1, RET_INT},
    [OBJC_SYNC_EXIT] = {"_objc_sync_exit", 1, RET_INT},
    [CF_STRING_CREATE_WITH_CSTRING] = {"_CFStringCreateWithCString", 3,
                                       RET_INT},
    [CF_ARRAY_GET_COUNT] = {"_CFArrayGetCount", 1, RET_INT},
    [CF_ARRAY_GET_VALUE_AT_INDEX] = {"_CFArrayGetValueAtIndex", 2, RET_INT},
    [CF_DICTIONARY_GET_VALUE] = {"_CFDictionaryGetValue", 2, RET_INT},
    [CF_DICTIONARY_GET_VALUE_IF_PRESENT] = {"_CFDictionaryGetValueIfPresent",
                                            3, RET_INT},
    [CF_NUMBER_GET_VALUE] = {"_CFNumberGetValue", 3, RET_INT},
    [CF_NUMBER_CREATE] = {"_CFNumberCreate", 3, RET_INT},
    [CF_BUNDLE_GET_MAIN_BUNDLE] = {"_CFBundleGetMainBundle", 0, RET_INT},
    [BUNDLE_EXEC_URL] = {"_CFBundleCopyExecutableURL", 1, RET_INT},
    [URL_FS_REP] = {"_CFURLGetFileSystemRepresentation", 4, RET_INT},
    [BUNDLE_URL] = {"_CFBundleCopyBundleURL", 1, RET_INT},
    [BUNDLE_RESOURCE] = {"_CFBundleCopyResourceURL", 4, RET_INT},
    [BUNDLE_KEY] = {"_CFBundleGetValueForInfoDictionaryKey", 2, RET_INT},
    [URL_REF] = {"_CFURLGetFSRef", 2, RET_INT},
    [REF_URL] = {"_CFURLCreateFromFSRef", 2, RET_INT},
    [REF_PATH] = {"_FSRefMakePath", 3, RET_INT},
    [REF_CATALOG] = {"_FSGetCatalogInfo", 6, RET_INT},
    [PB_CATALOG] = {"_PBGetCatInfoSync", 1, RET_INT},
    [REF_FOLDER] = {"_FSFindFolder", 4, RET_INT},
    [CLASSIC_FOLDER] = {"_FindFolder", 5, RET_INT},
    [SPEC_REF] = {"_FSpMakeFSRef", 2, RET_INT},
    [NEW_CLEAR] = {"_NewPtrClear", 1, RET_INT},
    [BUNDLE_FUNCTION] = {"_CFBundleGetFunctionPointerForName", 2, RET_INT},
    [URL_FROM_PATH] = {"_CFURLCreateWithFileSystemPath", 4, RET_INT},
    [URL_PARENT] = {"_CFURLCreateCopyDeletingLastPathComponent", 2, RET_INT},
    [URL_LAST] = {"_CFURLCopyLastPathComponent", 1, RET_INT},
    [URL_STRING] = {"_CFURLGetString", 1, RET_INT},
    [URL_APPEND] = {"_CFURLCreateCopyAppendingPathComponent", 4, RET_INT},
    [URL_FROM_BYTES] = {"_CFURLCreateFromFileSystemRepresentation", 4, RET_INT},
    [URL_COPY_PATH] = {"_CFURLCopyFileSystemPath", 2, RET_INT},
    [CF_UUID_CREATE] = {"_CFUUIDCreate", 1, RET_INT},
    [CF_STRING_FS] = {"_CFStringGetFileSystemRepresentation", 3, RET_INT},
    [CF_BUNDLE_ID] = {"_CFBundleGetIdentifier", 1, RET_INT},
    [CF_STRING_MUTABLE] = {"_CFStringCreateMutable", 2, RET_INT},
    [CF_ARRAY_MUTABLE] = {"_CFArrayCreateMutable", 3, RET_INT},
    [FORK_NAME] = {"_FSGetDataForkName", 1, RET_INT},
    [FORK_OPEN] = {"_FSOpenFork", 5, RET_INT},
    [FORK_CLOSE] = {"_FSCloseFork", 1, RET_INT},
    [FORK_READ] = {"_FSReadFork", 6, RET_INT},
    [FORK_WRITE] = {"_FSWriteFork", 6, RET_INT},
    [FORK_SEEK] = {"_FSSetForkPosition", 4, RET_INT},
    [FORK_TELL] = {"_FSGetForkPosition", 2, RET_INT},
    [FORK_SIZE] = {"_FSGetForkSize", 2, RET_INT},
    [FORK_TRUNCATE] = {"_FSSetForkSize", 4, RET_INT},
    [REF_CREATE] = {"_FSCreateFileUnicode", 6, RET_INT},
    [ITER_OPEN] = {"_FSOpenIterator", 3, RET_INT},
    [ITER_CLOSE] = {"_FSCloseIterator", 1, RET_INT},
    [ITER_BULK] = {"_FSGetCatalogInfoBulk", 6, RET_INT},
    [VOL_INFO] = {"_FSGetVolumeInfo", 6, RET_INT},
    [REF_DELETE] = {"_FSDeleteObject", 1, RET_INT},
    [REF_RENAME] = {"_FSRenameUnicode", 5, RET_INT},
    [CF_CHARSET] = {"_CFCharacterSetGetPredefined", 1, RET_INT},
    [CF_MEMBER] = {"_CFCharacterSetIsCharacterMember", 2, RET_INT},
    [PB_VOLUME] = {"_PBHGetVInfoSync", 1, RET_INT},
    [REF_COMPARE] = {"_FSCompareFSRefs", 2, RET_INT},
    [REF_CHILD] = {"_FSMakeFSRefUnicode", 5, RET_INT},
    [GLU_CHECK] = {"_gluCheckExtension", 2, RET_INT},
    [CF_BUNDLE_GET_INFO_DICTIONARY] = {"_CFBundleGetInfoDictionary", 1,
                                       RET_INT},
    [CF_RUNLOOP_GET_CURRENT] = {"_CFRunLoopGetCurrent", 0, RET_INT},
    [NS_SEARCH_PATH_FOR_DIRECTORIES] = {"_NSSearchPathForDirectoriesInDomains",
                                        3, RET_INT},
    [C_STRLEN] = {"_strlen", 1, RET_INT},
    [C_STRCMP] = {"_strcmp", 2, RET_INT},
    [C_STRNCMP] = {"_strncmp", 3, RET_INT},
    [C_STRCASECMP] = {"_strcasecmp", 2, RET_INT},
    [C_STRNCASECMP] = {"_strncasecmp", 3, RET_INT},
    [C_STRCHR] = {"_strchr", 2, RET_INT},
    [C_STRRCHR] = {"_strrchr", 2, RET_INT},
    [C_STRSTR] = {"_strstr", 2, RET_INT},
    [C_STRSPN] = {"_strspn", 2, RET_INT},
    [C_STRCSPN] = {"_strcspn", 2, RET_INT},
    [C_STRPBRK] = {"_strpbrk", 2, RET_INT},
    [C_STRTOK] = {"_strtok", 2, RET_INT},
    [C_STRTOK_R] = {"_strtok_r", 3, RET_INT},
    [C_STRLCPY] = {"_strlcpy", 3, RET_INT},
    [C_STRLCAT] = {"_strlcat", 3, RET_INT},
    [C_MEMCPY] = {"_memcpy", 3, RET_INT},
    [C_MEMMOVE] = {"_memmove", 3, RET_INT},
    [C_MEMSET] = {"_memset", 3, RET_INT},
    [C_MEMCMP] = {"_memcmp", 3, RET_INT},
    [C_MEMMOVE_CHK] = {"___memmove_chk", 4, RET_INT},
    [C_MEMSET_CHK] = {"___memset_chk", 4, RET_INT},
    [C_ATOI] = {"_atoi", 1, RET_INT},
    [C_STRTOL] = {"_strtol", 3, RET_INT},
    [C_STRTOUL] = {"_strtoul", 3, RET_INT},
    [C_ABS] = {"_abs", 1, RET_INT},
    [C_TOLOWER] = {"___tolower", 1, RET_INT},
    [C_TOUPPER] = {"___toupper", 1, RET_INT},
    [C_MACH_TIMEBASE_INFO] = {"_mach_timebase_info", 1, RET_INT},
    [C_MALLOC] = {"_malloc", 1, RET_INT},
    [C_MALLOC_SIZE] = {"_malloc_size", 1, RET_INT},
    [C_FREE] = {"_free", 1, RET_INT},
    [C_CALLOC] = {"_calloc", 2, RET_INT},
    [C_REALLOC] = {"_realloc", 2, RET_INT},
    [C_STRDUP] = {"_strdup", 1, RET_INT},
    [C_GETENV] = {"_getenv", 1, RET_INT},
    [C_SETENV] = {"_setenv", 3, RET_INT},
    [C_UNSETENV] = {"_unsetenv", 1, RET_INT},
    [C_GETEUID] = {"_geteuid", 0, RET_INT},
    [C_PAGESIZE] = {"_getpagesize", 0, RET_INT},
    [C_VFPRINTF] = {"_vfprintf", 3, RET_INT},
    [C_NANOSLEEP] = {"_nanosleep", 2, RET_INT},
    [C_ERROR] = {"___error", 0, RET_INT},
    [C_GETTIMEOFDAY] = {"_gettimeofday", 2, RET_INT},
    [C_SYSCONF] = {"_sysconf", 1, RET_INT},
    [CF_ABSOLUTE_TIME] = {"_CFAbsoluteTimeGetCurrent", 0, RET_DOUBLE},
    [MACH_ABSOLUTE_TIME] = {"_mach_absolute_time", 0, RET_U64},
    [C_SIN] = {"_sin", 2, RET_DOUBLE},
    [C_COS] = {"_cos", 2, RET_DOUBLE},
    [C_COSH] = {"_cosh", 2, RET_DOUBLE},
    [C_SINH] = {"_sinh", 2, RET_DOUBLE},
    [C_TANH] = {"_tanh", 2, RET_DOUBLE},
    [C_FABS] = {"_fabs", 2, RET_DOUBLE},
    [C_SINF] = {"_sinf", 1, RET_FLOAT},
    [C_COSF] = {"_cosf", 1, RET_FLOAT},
    [C_ATAN] = {"_atan", 2, RET_DOUBLE},
    [C_ATAN2] = {"_atan2", 4, RET_DOUBLE},
    [C_CEIL] = {"_ceil", 2, RET_DOUBLE},
    [C_FLOOR] = {"_floor", 2, RET_DOUBLE},
    [C_LOG] = {"_log", 2, RET_DOUBLE},
    [C_POW] = {"_pow", 4, RET_DOUBLE},
    [C_POWF] = {"_powf", 2, RET_FLOAT},
    [C_ACOS] = {"_acos", 2, RET_DOUBLE},
    [C_ACOSF] = {"_acosf", 1, RET_FLOAT},
    [C_ASIN] = {"_asin", 2, RET_DOUBLE},
    [C_ASINF] = {"_asinf", 1, RET_FLOAT},
    [C_ATANF] = {"_atanf", 1, RET_FLOAT},
    [C_ATAN2F] = {"_atan2f", 2, RET_FLOAT},
    [C_TAN] = {"_tan", 2, RET_DOUBLE},
    [C_TANF] = {"_tanf", 1, RET_FLOAT},
    [C_CEILF] = {"_ceilf", 1, RET_FLOAT},
    [C_FLOORF] = {"_floorf", 1, RET_FLOAT},
    [C_RINT] = {"_rint", 2, RET_DOUBLE},
    [C_LDEXP] = {"_ldexp", 3, RET_DOUBLE},
    [C_EXP] = {"_exp", 2, RET_DOUBLE},
    [C_EXPF] = {"_expf", 1, RET_FLOAT},
    [C_LOGF] = {"_logf", 1, RET_FLOAT},
    [C_FMOD] = {"_fmod", 4, RET_DOUBLE},
    [C_FMODF] = {"_fmodf", 2, RET_FLOAT},
    [C_FMAXF] = {"_fmaxf", 2, RET_FLOAT},
    [C_FMINF] = {"_fminf", 2, RET_FLOAT},
    [C_ROUNDF] = {"_roundf", 1, RET_FLOAT},
    [C_LOG10] = {"_log10", 2, RET_DOUBLE},
    [C_FREXP] = {"_frexp", 3, RET_DOUBLE},
    [C_MODF] = {"_modf", 3, RET_DOUBLE},
    [C_SCALBN] = {"_scalbn", 3, RET_DOUBLE},
    [C_ATOF] = {"_atof", 1, RET_DOUBLE},
    [C_STRTOD] = {"_strtod", 2, RET_DOUBLE},
    [C_STRTOLL] = {"_strtoll", 3, RET_U64},
    [C_STRTOULL] = {"_strtoull", 3, RET_U64},
    [C_DIVDI3] = {"___divdi3", 4, RET_U64},
    [C_MODDI3] = {"___moddi3", 4, RET_U64},
    [C_UDIVDI3] = {"___udivdi3", 4, RET_U64},
    [C_UMODDI3] = {"___umoddi3", 4, RET_U64},
    [C_OSATOMIC_CAS32_BARRIER] = {"_OSAtomicCompareAndSwap32Barrier", 3,
                                  RET_INT},
    [C_SCHED_GET_PRIORITY_MAX] = {"_sched_get_priority_max", 1, RET_INT},
    [C_SCHED_GET_PRIORITY_MIN] = {"_sched_get_priority_min", 1, RET_INT},
    [C_SYSCTL] = {"_sysctl", 6, RET_INT},
    [C_SYSCTLBYNAME] = {"_sysctlbyname", 5, RET_INT},
    [C_MKDIR] = {"_mkdir", 2, RET_INT},
    [C_REMOVE] = {"_remove", 1, RET_INT},
    [C_STAT_LEGACY] = {"_stat", 2, RET_INT},
    [C_LSTAT_LEGACY] = {"_lstat", 2, RET_INT},
    [C_FSTAT_LEGACY] = {"_fstat", 2, RET_INT},
    [C_LSEEK] = {"_lseek", 4, RET_U64},
    [C_FOPEN] = {"_fopen", 2, RET_INT},
    [C_POPEN] = {"_popen", 2, RET_INT},
    [C_FWRITE] = {"_fwrite", 4, RET_INT},
    [C_FREAD] = {"_fread", 4, RET_INT},
    [C_FGETS] = {"_fgets", 3, RET_INT},
    [C_FCLOSE] = {"_fclose", 1, RET_INT},
    [C_FFLUSH] = {"_fflush", 1, RET_INT},
    [C_FERROR] = {"_ferror", 1, RET_INT},
    [C_FSEEK] = {"_fseek", 3, RET_INT},
    [C_FTELL] = {"_ftell", 1, RET_INT},
    [C_MASKRUNE] = {"___maskrune", 2, RET_INT},
    [C_DLOPEN] = {"_dlopen", 2, RET_INT},
    [C_DLSYM] = {"_dlsym", 2, RET_INT},
    [C_DLCLOSE] = {"_dlclose", 1, RET_INT},
    [C_EXIT] = {"__exit", 1, RET_INT},
    [GXX_PERSONALITY] = {"___gxx_personality_v0", 6, RET_INT},
    [CXA_ATEXIT] = {"___cxa_atexit", 3, RET_INT},
    [CXA_GUARD_ACQUIRE] = {"___cxa_guard_acquire", 1, RET_INT},
    [CXA_ALLOC_EXC] = {"___cxa_allocate_exception", 1, RET_INT},
    [CXA_FREE_EXC] = {"___cxa_free_exception", 1, RET_INT},
    [CXA_GUARD_RELEASE] = {"___cxa_guard_release", 1, RET_INT},
    [CXA_GUARD_ABORT] = {"___cxa_guard_abort", 1, RET_INT},
    [LIBCXX_THREAD_STRUCT_CTOR] = {"__ZNSt3__115__thread_structC1Ev", 1, RET_INT},
    [LIBCXX_THREAD_LOCAL_DATA] = {"__ZNSt3__119__thread_local_dataEv", 0, RET_INT},
    [THREAD_SELF] = {"_pthread_self", 0, RET_INT},
    [KEY_CREATE] = {"_pthread_key_create", 2, RET_INT},
    [KEY_DELETE] = {"_pthread_key_delete", 1, RET_INT},
    [KEY_SET] = {"_pthread_setspecific", 2, RET_INT},
    [KEY_GET] = {"_pthread_getspecific", 1, RET_INT},
    [MUTEX_ATTR_INIT] = {"_pthread_mutexattr_init", 1, RET_INT},
    [MUTEX_ATTR_TYPE] = {"_pthread_mutexattr_settype", 2, RET_INT},
    [MUTEX_ATTR_DESTROY] = {"_pthread_mutexattr_destroy", 1, RET_INT},
    [MUTEX_INIT] = {"_pthread_mutex_init", 2, RET_INT},
    [MUTEX_LOCK] = {"_pthread_mutex_lock", 1, RET_CONTEXT},
    [MUTEX_TRY] = {"_pthread_mutex_trylock", 1, RET_INT},
    [MUTEX_UNLOCK] = {"_pthread_mutex_unlock", 1, RET_INT},
    [MUTEX_DESTROY] = {"_pthread_mutex_destroy", 1, RET_INT},
    [C_USLEEP] = {"_usleep", 1, RET_CONTEXT},
    [C_GETPID] = {"_getpid", 0, RET_INT},
    [C_MACH_THREAD_SELF] = {"_mach_thread_self", 0, RET_INT},
    [C_PTHREAD_ATFORK] = {"_pthread_atfork", 3, RET_INT},
    [C_FORK] = {"_fork", 0, RET_INT},
    [C_ATEXIT] = {"_atexit", 1, RET_INT},
    [C_IOCTL] = {"_ioctl", 3, RET_INT},
    [C_TIME] = {"_time", 1, RET_INT},
    [C_RAND] = {"_rand", 0, RET_INT},
    [C_SRAND] = {"_srand", 1, RET_INT},
    [C_FIXUNSDFDI] = {"___fixunsdfdi", 2, RET_U64},
    [C_ATOLL] = {"_atoll", 1, RET_U64},
    [C_ATOMIC_CAS64] = {"_OSAtomicCompareAndSwap64", 5, RET_INT},
    [C_FGETC] = {"_fgetc", 1, RET_INT},
    [C_YIELD] = {"_pthread_yield_np", 0, RET_CONTEXT},
    [C_STRCPY] = {"_strcpy", 2, RET_INT},
    [C_STPCPY] = {"_stpcpy", 2, RET_INT},
    [C_STRCAT_CHK] = {"___strcat_chk", 3, RET_INT},
    [C_ADD32] = {"_OSAtomicAdd32Barrier", 2, RET_INT},
    [C_GETGID] = {"_getgid", 0, RET_INT},
    [C_GETEGID] = {"_getegid", 0, RET_INT},
    [C_FPUTC] = {"_fputc", 2, RET_INT},
    [C_STRNCPY] = {"_strncpy", 3, RET_INT},
    [C_STRCAT] = {"_strcat", 2, RET_INT},
    [C_STRNCAT] = {"_strncat", 3, RET_INT},
    [C_BZERO] = {"_bzero", 2, RET_INT},
    [COND_INIT] = {"_pthread_cond_init", 2, RET_INT},
    [COND_ATTR_INIT] = {"_pthread_condattr_init", 1, RET_INT},
    [COND_ATTR_DESTROY] = {"_pthread_condattr_destroy", 1, RET_INT},
    [COND_DESTROY] = {"_pthread_cond_destroy", 1, RET_INT},
    [COND_SIGNAL] = {"_pthread_cond_signal", 1, RET_INT},
    [COND_BROADCAST] = {"_pthread_cond_broadcast", 1, RET_INT},
    [C_STAT] = {"_stat$INODE64", 2, RET_INT},
    [C_FSTAT] = {"_fstat$INODE64", 2, RET_INT},
    [C_ACCESS] = {"_access", 2, RET_INT},
    [C_CHDIR] = {"_chdir", 1, RET_INT},
    [C_GETCWD] = {"_getcwd", 2, RET_INT},
    [C_OPEN] = {"_open", 3, RET_INT},
    [C_CLOSE] = {"_close", 1, RET_INT},
    [C_INET_ADDR] = {"_inet_addr", 1, RET_INT},
    [C_FINITE] = {"_finite", 2, RET_INT},
    [C_ISNANF] = {"___isnanf", 1, RET_INT},
    [C_ISATTY] = {"_isatty", 1, RET_INT},
    [C_GETRUSAGE] = {"_getrusage", 2, RET_INT},
    [C_GETLOADAVG] = {"_getloadavg", 2, RET_INT},
    [C_GETUID] = {"_getuid", 0, RET_INT},
    [C_SHM_OPEN] = {"_shm_open", 3, RET_INT},
    [C_CHMOD] = {"_chmod", 2, RET_INT},
    [C_OPENDIR] = {"_opendir", 1, RET_INT},
    [C_READDIR] = {"_readdir", 1, RET_INT},
    [C_READDIR_R] = {"_readdir_r", 3, RET_INT},
    [C_CLOSEDIR] = {"_closedir", 1, RET_INT},
    [KEYMGR_DWARF2] = {"___keymgr_dwarf2_register_sections", 0, RET_INT},
    [KEYMGR_GET] = {"__keymgr_get_and_lock_processwide_ptr", 1, RET_INT},
    [KEYMGR_GET2] = {"__keymgr_get_and_lock_processwide_ptr_2", 2, RET_INT},
    [KEYMGR_SET] = {"__keymgr_set_and_unlock_processwide_ptr", 2, RET_INT},
    [RIPEMD_INIT] = {"_RIPEMD160_Init", 1, RET_INT},
    [RIPEMD_UPDATE] = {"_RIPEMD160_Update", 3, RET_INT},
    [RIPEMD_FINAL] = {"_RIPEMD160_Final", 2, RET_INT},
    [RIPEMD_ONE] = {"_RIPEMD160", 3, RET_INT},
    [QD_ADD_PT] = {"_AddPt", 2, RET_INT},
    [QD_SUB_PT] = {"_SubPt", 2, RET_INT},
    [QD_EQUAL_PT] = {"_EqualPt", 2, RET_INT},
    [QD_PT_IN_RECT] = {"_PtInRect", 2, RET_INT},
    [QD_OFFSET_RECT] = {"_OffsetRect", 3, RET_INT},
    [QD_EMPTY_RECT] = {"_EmptyRect", 1, RET_INT},
    [QD_EQUAL_RECT] = {"_EqualRect", 2, RET_INT},
    [QD_SET_RECT] = {"_SetRect", 5, RET_INT},
    [QD_PIN_RECT] = {"_PinRect", 2, RET_INT},
    [QD_BACK_COLOR] = {"_BackColor", 1, RET_INT},
    [QD_FORE_COLOR] = {"_ForeColor", 1, RET_INT},
    [QD_RGB_BACK] = {"_RGBBackColor", 1, RET_INT},
    [QD_RGB_FORE] = {"_RGBForeColor", 1, RET_INT},
    [QD_PEN_NORMAL] = {"_PenNormal", 0, RET_INT},
    [QD_INIT_CURSOR] = {"_InitCursor", 0, RET_INT},
    [QD_HIDE_CURSOR] = {"_HideCursor", 0, RET_INT},
    [QD_SHOW_CURSOR] = {"_ShowCursor", 0, RET_INT},
    [QD_SET_CURSOR] = {"_SetCursor", 1, RET_INT},
    [QD_BEGIN_UPDATE] = {"_BeginUpdate", 1, RET_INT},
    [QD_END_UPDATE] = {"_EndUpdate", 1, RET_INT},
    [QD_FILL_RECT] = {"_FillRect", 2, RET_INT},
    [QD_ERASE_RECT] = {"_EraseRect", 1, RET_INT},
    [QD_PAINT_RECT] = {"_PaintRect", 1, RET_INT},
    [QD_FRAME_RECT] = {"_FrameRect", 1, RET_INT},
    [QD_INVERT_RECT] = {"_InvertRect", 1, RET_INT},
    [QD_CLIP_RECT] = {"_ClipRect", 1, RET_INT},
    [QD_GET_PORT_BOUNDS] = {"_GetPortBounds", 2, RET_INT},
    [QD_SYS_BEEP] = {"_SysBeep", 1, RET_INT},
    [QD_HIDE_MENUBAR] = {"_HideMenuBar", 0, RET_INT},
    [QD_SHOW_MENUBAR] = {"_ShowMenuBar", 0, RET_INT},
    [WIN_CREATE] = {"_CreateNewWindow", 4, RET_INT},
    [WIN_CLASSIC] = {"_NewCWindow", 4, RET_INT},
    [WIN_CREATE_NIB] = {"_CreateWindowFromNib", 3, RET_INT},
    [WIN_DISPOSE] = {"_DisposeWindow", 1, RET_INT},
    [WIN_SHOW] = {"_ShowWindow", 1, RET_INT},
    [WIN_HIDE] = {"_HideWindow", 1, RET_INT},
    [WIN_ACTIVATE] = {"_ActivateWindow", 1, RET_INT},
    [WIN_SELECT] = {"_SelectWindow", 1, RET_INT},
    [WIN_BRING_FRONT] = {"_BringToFront", 1, RET_INT},
    [WIN_FRONT_WINDOW] = {"_FrontWindow", 0, RET_INT},
    [WIN_NEXT] = {"_GetNextWindow", 1, RET_INT},
    [WIN_BOUNDS] = {"_GetWindowBounds", 3, RET_INT},
    [WIN_SET_BOUNDS] = {"_SetWindowBounds", 3, RET_INT},
    [WIN_SET_TITLE] = {"_SetWindowTitleWithCFString", 2, RET_INT},
    [WIN_VISIBLE] = {"_IsWindowVisible", 1, RET_INT},
    [WIN_KIND] = {"_GetWindowKind", 1, RET_INT},
    [WIN_GET_PORT] = {"_GetWindowPort", 1, RET_INT},
    [WIN_FROM_PORT] = {"_GetWindowFromPort", 1, RET_INT},
    [WIN_GET_REFCON] = {"_GetWRefCon", 1, RET_INT},
    [WIN_SET_REFCON] = {"_SetWRefCon", 2, RET_INT},
    [WIN_EVENT_TARGET] = {"_GetWindowEventTarget", 1, RET_INT},
    [PORT_GET] = {"_GetPort", 0, RET_INT},
    [PORT_SET] = {"_SetPort", 1, RET_INT},
    [EVT_RECEIVE] = {"_ReceiveNextEvent", 6, RET_INT},
    [EVT_WAIT_NEXT] = {"_WaitNextEvent", 4, RET_INT},
    [EVT_CLASS] = {"_GetEventClass", 1, RET_INT},
    [EVT_KIND] = {"_GetEventKind", 1, RET_INT},
    [EVT_PARAM] = {"_GetEventParameter", 6, RET_INT},
    [EVT_SET_PARAM] = {"_SetEventParameter", 5, RET_INT},
    [EVT_RELEASE] = {"_ReleaseEvent", 1, RET_INT},
    [EVT_RETAIN] = {"_RetainEvent", 1, RET_INT},
    [EVT_INSTALL] = {"_InstallEventHandler", 6, RET_INT},
    [EVT_ADD_TYPES] = {"_AddEventTypesToHandler", 3, RET_INT},
    [EVT_REMOVE_TYPES] = {"_RemoveEventTypesFromHandler", 3, RET_INT},
    [EVT_CALL_NEXT] = {"_CallNextEventHandler", 2, RET_INT},
    [EVT_SEND] = {"_SendEventToEventTarget", 2, RET_INT},
    [EVT_CONVERT] = {"_ConvertEventRefToEventRecord", 2, RET_INT},
    [EVT_RUN_LOOP] = {"_RunApplicationEventLoop", 0, RET_INT},
    [EVT_QUIT_LOOP] = {"_QuitApplicationEventLoop", 0, RET_INT},
    [EVT_GET_LOOP] = {"_GetCurrentEventLoop", 0, RET_INT},
    [EVT_APP_TARGET] = {"_GetApplicationEventTarget", 0, RET_INT},
    [EVT_IS_CONTEXT] = {"_IsShowContextualMenuEvent", 1, RET_INT},
    [KEY_TICKCOUNT] = {"_TickCount", 0, RET_INT},
    [KEY_GET_MOUSE] = {"_GetMouse", 1, RET_INT},
    [KEY_GLOBAL_MOUSE] = {"_GetGlobalMouse", 1, RET_INT},
    [KEY_GET_KEYS] = {"_GetKeys", 1, RET_INT},
    [KEY_DBL_TIME] = {"_GetDblTime", 0, RET_INT},
    [MENU_COUNT] = {"_CountMenuItems", 1, RET_INT},
    [MENU_ENABLE] = {"_EnableMenuItem", 2, RET_INT},
    [MENU_DISABLE] = {"_DisableMenuItem", 2, RET_INT},
    [MENU_CHECK] = {"_CheckMenuItem", 3, RET_INT},
    [MENU_APPEND] = {"_AppendMenuItemTextWithCFString", 3, RET_INT},
    [MENU_DELETE] = {"_DeleteMenuItems", 3, RET_INT},
    [MENU_GET_HANDLE] = {"_GetMenuHandle", 1, RET_INT},
    [DLG_CREATE_ALERT] = {"_CreateStandardAlert", 5, RET_INT},
    [DLG_RUN_ALERT] = {"_RunStandardAlert", 3, RET_INT},
    [DLG_ALERT_PARAMS] = {"_GetStandardAlertDefaultParams", 3, RET_INT},
    [DLG_NEW] = {"_GetNewDialog", 3, RET_INT},
    [DLG_ITEM] = {"_GetDialogItem", 5, RET_INT},
    [DLG_STOP] = {"_StopAlert", 2, RET_INT},
    [DLG_MODAL] = {"_ModalDialog", 2, RET_INT},
    [DLG_DISPOSE] = {"_DisposeDialog", 1, RET_INT},
    [DLG_GET_WINDOW] = {"_GetDialogWindow", 1, RET_INT},
    [DLG_GET_ITEM_TEXT] = {"_GetDialogItemText", 2, RET_INT},
    [DLG_SET_ITEM_TEXT] = {"_SetDialogItemText", 2, RET_INT},
    [AGL_CHOOSE] = {"_aglChoosePixelFormat", 3, RET_INT},
    [AGL_CREATE] = {"_aglCreateContext", 2, RET_INT},
    [AGL_DESTROY] = {"_aglDestroyContext", 1, RET_INT},
    [AGL_SET_CURRENT] = {"_aglSetCurrentContext", 1, RET_INT},
    [AGL_GET_CURRENT] = {"_aglGetCurrentContext", 0, RET_INT},
    [AGL_SET_DRAWABLE] = {"_aglSetDrawable", 2, RET_INT},
    [AGL_GET_DRAWABLE] = {"_aglGetDrawable", 1, RET_INT},
    [AGL_SWAP] = {"_aglSwapBuffers", 1, RET_INT},
    [AGL_SET_INT] = {"_aglSetInteger", 3, RET_INT},
    [AGL_GET_INT] = {"_aglGetInteger", 3, RET_INT},
    [AGL_ERROR] = {"_aglGetError", 0, RET_INT},
    [AGL_VERSION] = {"_aglGetVersion", 2, RET_INT},
    [AGL_NEXT_RENDERER] = {"_aglNextRendererInfo", 1, RET_INT},
    [SCREEN_FIRST] = {"_DMGetFirstScreenDevice", 1, RET_INT},
    [DM_LIST] = {"_DMNewDisplayModeList", 5, RET_INT},
    [DM_INDEX] = {"_DMGetIndexedDisplayModeFromList", 5, RET_INT},
    [DM_FREE] = {"_DMDisposeList", 1, RET_INT},
    [DM_UPP] = {"_NewDMDisplayModeListIteratorUPP", 1, RET_INT},
    [DM_UPP_FREE] = {"_DisposeDMDisplayModeListIteratorUPP", 1, RET_INT},
    [MODE_BEST] = {"_CGDisplayBestModeForParameters", 5, RET_INT},
    [MODE_RATE] = {"_CGDisplayBestModeForParametersAndRefreshRate", 6, RET_INT},
    [MODE_CURRENT] = {"_CGDisplayCurrentMode", 1, RET_INT},
    [MODE_SET] = {"_CGDisplaySwitchToMode", 2, RET_INT},
    [SOUND_NEW] = {"_SndNewChannel", 4, RET_INT},
    [KEY_TRANSLATE] = {"_KeyTranslate", 3, RET_INT},
    [KEY_MODIFIERS] = {"_GetCurrentEventKeyModifiers", 0, RET_INT},
    [KEY_BUTTON] = {"_Button", 0, RET_INT},
    [MOUSE_WARP] = {"_CGWarpMouseCursorPosition", 2, RET_INT},
    [SOUND_DISPOSE] = {"_SndDisposeChannel", 2, RET_INT},
    [SOUND_STATUS] = {"_SndChannelStatus", 3, RET_INT},
    [SOUND_QUEUE] = {"_SndDoCommand", 3, RET_INT},
    [SOUND_NOW] = {"_SndDoImmediate", 2, RET_INT},
    [SCREEN_NEXT] = {"_DMGetNextScreenDevice", 2, RET_INT},
    [SCREEN_ID] = {"_DMGetDisplayIDByGDevice", 3, RET_INT},
    [SCREEN_DEVICE] = {"_DMGetGDeviceByDisplayID", 3, RET_INT},
    [RENDERER_FREE] = {"_aglDestroyRendererInfo", 1, RET_INT},
    [AGL_QUERY_RENDERER] = {"_aglQueryRendererInfo", 2, RET_INT},
    [AGL_DESCRIBE] = {"_aglDescribeRenderer", 3, RET_INT},
    [AGL_SET_FULLSCREEN] = {"_aglSetFullScreen", 2, RET_INT},
    [AGL_GET_VSCREEN] = {"_aglGetVirtualScreen", 1, RET_INT},
    [AGL_CREATE_PBUFFER] = {"_aglCreatePBuffer", 5, RET_INT},
    [AGL_SET_PBUFFER] = {"_aglSetPBuffer", 4, RET_INT},
    [AGL_DESTROY_PBUFFER] = {"_aglDestroyPBuffer", 1, RET_INT},
    [AGL_TEX_IMAGE] = {"_aglTexImagePBuffer", 6, RET_INT},
    [AGL_UPDATE] = {"_aglUpdateContext", 1, RET_INT},
    [CARBON_CF_RETAIN] = {"_CFRetain", 1, RET_INT},
    [CF_BOOLEAN_GET] = {"_CFBooleanGetValue", 1, RET_INT},
    [CF_SHOW_X] = {"_CFShow", 1, RET_INT},
    [CF_STRING_CHARS] = {"_CFStringGetCharacters", 4, RET_INT},
    [CF_STRING_CHAR_AT] = {"_CFStringGetCharacterAtIndex", 2, RET_INT},
    [CF_STRING_CREATE_CHARS] = {"_CFStringCreateWithCharacters", 3, RET_INT},
    [CF_STRING_LOWER] = {"_CFStringLowercase", 2, RET_INT},
    [CF_DATA_TYPEID_X] = {"_CFDataGetTypeID", 0, RET_INT},
    [CF_DATA_BYTES] = {"_CFDataGetBytes", 4, RET_INT},
    [CF_PREFS_COPY] = {"_CFPreferencesCopyAppValue", 2, RET_INT},
    [CF_PREFS_SET] = {"_CFPreferencesSetAppValue", 3, RET_INT},
    [CF_PREFS_SYNC] = {"_CFPreferencesAppSynchronize", 1, RET_INT},
    [C_BCOPY_X] = {"_bcopy", 3, RET_INT},
    [C_PSTRCPY] = {"_p2cstrcpy", 2, RET_INT},
    [C_CSTRCPY] = {"_c2pstrcpy", 2, RET_INT},
    [C_MEMCHR_X] = {"_memchr", 3, RET_INT},
    [C_TOUPPER_PLAIN] = {"_toupper", 1, RET_INT},
    [C_ABORT_X] = {"_abort", 0, RET_INT},
    [DYLD_FUNC_LOOKUP] = {"_mom_dyld_func_lookup", 2, RET_INT},
    [STUB_FALLBACK_OP] = {"_mom_stub_fallback", 0, RET_INT},
    [GLI_MISSING] = {"_mom_gli_missing", 1, RET_INT},
    [QD_GET_TIME] = {"_GetTime", 1, RET_INT},
    [QD_DATE_SECONDS] = {"_GetDateTime", 1, RET_INT},
    [QD_SECONDS_DATE] = {"_SecondsToDate", 2, RET_INT},
    [CF_STRING_BYTES] = {"_CFStringGetBytes", 6, RET_INT},
    [PSTRING_COMPARE] = {"_IdenticalString", 3, RET_INT},
    [RES_OPEN] = {"_FSOpenResFile", 2, RET_INT},
    [RES_CLOSE] = {"_FSClose", 1, RET_INT},
    [TEXT_CONTROL] = {"_CreateScrollingTextBoxControl", 6, RET_INT},
    [HANDLER_UPP] = {"_NewEventHandlerUPP", 1, RET_INT},
    [MOD_NEXT] = {"_mom_mod_next", 1, RET_INT},
    [C_SELECT] = {"_select$DARWIN_EXTSN", 5, RET_INT},
    [C_PIPE] = {"_pipe", 1, RET_INT},
    [C_FCNTL] = {"_fcntl", 3, RET_INT},
    [C_SOCKETPAIR] = {"_socketpair", 4, RET_INT},
    [C_POLL] = {"_poll", 3, RET_CONTEXT},
    [C_SEND] = {"_send", 4, RET_INT},
    [C_RECV] = {"_recv", 4, RET_INT},
    [C_TCGETATTR] = {"_tcgetattr", 2, RET_INT},
    [C_TCSETATTR] = {"_tcsetattr", 3, RET_INT},
    [C_ICONV_OPEN] = {"_iconv_open", 2, RET_INT},
    [C_ICONV] = {"_iconv", 5, RET_INT},
    [C_ICONV_CLOSE] = {"_iconv_close", 1, RET_INT},
    [C_GETHOSTNAME] = {"_gethostname", 2, RET_INT},
    [C_GETHOSTBYNAME] = {"_gethostbyname", 1, RET_INT},
    [C_FCHMOD] = {"_fchmod", 2, RET_INT},
    [C_READ] = {"_read", 3, RET_INT},
    [C_WRITE] = {"_write", 3, RET_INT},
    [C_UNLINK] = {"_unlink", 1, RET_INT},
    [C_VSNPRINTF] = {"_vsnprintf", 4, RET_INT},
    [C_VSNPRINTF_CHK] = {"___vsnprintf_chk", 6, RET_INT},
    [C_VSWPRINTF] = {"_vswprintf", 4, RET_INT},
    [C_SNPRINTF] = {"_snprintf", 4, RET_INT},
    [C_VASPRINTF] = {"_vasprintf", 3, RET_INT},
    [C_ASPRINTF] = {"_asprintf", 3, RET_INT},
    [C_SWPRINTF] = {"_swprintf", 4, RET_INT},
    [C_SPRINTF] = {"_sprintf", 3, RET_INT},
    [C_PRINTF] = {"_printf", 2, RET_INT},
    [C_FPRINTF] = {"_fprintf", 3, RET_INT},
    [C_SWSCANF] = {"_swscanf", 3, RET_INT},
    [C_SSCANF] = {"_sscanf", 3, RET_INT},
    [C_MKTIME] = {"_mktime", 1, RET_INT},
    [C_VPRINTF] = {"_vprintf", 2, RET_INT},
    [C_PUTS] = {"_puts", 1, RET_INT},
    [C_LOCALTIME_R] = {"_localtime_r", 2, RET_INT},
    [C_LOCALTIME] = {"_localtime", 1, RET_INT},
    [C_GMTIME_R] = {"_gmtime_r", 2, RET_INT},
    [C_GMTIME] = {"_gmtime", 1, RET_INT},
    [C_ALPHASORT] = {"_alphasort$INODE64", 2, RET_INT},
    [C_SCANDIR] = {"_scandir$INODE64", 3, RET_INT},
    [CPP_IO_INIT] = {"__ZNSt8ios_base4InitC1Ev", 1, RET_INT},
    [CPP_IO_FINI] = {"__ZNSt8ios_base4InitD1Ev", 1, RET_INT},
    [CPP_BAD_ALLOC_DESTROY] = {"__ZNSt9bad_allocD1Ev", 1, RET_INT},
    [TLV_BOOTSTRAP] = {"__tlv_bootstrap", 1, RET_INT},
    [CPP_NEXT_PRIME] = {"__ZNSt3__112__next_primeEm", 1, RET_INT},
    [CPP_STR_COMPARE] = {"__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEmmPKcm", 5, RET_INT},
    [OS_BARRIER] = {"_OSMemoryBarrier", 0, RET_INT},
    [CPP_STEADY] = {"__ZNSt3__16chrono12steady_clock3nowEv", 0, RET_U64},
    [CPP_SYSTEM] = {"__ZNSt3__16chrono12system_clock3nowEv", 0, RET_U64},
    [CPP_WAIT] = {"__ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILx1ELx1000000000EEEEEEE", 4, RET_CONTEXT},
    [CPP_RECURSIVE] = {"__ZNSt3__115recursive_mutexC1Ev", 1, RET_INT},
    [THREAD_EQUAL] = {"_pthread_equal", 2, RET_INT},
#define LIBCPP_STR "__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE"
    [CPP_STR_CAP] = {LIBCPP_STR "6__initEPKcmm", 4, RET_INT},
    [CPP_STR_APPEND] = {LIBCPP_STR "6appendEPKc", 2, RET_INT},
    [CPP_STR_APPEND_N] = {LIBCPP_STR "6appendEPKcm", 3, RET_INT},
    [CPP_STR_COPY] = {LIBCPP_STR "C1ERKS5_", 2, RET_INT},
    [CPP_STR_SUBSTR] = {LIBCPP_STR "C1ERKS5_mmRKS4_", 5, RET_INT},
    [CPP_STR_RESIZE] = {LIBCPP_STR "6resizeEmc", 3, RET_INT},
    [CPP_STR_ASSIGN] = {LIBCPP_STR "aSERKS5_", 2, RET_INT},
    [CPP_STR_ASSIGN_N] = {LIBCPP_STR "6assignEPKcm", 3, RET_INT},
    [CPP_STR_ASSIGN_CSTR] = {LIBCPP_STR "6assignEPKc", 2, RET_INT},
    [CPP_STR_APPEND_FILL] = {LIBCPP_STR "6appendEmc", 3, RET_INT},
    [CPP_STR_ERASE] = {LIBCPP_STR "5eraseEmm", 3, RET_INT},
    [CPP_STR_FIND] = {"__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEcm", 3, RET_INT},
    [CPP_STR_RFIND] = {"__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5rfindEcm", 3, RET_INT},
    [CPP_STR_COMPARE_CSTR] = {"__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc", 2, RET_INT},
    [CPP_STR_AT] = {"__ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE2atEm", 2, RET_INT},
    [CPP_STR_RESERVE] = {LIBCPP_STR "7reserveEm", 2, RET_INT},
    [CPP_STR_PUSH] = {LIBCPP_STR "9push_backEc", 2, RET_INT},
#undef LIBCPP_STR
    [CPP_STRING_DESTROY] = {"__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev", 1, RET_INT},
    [CPP_STRING_INIT] = {"__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6__initEPKcm", 3, RET_INT},
    [CPP_BAD_ALLOC_DELETE] = {"__ZNSt9bad_allocD0Ev", 1, RET_INT},
    [CPP_BAD_ALLOC_WHAT] = {"__ZNKSt9bad_alloc4whatEv", 1, RET_INT},
    [CPP_EXCHANGE_ADD] = {"__ZN9__gnu_cxx18__exchange_and_addEPVii", 2, RET_INT},
    [CPP_SET_NEW_HANDLER] = {"__ZSt15set_new_handlerPFvvE", 1, RET_INT},
    [CPP_UNCAUGHT] = {"__ZSt18uncaught_exceptionv", 0, RET_INT},
    [CPP_DYNAMIC_CAST] = {"___dynamic_cast", 4, RET_INT},
    [THREAD_CREATE] = {"_pthread_create", 4, RET_CONTEXT},
    [THREAD_SUSPENDED] = {"_pthread_create_suspended_np", 4, RET_INT},
    [THREAD_RESUME] = {"_thread_resume", 1, RET_CONTEXT},
    [THREAD_POLICY] = {"_thread_policy_set", 4, RET_INT},
    [THREAD_EXIT] = {"_pthread_exit", 1, RET_CONTEXT},
    [THREAD_JOIN] = {"_pthread_join", 2, RET_CONTEXT},
    [THREAD_DETACH] = {"_pthread_detach", 1, RET_INT},
    [COND_WAIT] = {"_pthread_cond_wait", 2, RET_CONTEXT},
    [COND_TIMEDWAIT] = {"_pthread_cond_timedwait", 3, RET_CONTEXT},
    [STRING_INIT] = {"__ZNSsC1EPKcRKSaIcE", 3, RET_INT},
    [WSTRING_INIT] = {"__ZNSbIwSt11char_traitsIwESaIwEEC1Ev", 1, RET_INT},
    [WSTRING_RESIZE] = {"__ZNSbIwSt11char_traitsIwESaIwEE6resizeEm", 2, RET_INT},
    [WSTRING_BEGIN] = {"__ZNSbIwSt11char_traitsIwESaIwEE5beginEv", 1, RET_INT},
    [WSTRING_END] = {"__ZNSbIwSt11char_traitsIwESaIwEE3endEv", 1, RET_INT},
    [WSTRING_SIZE] = {"__ZNKSbIwSt11char_traitsIwESaIwEE4sizeEv", 1, RET_INT},
    [WSTRING_FINI] = {"__ZNSbIwSt11char_traitsIwESaIwEED1Ev", 1, RET_INT},
    [STRING_COPY] = {"__ZNSsC1ERKSs", 2, RET_INT},
    [STRING_ASSIGN] = {"__ZNSs6assignERKSs", 2, RET_INT},
    [STRING_APPEND] = {"__ZNSs6appendERKSs", 2, RET_INT},
    [STRING_APPEND_BYTES] = {"__ZNSs6appendEPKcm", 3, RET_INT},
    [STRING_APPEND_CHARS] = {"__ZNSs6appendEmc", 3, RET_INT},
    [STRING_RESERVE] = {"__ZNSs7reserveEm", 2, RET_INT},
    [STRING_FINI] = {"__ZNSsD2Ev", 1, RET_INT},
    [STRING_FREE_REP] = {"__ZNSs4_Rep10_M_destroyERKSaIcE", 2, RET_INT},
    [C_SIGNAL] = {"_signal", 2, RET_INT},
    [C_RAISE] = {"_raise", 1, RET_INT},
    [C_SIGACTION] = {"_sigaction", 3, RET_INT},
    [C_DUP] = {"_dup", 1, RET_INT},
    [C_FLOCK] = {"_flock", 2, RET_INT},
    [C_DLERROR] = {"_dlerror", 0, RET_INT},
    [C_LOCALE] = {"_setlocale", 2, RET_INT},
    [C_MBSTOWCS] = {"_mbstowcs", 3, RET_INT},
    [C_WCSTOMBS] = {"_wcstombs", 3, RET_INT},
    [C_WCSLEN] = {"_wcslen", 1, RET_INT},
    [C_WCSCMP] = {"_wcscmp", 2, RET_INT},
    [C_WCSNCMP] = {"_wcsncmp", 3, RET_INT},
    [C_WCSCHR] = {"_wcschr", 2, RET_INT},
    [C_WCSSTR] = {"_wcsstr", 2, RET_INT},
    [C_WCSCOLL] = {"_wcscoll", 2, RET_INT},
    [C_WCSTOD] = {"_wcstod", 2, RET_DOUBLE},
    [C_WCSTOL] = {"_wcstol", 3, RET_INT},
    [C_WCSTOLL] = {"_wcstoll", 3, RET_U64},
    [C_WCSCPY] = {"_wcscpy", 2, RET_INT},
    [C_WCSNCPY] = {"_wcsncpy", 3, RET_INT},
    [C_WCSNCAT] = {"_wcsncat", 3, RET_INT},
    [C_WCSCAT] = {"_wcscat", 2, RET_INT},
    [THREAD_SIGMASK] = {"_pthread_sigmask", 3, RET_INT},
    [C_SIGPROCMASK] = {"_sigprocmask", 3, RET_INT},
    [C_CLOCK] = {"_clock", 0, RET_INT},
    [C_SLEEP] = {"_sleep", 1, RET_INT},
    [C_FEOF] = {"_feof", 1, RET_INT},
    [C_REWIND] = {"_rewind", 1, RET_INT},
    [C_FTELLO] = {"_ftello", 1, RET_U64},
    [C_FSEEKO] = {"_fseeko", 4, RET_INT},
    [C_FPUTS] = {"_fputs", 2, RET_INT},
    [C_PATTERN16] = {"_memset_pattern16", 3, RET_INT},
    [ATTR_INIT] = {"_pthread_attr_init", 1, RET_INT},
    [ATTR_DESTROY] = {"_pthread_attr_destroy", 1, RET_INT},
    [ATTR_STACK_SIZE] = {"_pthread_attr_setstacksize", 2, RET_INT},
    [ATTR_DETACH] = {"_pthread_attr_setdetachstate", 2, RET_INT},
    [THREAD_MACH] = {"_pthread_mach_thread_np", 1, RET_INT},
    [THREAD_FROM_MACH] = {"_pthread_from_mach_thread_np", 1, RET_INT},
    [THREAD_GET_SCHED] = {"_pthread_getschedparam", 3, RET_INT},
    [THREAD_SET_SCHED] = {"_pthread_setschedparam", 3, RET_INT},
    [DISPLAY_ID] = {"_CGOpenGLDisplayMaskToDisplayID", 1, RET_INT},
    [DISPLAY_ACTIVE] = {"_CGDisplayIsActive", 1, RET_INT},
    [DISPLAY_PORT] = {"_CGDisplayIOServicePort", 1, RET_INT},
    [DISPLAY_MAIN] = {"_CGMainDisplayID", 0, RET_INT},
    [DISPLAY_WIDE] = {"_CGDisplayPixelsWide", 1, RET_INT},
    [DISPLAY_HIGH] = {"_CGDisplayPixelsHigh", 1, RET_INT},
    [DISPLAY_MODES] = {"_CGDisplayAvailableModes", 1, RET_INT},
    [CG_COLORSPACE_RGB] = {"_CGColorSpaceCreateDeviceRGB", 0, RET_INT},
    [CG_COLORSPACE_RELEASE] = {"_CGColorSpaceRelease", 1, RET_INT},
    [CG_BITMAP_CREATE] = {"_CGBitmapContextCreate", 6, RET_INT},
    [CG_BITMAP_GET_DATA] = {"_CGBitmapContextGetData", 1, RET_INT},
    [CG_CONTEXT_CLEAR_RECT] = {"_CGContextClearRect", 5, RET_INT},
    [CG_CONTEXT_FLUSH] = {"_CGContextFlush", 1, RET_INT},
    [CG_CONTEXT_RELEASE] = {"_CGContextRelease", 1, RET_INT},
    [CG_CTX_SET_ALLOW_AA] = {"_CGContextSetAllowsAntialiasing", 2, RET_INT},
    [CG_CTX_SET_LINE_WIDTH] = {"_CGContextSetLineWidth", 2, RET_INT},
    [CG_CTX_SET_RGB_STROKE] = {"_CGContextSetRGBStrokeColor", 5, RET_INT},
    [CG_CTX_SET_SHOULD_AA] = {"_CGContextSetShouldAntialias", 2, RET_INT},
    [CG_CTX_SET_TEXT_MODE] = {"_CGContextSetTextDrawingMode", 2, RET_INT},
    [CF_STRING_CREATE_WITH_BYTES] = {"_CFStringCreateWithBytes", 5, RET_INT},
    [CF_CHARSET_PREDEFINED] = {"_CFCharacterSetGetPredefined", 1, RET_INT},
    [CF_CHARSET_IS_LONG_MEMBER] = {"_CFCharacterSetIsLongCharacterMember", 2, RET_INT},
    [DISPLAY_ACTIVE_LIST] = {"_CGGetActiveDisplayList", 3, RET_INT},
    [VM_MAP] = {"_mmap", 6, RET_INT},
    [VM_UNMAP] = {"_munmap", 2, RET_INT},
    [DISPLAY_TRANSFER] = {"_CGSetDisplayTransferByTable", 5, RET_INT},
    [DISPLAY_MASK] = {"_CGDisplayIDToOpenGLDisplayMask", 1, RET_INT},
    [IO_MATCH] = {"_IOServiceMatching", 1, RET_INT},
    [IO_MASTER] = {"_IOMasterPort", 2, RET_INT},
    [IO_CLASS_NAME] = {"_IOObjectGetClass", 2, RET_INT},
    [IO_ITERATOR] = {"_IORegistryEntryCreateIterator", 4, RET_INT},
    [IO_DICT_SET] = {"_CFDictionarySetValue", 3, RET_INT},
    [MOUNT_INFO] = {"_getmntinfo", 2, RET_INT},
    [IO_SERVICES] = {"_IOServiceGetMatchingServices", 3, RET_INT},
    [IO_NEXT] = {"_IOIteratorNext", 1, RET_INT},
    [IO_RELEASE] = {"_IOObjectRelease", 1, RET_INT},
    [IO_PARENT] = {"_IORegistryEntryGetParentEntry", 3, RET_INT},
    [IO_PROPERTY] = {"_IORegistryEntryCreateCFProperty", 4, RET_INT},
    [IO_SEARCH] = {"_IORegistryEntrySearchCFProperty", 5, RET_INT},
    [DATA_PTR] = {"_CFDataGetBytePtr", 1, RET_INT},
    [DATA_LENGTH] = {"_CFDataGetLength", 1, RET_INT},
    [DATA_CREATE] = {"_CFDataCreate", 3, RET_INT},
    [PASTE_CREATE] = {"_PasteboardCreate", 2, RET_INT},
    [PASTE_SYNC] = {"_PasteboardSynchronize", 1, RET_INT},
    [PASTE_COUNT] = {"_PasteboardGetItemCount", 2, RET_INT},
    [CGL_QUERY] = {"_CGLQueryRendererInfo", 3, RET_INT},
    [CGL_DESCRIBE] = {"_CGLDescribeRenderer", 4, RET_INT},
    [CGL_FREE_RENDERER] = {"_CGLDestroyRendererInfo", 1, RET_INT},
    [GL_STRING] = {"_glGetString", 1, RET_INT},
    [GL_ERROR] = {"_glGetError", 0, RET_INT},
    [GL_INTEGERS] = {"_glGetIntegerv", 2, RET_INT},
    [GESTALT] = {"_Gestalt", 2, RET_INT},
    [QT_ENTER] = {"_EnterMovies", 0, RET_INT},
    [QT_OPEN_FILE] = {"_OpenMovieFile", 3, RET_INT},
    [QT_MOVIE_DONE] = {"_IsMovieDone", 1, RET_INT},
    [BOOTSTRAP_LOOKUP] = {"_bootstrap_look_up", 3, RET_INT},
    [NS_SYMBOL_DEFINED] = {"_NSIsSymbolNameDefined", 1, RET_INT},
    [NS_EXEC_PATH] = {"__NSGetExecutablePath", 2, RET_INT},
    [MP_NEW_REGION] = {"_MPCreateCriticalRegion", 1, RET_INT},
    [MP_DEL_REGION] = {"_MPDeleteCriticalRegion", 1, RET_INT},
    [MP_ENTER] = {"_MPEnterCriticalRegion", 2, RET_CONTEXT},
    [MP_LEAVE] = {"_MPExitCriticalRegion", 1, RET_INT},
    [MP_NEW_SEM] = {"_MPCreateSemaphore", 3, RET_INT},
    [MP_DEL_SEM] = {"_MPDeleteSemaphore", 1, RET_INT},
    [MP_SIGNAL] = {"_MPSignalSemaphore", 1, RET_INT},
    [MP_WAIT] = {"_MPWaitOnSemaphore", 2, RET_CONTEXT},
    [MP_TASK] = {"_MPCreateTask", 1, RET_CONTEXT},
    [MP_UPTIME] = {"_UpTime", 0, RET_U64},
    [MP_DURATION] = {"_DurationToAbsolute", 1, RET_U64},
    [MP_ADD_DURATION] = {"_AddDurationToAbsolute", 3, RET_U64},
    [MP_DELAY] = {"_MPDelayUntil", 1, RET_CONTEXT},
    [MP_EVENT] = {"_MPCreateEvent", 1, RET_INT},
    [MP_SET_EVENT] = {"_MPSetEvent", 2, RET_CONTEXT},
    [MP_WAIT_EVENT] = {"_MPWaitForEvent", 3, RET_CONTEXT},
    [MP_QUEUE] = {"_MPCreateQueue", 1, RET_INT},
    [MP_WAIT_QUEUE] = {"_MPWaitOnQueue", 5, RET_CONTEXT},
    [TF2_SHADER] = {"_mom_tf2_shader", 3, RET_INT},
    [FONT_CREATE] = {"_mom_source_font", 1, RET_INT},
    [FONT_NOP] = {"", 1, RET_INT},
    [FONT_DRAW] = {"", 5, RET_INT},
    [FONT_ABC] = {"", 6, RET_INT},
    [FONT_HEIGHT] = {"", 1, RET_INT},
    [FONT_ASCENT] = {"", 1, RET_INT},
    [FONT_MAX] = {"", 1, RET_INT},
    [FONT_FLAGS] = {"", 1, RET_INT},
    [FONT_UNDERLINE] = {"", 1, RET_INT},
    [FONT_NAME] = {"", 1, RET_INT},
    [FONT_WEIGHT] = {"", 1, RET_INT},
    [FONT_KERN] = {"", 1, RET_INT},
    [FONT_VALID] = {"", 1, RET_INT},
    [OSX_FONT_CREATE] = {"_mom_osx_font", 1, RET_INT},
    [OSX_FONT_ABC] = {"", 5, RET_INT},
    [OSX_FONT_KERN] = {"_mom_osx_font_kern", 6, RET_INT},
    [FS_PATH_MAKE_REF] = {"_FSPathMakeRef", 3, RET_INT},
    [ATS_ACTIVATE_FILE] = {"_ATSFontActivateFromFileReference", 6, RET_INT},
    [ATS_FONT_FIND_NAME] = {"_ATSFontFindFromName", 2, RET_INT},
    [ATS_FONT_FIND_PS] = {"_ATSFontFindFromPostScriptName", 2, RET_INT},
    [ATS_FONT_HMETRICS] = {"_ATSFontGetHorizontalMetrics", 3, RET_INT},
    [ATS_FONT_VMETRICS] = {"_ATSFontGetVerticalMetrics", 3, RET_INT},
    [ATSU_CREATE_STYLE] = {"_ATSUCreateStyle", 1, RET_INT},
    [ATSU_DISPOSE_STYLE] = {"_ATSUDisposeStyle", 1, RET_INT},
    [ATSU_SET_ATTRIBUTES] = {"_ATSUSetAttributes", 5, RET_INT},
    [ATSU_CREATE_LAYOUT] = {"_ATSUCreateTextLayout", 1, RET_INT},
    [ATSU_DISPOSE_LAYOUT] = {"_ATSUDisposeTextLayout", 1, RET_INT},
    [ATSU_SET_TEXT_PTR] = {"_ATSUSetTextPointerLocation", 5, RET_INT},
    [ATSU_SET_RUN_STYLE] = {"_ATSUSetRunStyle", 4, RET_INT},
    [ATSU_SET_CONTROLS] = {"_ATSUSetLayoutControls", 5, RET_INT},
    [ATSU_SET_TRANSIENT] = {"_ATSUSetTransientFontMatching", 2, RET_INT},
    [ATSU_GET_BOUNDS] = {"_ATSUGetUnjustifiedBounds", 2, RET_INT},
    [ATSU_GLYPH_IDEAL] = {"_ATSUGlyphGetIdealMetrics", 4, RET_INT},
    [ATSU_GLYPH_SCREEN] = {"_ATSUGlyphGetScreenMetrics", 4, RET_INT},
    [ATSU_DIRECT_DATA] = {"_ATSUDirectGetLayoutDataArrayPtrFromTextLayout", 3, RET_INT},
    [ATSU_DIRECT_RELEASE] = {"_ATSUDirectReleaseLayoutDataArrayPtr", 2, RET_INT},
    [ATSU_DRAW_TEXT] = {"_ATSUDrawText", 5, RET_INT},
    [CGL_CURRENT] = {"_CGLGetCurrentContext", 0, RET_INT},
    [CGL_SET_CURRENT] = {"_CGLSetCurrentContext", 1, RET_INT},
    [CGL_PARAM] = {"_CGLGetParameter", 3, RET_INT},
    [CGL_SET_PARAM] = {"_CGLSetParameter", 3, RET_INT},
    [CGL_ENABLE] = {"_CGLEnable", 2, RET_INT},
    [CGL_CHOOSE] = {"_CGLChoosePixelFormat", 3, RET_INT},
    [CGL_FREE_FORMAT] = {"_CGLDestroyPixelFormat", 1, RET_INT},
    [CGL_CREATE] = {"_CGLCreateContext", 3, RET_INT},
    [CGL_DESTROY] = {"_CGLDestroyContext", 1, RET_INT},
    [OBJC_MESSAGE] = {"_objc_msgSend", 4, RET_INT},
    [AU_FIND] = {"_FindNextComponent", 2, RET_INT},
    [AQ_NEW] = {"_AudioQueueNewOutput", 1, RET_INT},
    [AQ_ALLOC] = {"_AudioQueueAllocateBuffer", 3, RET_INT},
    [AQ_FREE] = {"_AudioQueueFreeBuffer", 2, RET_INT},
    [AQ_ENQUEUE] = {"_AudioQueueEnqueueBuffer", 4, RET_INT},
    [AQ_PRIME] = {"_AudioQueuePrime", 3, RET_INT},
    [AQ_START] = {"_AudioQueueStart", 2, RET_INT},
    [AQ_STOP] = {"_AudioQueueStop", 2, RET_INT},
    [AQ_PAUSE] = {"_AudioQueuePause", 1, RET_INT},
    [AQ_PARAM] = {"_AudioQueueSetParameter", 3, RET_INT},
    [AQ_ADD] = {"_AudioQueueAddPropertyListener", 4, RET_INT},
    [AQ_REMOVE] = {"_AudioQueueRemovePropertyListener", 4, RET_INT},
    [AQ_GET] = {"_AudioQueueGetProperty", 4, RET_INT},
    [AQ_DISPOSE] = {"_AudioQueueDispose", 2, RET_INT},
    [AQ_POLL] = {"", 1, RET_INT},
    [AU_OPEN] = {"_OpenAComponent", 2, RET_INT},
    [AU_CLOSE] = {"_CloseComponent", 1, RET_INT},
    [AU_SET] = {"_AudioUnitSetProperty", 6, RET_INT},
    [AU_GET] = {"_AudioUnitGetProperty", 6, RET_INT},
    [AU_INIT] = {"_AudioUnitInitialize", 1, RET_INT},
    [AU_UNINIT] = {"_AudioUnitUninitialize", 1, RET_INT},
    [AU_START] = {"_AudioOutputUnitStart", 1, RET_INT},
    [AU_STOP] = {"_AudioOutputUnitStop", 1, RET_INT},
    [AUDIO_HW_GET] = {"_AudioHardwareGetProperty", 3, RET_INT},
    [AUDIO_DEVICE_GET] = {"_AudioDeviceGetProperty", 6, RET_INT},
    [AUDIO_DEVICE_INFO] = {"_AudioDeviceGetPropertyInfo", 6, RET_INT},
    [AUDIO_OBJECT_GET] = {"_AudioObjectGetPropertyData", 6, RET_INT},
    [CONVERTER_NEW] = {"_AudioConverterNew", 3, RET_INT},
    [CONVERTER_FREE] = {"_AudioConverterDispose", 1, RET_INT},
    [CONVERTER_SET] = {"_AudioConverterSetProperty", 4, RET_INT},
    [STEAM_INIT] = {"_SteamAPI_InitSafe", 0, RET_INT},
    [STEAM_INTERNAL_INIT] = {"_SteamInternal_SteamAPI_Init", 2, RET_INT},
    [STEAM_SHUTDOWN] = {"_SteamAPI_Shutdown", 0, RET_INT},
    [STEAM_PIPE] = {"_SteamAPI_GetHSteamPipe", 0, RET_INT},
    [STEAM_USER] = {"_SteamAPI_GetHSteamUser", 0, RET_INT},
    [STEAM_RUN] = {"_SteamAPI_RunCallbacks", 0, RET_INT},
    [STEAM_APPID] = {"_SteamAPI_SetBreakpadAppID", 1, RET_INT},
    [STEAM_TRY_CATCH] = {"_SteamAPI_SetTryCatchCallbacks", 1, RET_INT},
};
_Static_assert(MOM_I386_FRAMEWORK_FIRST_OP + CALL_COUNT <= MOM_FEX_HOST_OP_COUNT,
               "framework traps exceed host operation range");

#define OBJECT_GLOBAL(name) {"_" #name, &name}
/* Legacy guests import NSStringPboardType as well as its modern replacement. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static const struct {
    const char *name;
    const void *host_slot; /* Storage for a constant CF/Objective-C reference. */
} globals[] = {
    OBJECT_GLOBAL(kCFAllocatorDefault),
    OBJECT_GLOBAL(kCFAllocatorSystemDefault),
    OBJECT_GLOBAL(kCFAllocatorMalloc),
    OBJECT_GLOBAL(kCFBundleIdentifierKey),
    OBJECT_GLOBAL(kCTFontAttributeName),
    OBJECT_GLOBAL(kCTFontSlantTrait),
    OBJECT_GLOBAL(kCTFontWeightTrait),
    OBJECT_GLOBAL(kCTForegroundColorAttributeName),
    OBJECT_GLOBAL(kCTUnderlineStyleAttributeName),
    OBJECT_GLOBAL(kCVPixelBufferHeightKey),
    OBJECT_GLOBAL(kCVPixelBufferWidthKey),
    OBJECT_GLOBAL(kCVPixelBufferOpenGLCompatibilityKey),
    OBJECT_GLOBAL(kUTTypeBMP),
    OBJECT_GLOBAL(kUTTypeGIF),
    OBJECT_GLOBAL(kUTTypeICO),
    OBJECT_GLOBAL(kUTTypeJPEG),
    OBJECT_GLOBAL(kUTTypePNG),
    OBJECT_GLOBAL(kUTTypeTIFF),
    OBJECT_GLOBAL(NSApplicationDidFinishLaunchingNotification),
    OBJECT_GLOBAL(NSConnectionDidDieNotification),
    OBJECT_GLOBAL(NSControlTextDidChangeNotification),
    OBJECT_GLOBAL(NSEventTrackingRunLoopMode),
    OBJECT_GLOBAL(NSFileHandleNotificationDataItem),
    OBJECT_GLOBAL(NSFileHandleReadToEndOfFileCompletionNotification),
    OBJECT_GLOBAL(NSFileSize),
    OBJECT_GLOBAL(NSFileType),
    OBJECT_GLOBAL(NSFileTypeDirectory),
    OBJECT_GLOBAL(NSLocalizedDescriptionKey),
    OBJECT_GLOBAL(NSLocalizedFailureReasonErrorKey),
    OBJECT_GLOBAL(NSModalPanelRunLoopMode),
    OBJECT_GLOBAL(NSTaskDidTerminateNotification),
    OBJECT_GLOBAL(NSWorkspaceRecycleOperation),
    OBJECT_GLOBAL(NSApplicationDidChangeScreenParametersNotification),
    OBJECT_GLOBAL(NSApplicationDidResignActiveNotification),
    OBJECT_GLOBAL(NSFileExtensionHidden),
    OBJECT_GLOBAL(NSFontAttributeName),
    OBJECT_GLOBAL(NSForegroundColorAttributeName),
    OBJECT_GLOBAL(NSSplitViewDidResizeSubviewsNotification),
    OBJECT_GLOBAL(NSSplitViewWillResizeSubviewsNotification),
    OBJECT_GLOBAL(NSToolbarFlexibleSpaceItemIdentifier),
    OBJECT_GLOBAL(NSViewAnimationEffectKey),
    OBJECT_GLOBAL(NSViewAnimationEndFrameKey),
    OBJECT_GLOBAL(NSViewAnimationFadeInEffect),
    OBJECT_GLOBAL(NSViewAnimationFadeOutEffect),
    OBJECT_GLOBAL(NSViewAnimationStartFrameKey),
    OBJECT_GLOBAL(NSViewAnimationTargetKey),
    OBJECT_GLOBAL(NSWorkspaceWillSleepNotification),
    {"_kCFAllocatorNull", NULL},
    OBJECT_GLOBAL(kCFPreferencesCurrentApplication),
    OBJECT_GLOBAL(kCFPreferencesAnyApplication),
    OBJECT_GLOBAL(kCFPreferencesAnyHost),
    OBJECT_GLOBAL(kCFPreferencesCurrentUser),
    OBJECT_GLOBAL(kCFBundleNameKey),
    OBJECT_GLOBAL(kCFBundleVersionKey),
    OBJECT_GLOBAL(kCGColorSpaceGenericRGB),
    OBJECT_GLOBAL(kCGImageSourceShouldAllowFloat),
    OBJECT_GLOBAL(kCGImageSourceTypeIdentifierHint),
    OBJECT_GLOBAL(NSApplicationWillTerminateNotification),
    OBJECT_GLOBAL(NSApplicationDidHideNotification),
    OBJECT_GLOBAL(NSApplicationDidUnhideNotification),
    OBJECT_GLOBAL(NSAppleScriptErrorMessage),
    OBJECT_GLOBAL(NSControlTintDidChangeNotification),
    OBJECT_GLOBAL(NSDeviceIsScreen),
    OBJECT_GLOBAL(NSDragPboard),
    OBJECT_GLOBAL(NSFilenamesPboardType),
    OBJECT_GLOBAL(NSFilesPromisePboardType),
    OBJECT_GLOBAL(NSHTMLPboardType),
    OBJECT_GLOBAL(NSSystemColorsDidChangeNotification),
    OBJECT_GLOBAL(NSTIFFPboardType),
    OBJECT_GLOBAL(NSUnderlineStyleAttributeName),
    OBJECT_GLOBAL(NSURLPboardType),
    OBJECT_GLOBAL(NSWindowDidBecomeMainNotification),
    OBJECT_GLOBAL(NSWindowDidResignMainNotification),
    OBJECT_GLOBAL(NSWindowWillCloseNotification),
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
    OBJECT_GLOBAL(kTISPropertyUnicodeKeyLayoutData),
    OBJECT_GLOBAL(kCFProxyAutoConfigurationURLKey),
    OBJECT_GLOBAL(kCFProxyHostNameKey),
    OBJECT_GLOBAL(kCFProxyPasswordKey),
    OBJECT_GLOBAL(kCFProxyPortNumberKey),
    OBJECT_GLOBAL(kCFProxyTypeAutoConfigurationURL),
    OBJECT_GLOBAL(kCFProxyTypeHTTP),
    OBJECT_GLOBAL(kCFProxyTypeKey),
    OBJECT_GLOBAL(kCFProxyTypeNone),
    OBJECT_GLOBAL(kCFProxyUsernameKey),
    OBJECT_GLOBAL(NSApp),
    {"_bootstrap_port", NULL},
    {"_mach_task_self_", NULL},
    {"_kIOMasterPortDefault", NULL},
    {"___stack_chk_guard", NULL},
    {"__ZSt7nothrow", NULL},
    {"___stdinp", NULL},
    {"___stdoutp", NULL},
    {"___stderrp", NULL},
    {"_NSZeroPoint", NULL}, /* Two zero CGFloat values (float in i386). */
};
#pragma clang diagnostic pop
#undef OBJECT_GLOBAL

enum { GLOBAL_COUNT = sizeof(globals) / sizeof(globals[0]) };
static uint32_t thunk_offsets[CALL_COUNT];
static uint32_t gli_offsets[CALL_COUNT];
static void *steam_library;
static void *steam_functions[STEAM_TRY_CATCH - STEAM_INIT + 1];

int mom_i386_steam_import(const char *name) {
    for (unsigned i = STEAM_INIT; i <= STEAM_TRY_CATCH; i++)
        if (!strcmp(name, calls[i].name)) return steam_functions[i - STEAM_INIT] != NULL;
    return 0;
}

int mom_i386_steam_load(const char *directory) {
    /* Only the CLI-selected game's Valve-signed SDK may run natively.
     * No guest dlopen path or symbol is passed on to the host loader. */
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/bin/libsteam_api.dylib", directory);
    if (n <= 0 || n >= (int)sizeof(path)) return 0;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, n, false);
    if (!url) return 0;
    SecStaticCodeRef code = NULL;
    SecRequirementRef requirement = NULL;
    OSStatus status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
    CFRelease(url);
    if (!status)
        status = SecRequirementCreateWithString(
            CFSTR("anchor apple generic and certificate leaf[subject.OU] = \"MXGJJ98X76\" "
                  "and identifier \"com.valvesoftware.steam\""),
            kSecCSDefaultFlags, &requirement);
    if (!status) status = SecStaticCodeCheckValidity(code, kSecCSDefaultFlags, requirement);
    if (code) CFRelease(code);
    if (requirement) CFRelease(requirement);
    if (status) return 0;
    steam_library = dlopen(path, RTLD_LOCAL | RTLD_NOW | RTLD_FIRST);
    if (!steam_library) return 0;
    for (unsigned i = STEAM_INIT; i <= STEAM_TRY_CATCH; i++)
        steam_functions[i - STEAM_INIT] = dlsym(steam_library, calls[i].name + 1);
    return steam_functions[0] != NULL;
}
_Static_assert(GLOBAL_OFFSET + 4 * GLOBAL_COUNT <= RUNE_OFFSET,
               "framework globals overlap handles");
_Static_assert(HANDLE_OFFSET + 4 * HANDLE_COUNT <= MOM_I386_LAZY_OFFSET,
               "framework handles exceed the stub page");

enum handle_kind {
    HANDLE_FREE = 0,
    HANDLE_CF,
    HANDLE_FILE,
    HANDLE_DIR,
    HANDLE_ICONV,
    HANDLE_WINDOW,
    HANDLE_CURSOR,
    HANDLE_RW,
    HANDLE_SURFACE,
    HANDLE_GL,
    HANDLE_PAD, HANDLE_JOY, HANDLE_HAPTIC,
    HANDLE_RENDERER,
    HANDLE_CONTEXT,
    HANDLE_FORMAT,
    HANDLE_OBJC,
    HANDLE_COMPONENT,
    HANDLE_UNIT,
    HANDLE_CONVERTER,
};

typedef struct bridge_handle {
    uint8_t kind;
    void *object;
} bridge_handle_t;

/* Handles own one CFRetain or open FILE each. Main-process creation resets
 * the table, so a token is valid only while the guest and slot are live. */
static bridge_handle_t handles[HANDLE_COUNT];
static uint32_t cf_extra_refs[HANDLE_COUNT];
static uint64_t heap_used;
static uint64_t heap2_used;
static int heap2_mapped;
/* Larger buffers (notably shader text) use page-sized classes. */
enum { SMALL_HEAP_LIMIT = 65536, LARGE_HEAP_ALIGN = 4096 };
enum { HEAP_BIN_COUNT = 4097 + MOM_I386_BRIDGE_HEAP_SIZE / LARGE_HEAP_ALIGN };
static uint32_t heap_bins[HEAP_BIN_COUNT];
static uint64_t heap_bin_used[(HEAP_BIN_COUNT + 63) / 64];
static size_t heap_bin_end;
static locale_t guest_locale;
static unsigned int random_seed;
static uint32_t io_users, new_handler;
static uint32_t dispositions[NSIG][3];
/* Cooperative guest threads share one FEX CPU. Only guest addresses cross
 * the trap; the scheduler switches stacks at cdecl call boundaries. */
enum { THREAD_LIMIT = 16, THREAD_STACK = 512 * 1024 };
enum thread_state { UNUSED, SUSPENDED, READY, WAIT_COND, WAIT_LOCK, WAIT_JOIN, WAIT_MP, WAIT_DELAY, FINISHED };
typedef struct {
    enum thread_state state;
    uint32_t stack, sp, condition, mutex, join, result, result_ptr;
    uint32_t stack_size, policy, priority;
    uint32_t completion_queue;
    uint32_t signal_mask;
    uint32_t dlerror;
    uint32_t strtok_next;
    uint32_t hostent_buffer;
    struct { uint32_t key, address; } tlv[32];
    int detached;
    uint64_t deadline;
} guest_thread_t;
static guest_thread_t threads[THREAD_LIMIT];
static unsigned current_thread;
static uint32_t thread_token(unsigned id) {
    return MOM_I386_BRIDGE_HEAP_BASE + 128 + id * 4;
}
static struct {
    int used;
    uint32_t value[THREAD_LIMIT];
} thread_keys[512];

static CFTypeRef host_constant(size_t index) {
    CFTypeRef object = NULL;
    if (globals[index].host_slot)
        memcpy(&object, globals[index].host_slot, sizeof(object));
    return object;
}

static uint64_t stub_base(const mom_process_t *process) {
    uint64_t window = mom_process_window_base(process);
    uint64_t stub = mom_process_return_stub(process);
    return window && stub > window ? stub - window : 0;
}

static uint32_t directory_entries[HANDLE_COUNT];
static CFTypeRef borrowed_objects[1024];
static uint32_t borrowed_base;
static size_t borrowed_count;
#ifdef MOM_HOST_SDL2
static void sdl_clear_input(uint32_t flags);
#endif

static void reset_handles(void) {
    for (size_t i = 0; i < borrowed_count; ++i) CFRelease(borrowed_objects[i]);
    borrowed_count = borrowed_base = 0;
#ifdef MOM_HOST_SDL2
    sdl_clear_input(SDL_INIT_EVERYTHING);
    for (size_t i = 0; i < HANDLE_COUNT; i++)
        if (handles[i].kind == HANDLE_GL) SDL_GL_DeleteContext(handles[i].object);
#endif
    for (size_t i = 0; i < HANDLE_COUNT; i++) {
        if (handles[i].kind == HANDLE_CF)
            CFRelease((CFTypeRef)handles[i].object);
        else if (handles[i].kind == HANDLE_FILE)
            fclose((FILE *)handles[i].object);
        else if (handles[i].kind == HANDLE_DIR)
            closedir(handles[i].object);
        else if (handles[i].kind == HANDLE_ICONV)
            iconv_close(handles[i].object);
        else if (handles[i].kind == HANDLE_RENDERER)
            CGLDestroyRendererInfo(handles[i].object);
        else if (handles[i].kind == HANDLE_CONTEXT)
            CGLReleaseContext(handles[i].object);
        else if (handles[i].kind == HANDLE_FORMAT)
            CGLReleasePixelFormat(handles[i].object);
        else if (handles[i].kind == HANDLE_OBJC)
            [(id)handles[i].object release];
        else if (handles[i].kind == HANDLE_UNIT)
            AudioComponentInstanceDispose(handles[i].object);
        else if (handles[i].kind == HANDLE_CONVERTER)
            AudioConverterDispose(handles[i].object);
#ifdef MOM_HOST_SDL2
        else if (handles[i].kind == HANDLE_WINDOW)
            SDL_DestroyWindow(handles[i].object);
        else if (handles[i].kind == HANDLE_CURSOR)
            SDL_FreeCursor(handles[i].object);
        else if (handles[i].kind == HANDLE_RW)
            SDL_RWclose((SDL_RWops *)handles[i].object);
        else if (handles[i].kind == HANDLE_SURFACE)
            SDL_FreeSurface(handles[i].object);
#endif
        handles[i].kind = HANDLE_FREE;
        handles[i].object = NULL;
    }
}

static uint64_t handle_token(const mom_process_t *process, size_t index) {
    return stub_base(process) + HANDLE_OFFSET + 4 * index;
}

static size_t free_handle_slot(void) {
    for (size_t i = 0; i < HANDLE_COUNT; i++)
        if (handles[i].kind == HANDLE_FREE) return i;
    return HANDLE_COUNT;
}

static uint64_t wrap_object(const mom_process_t *process, CFTypeRef object,
                            int retain) {
    if (!object) return 0;
    size_t slot = free_handle_slot();
    if (slot == HANDLE_COUNT) return 0;
    if (retain) CFRetain(object);
    handles[slot].kind = HANDLE_CF;
    cf_extra_refs[slot] = 0;
    handles[slot].object = (void *)object;
    return handle_token(process, slot);
}

static uint64_t wrap_file(const mom_process_t *process, FILE *file) {
    if (!file) return 0;
    size_t slot = free_handle_slot();
    if (slot == HANDLE_COUNT) return 0;
    handles[slot].kind = HANDLE_FILE;
    handles[slot].object = file;
    return handle_token(process, slot);
}

static int find_handle(const mom_process_t *process, uint64_t token,
                       size_t *index) {
    uint64_t base = stub_base(process);
    if (!base) return 0;
    uint64_t start = base + HANDLE_OFFSET;
    uint64_t end = start + 4 * HANDLE_COUNT;
    if (token < start || token >= end || (token - start) % 4 != 0) return 0;
    size_t slot = (size_t)((token - start) / 4);
    if (handles[slot].kind == HANDLE_FREE) return 0;
    *index = slot;
    return 1;
}

static FILE *guest_file(const mom_process_t *process, uint64_t token) {
    uint64_t globals_base = stub_base(process) + GLOBAL_OFFSET;
    if (token == globals_base + 4 * (GLOBAL_COUNT - 4)) return stdin;
    if (token == globals_base + 4 * (GLOBAL_COUNT - 3)) return stdout;
    if (token == globals_base + 4 * (GLOBAL_COUNT - 2)) return stderr;
    size_t index = 0;
    if (!find_handle(process, token, &index) ||
        handles[index].kind != HANDLE_FILE)
        return NULL;
    return (FILE *)handles[index].object;
}

/* Called at shaderapidx9+0x42c37. All guest calls remain on the guest CPU.
 * Keep the lookup in ebx, old static index in esi and variant id in edi. */
static const uint8_t shader_wrapper[] = {
    0x55,0x89,0xe5,0x53,0x56,0x57,0x83,0xec,0x1c, /* aligned outgoing args */
    0x8b,0x5d,0x0c,0x8b,0x73,4,                  /* lookup, original index */
    0x8b,0x45,8,0x83,0xc0,0x64,0x89,0x04,0x24,   /* manager + symbols */
    0x89,0x5c,0x24,4,0x8b,0x45,4,
    0x05,0xd4,0xfd,0,0,0xff,0xd0,                /* symbol String at 0x52a10 */
    0x89,0xc1,0x31,0xd2,0xb8,0,0,0,0,0xcd,0x80, /* prepare */
    0x89,0xc7,0x8b,0x45,8,0x89,0x04,0x24,
    0x8b,0x45,0x10,0x89,0x44,0x24,8,
    0x8b,0x45,0x14,0x89,0x44,0x24,12,
    0x8b,0x45,4,0x2d,0x0c,0x18,0,0,0xff,0xd0,  /* LoadAndCreateShaders */
    0x85,0xff,0x74,0x19,0x89,0x44,0x24,16,
    0x89,0xf1,0x89,0xfa,0xb8,0,0,0,0,0xcd,0x80, /* finish */
    0x31,0xff,0x85,0xc0,0x75,0xdd,              /* retry legacy layout */
    0x8b,0x44,0x24,16,
    0x83,0xc4,0x1c,0x5f,0x5e,0x5b,0xc9,0xc3
};

static size_t thunk_size(size_t index) {
    if (index == TF2_SHADER) return sizeof(shader_wrapper);
    size_t extra = calls[index].kind == RET_INT ? 0 : RETURN_FIXUP_BYTES;
    if (calls[index].kind == RET_CONTEXT) extra = 7;
    if (index == C_DLCLOSE) extra = 18;
    if (index == EVT_RUN_LOOP) extra = 17;
    if (index == EVT_SEND) extra = 20;
    if (index == DM_INDEX) extra = 20;
#ifdef MOM_HOST_SDL2
    if (index == HOST_SDL_JoystickGetDeviceGUID) extra = 2;
    if (index == HOST_SDL_PollEvent || index == HOST_SDL_WaitEventTimeout) extra = 21;
#endif
    if (index == MACH_ABSOLUTE_TIME || index == EVT_RECEIVE) extra += 5;
    return THUNK_BASE_BYTES + 4u * calls[index].words + extra;
}

static void emit_return_fixup(uint8_t **code, uint8_t kind) {
    if (kind == RET_INT) return;
    if (kind == RET_CONTEXT) {
        *(*code)++ = 0x89; /* mov esp,eax; pop eax */
        *(*code)++ = 0xc4;
        *(*code)++ = 0x58;
        return;
    }
    uint32_t address = (uint32_t)(MOM_I386_BRIDGE_HEAP_BASE + SCRATCH_OFFSET);
    if (kind == RET_U64) {
        address += 4; /* high half of the 64-bit result */
        *(*code)++ = 0x8b; /* mov edx, [address] */
        *(*code)++ = 0x15;
    } else {
        *(*code)++ = kind == RET_FLOAT ? 0xd9 : 0xdd; /* flds/fldl */
        *(*code)++ = 0x05; /* absolute [disp32] */
    }
    memcpy(*code, &address, sizeof(address));
    *code += sizeof(address);
}

static void source_fonts_reset(void);
static void close_guest_forks(void);
static void audio_queues_reset(void);
#ifdef MOM_HOST_SDL2
static void carbon_reset(void);
#endif
static uint32_t bridge_malloc(mom_process_t *process, size_t size);

/* Zeroed guest storage for data symbols MOM does not model (RTTI, vtables,
 * Carbon constants). Addresses stay stable per process for identity checks. */
static struct {
    char name[64];
    uint32_t address;
} dummy_data[256];
static size_t dummy_count;
/* libgcc processwide pointers, indexed by the guest's small key values. */
static uint32_t keymgr_ptrs[64];
static CFBundleRef app_bundle;
static uint32_t app_token;
static uint32_t mount_table;
static struct { uint32_t base, size; } guest_maps[256];
static size_t mount_capacity;
static CFTypeRef matching_dicts[HANDLE_COUNT];

void mom_i386_set_executable(const char *path) {
    const char *suffix = path ? strstr(path, ".app/Contents/MacOS/") : NULL;
    if (!suffix) return;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        NULL, (const UInt8 *)path, suffix - path + 4, true);
    if (!url) return;
    app_bundle = CFBundleCreate(NULL, url);
    CFRelease(url);
}
/* Legacy __mod_init_func/__mod_term_func entries of the main image, run on
 * the guest CPU when its crt1 asks dyld for them (see dyld_legacy_call). */
static uint32_t mod_init_funcs[512];
static size_t mod_init_count, mod_init_next;
static uint32_t mod_term_funcs[512];
static size_t mod_term_count, mod_term_next;

void mom_i386_register_module_initializer(mom_process_t *process, uint32_t func,
                                          int terminator) {
    if (!func || !process || !stub_base(process)) return;
    if (terminator) {
        if (mod_term_count < sizeof(mod_term_funcs) / sizeof(mod_term_funcs[0]))
            mod_term_funcs[mod_term_count++] = func;
        mod_term_next = mod_term_count;
    } else if (mod_init_count < sizeof(mod_init_funcs) / sizeof(mod_init_funcs[0])) {
        mod_init_funcs[mod_init_count++] = func;
    }
}

void mom_i386_frameworks_init(uint8_t *page, uint32_t guest_base) {
    if (app_bundle) CFRelease(app_bundle);
    app_bundle = NULL;
    app_token = 0;
    close_guest_forks();
    memset(guest_maps, 0, sizeof(guest_maps));
    mount_table = mount_capacity = 0;
    memset(matching_dicts, 0, sizeof(matching_dicts));
    source_fonts_reset();
    audio_queues_reset();
#ifdef MOM_HOST_SDL2
    carbon_reset();
#endif
    dummy_count = 0;
    memset(keymgr_ptrs, 0, sizeof(keymgr_ptrs));
    mod_init_count = mod_init_next = 0;
    mod_term_count = mod_term_next = 0;
    memset(steam_functions, 0, sizeof(steam_functions));
    if (steam_library) dlclose(steam_library);
    steam_library = NULL;
    reset_handles();
    if (guest_locale) freelocale(guest_locale);
    guest_locale = newlocale(LC_ALL_MASK, "C", NULL);
    random_seed = 1;
    io_users = new_handler = 0;
    memset(dispositions, 0, sizeof(dispositions));
    memset(thread_keys, 0, sizeof(thread_keys));
    memset(threads, 0, sizeof(threads));
    current_thread = 0;
    threads[0].state = READY;
    /* Darwin i386 _RuneLocale: leave function pointers and extensions null. */
    uint8_t *rune = page + RUNE_OFFSET;
    memcpy(rune, &_DefaultRuneLocale, 40);
    memcpy(rune + 48, &_DefaultRuneLocale.__invalid_rune, 4);
    memcpy(rune + 52, _DefaultRuneLocale.__runetype, 1024);
    memcpy(rune + 1076, _DefaultRuneLocale.__maplower, 1024);
    memcpy(rune + 2100, _DefaultRuneLocale.__mapupper, 1024);
    /* scandir(path, out, filter, compare): enumerate on the host, then
     * execute the optional guest predicate and compact the pointer array. */
    uint8_t scan[] = {
        0x55, 0x89, 0xe5, 0x53, 0x56, 0x57, 0x83, 0xe4, 0xf0, 0x83, 0xec, 0x20,
        0x8b, 0x5d, 8, 0x8b, 0x4d, 12, 0x8b, 0x55, 20,
        0xb8, 0, 0, 0, 0, 0xcd, 0x80, 0x85, 0xc0, 0x7e, 0x30,
        0x89, 0x44, 0x24, 16, 0x8b, 0x7d, 12, 0x8b, 0x3f, 0x31, 0xdb, 0x31, 0xf6,
        0x8b, 4, 0xb7, 0x89, 4, 0x24, 0x83, 0x7d, 16, 0, 0x74, 7,
        0xff, 0x55, 16, 0x85, 0xc0, 0x74, 7, /* call filter; jz next */
        0x8b, 4, 0xb7, 0x89, 4, 0x9f, 0x43, /* list[ebx++] = list[esi] */
        0x46, 0x3b, 0x74, 0x24, 16, 0x72, 0xdf, 0x89, 0xd8,
        0x8d, 0x65, 0xf4, 0x5f, 0x5e, 0x5b, 0x5d, 0xc3,
    };
    uint32_t scan_trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + C_SCANDIR;
    memcpy(scan + 22, &scan_trap, 4);
    memcpy(page + SCAN_OFFSET, scan, sizeof(scan));
    /* Itanium type_info for int: identity and name only, no host vtable. */
    uint32_t int_name = guest_base + INT_TYPEINFO_OFFSET + 8;
    memcpy(page + INT_TYPEINFO_OFFSET + 4, &int_name, 4);
    memcpy(page + INT_TYPEINFO_OFFSET + 8, "i", 2);
    uint32_t bad_name = guest_base + BAD_ALLOC_TYPEINFO + 8;
    uint32_t bad_type = guest_base + BAD_ALLOC_TYPEINFO;
    memcpy(page + BAD_ALLOC_TYPEINFO + 4, &bad_name, 4);
    memcpy(page + BAD_ALLOC_TYPEINFO + 8, "St9bad_alloc", sizeof("St9bad_alloc"));
    memcpy(page + BAD_ALLOC_TYPEINFO + 32, "std::bad_alloc", sizeof("std::bad_alloc"));
    memcpy(page + BAD_ALLOC_VTABLE + 4, &bad_type, 4);
    /* exit(status): pop each destructor before calling it on the guest CPU.
     * A destructor may register more destructors. _exit bypasses this loop. */
    uint8_t finish[] = {
        0x8b, 0x74, 0x24, 0x04, /* mov esi,[esp+4] */
        0x83, 0xe4, 0xf0,       /* and esp,-16 */
        0xbf, 0, 0, 0, 0,       /* mov edi,DTOR_HEAD */
        0x8b, 0x07,             /* loop: mov eax,[edi] */
        0x85, 0xc0, 0x74, 0x12, /* test eax,eax; jz done */
        0x8b, 0x10, 0x89, 0x17, /* mov edx,[eax]; mov [edi],edx */
        0x83, 0xec, 0x0c,       /* sub esp,12 */
        0xff, 0x70, 8,          /* push [eax+8] */
        0xff, 0x50, 4,          /* call [eax+4] */
        0x83, 0xc4, 0x10,       /* add esp,16 */
        0xeb, 0xe8,             /* jmp loop */
        0x89, 0xf3,             /* done: mov ebx,esi */
        0xb8, 1, 0, 0, 2, 0xcd, 0x80, 0xf4,
    };
    uint32_t head = DTOR_HEAD;
    memcpy(finish + 8, &head, 4);
    memcpy(page + EXIT_OFFSET, finish, sizeof(finish));
    /* ExitToShell(): supply status zero and a dummy return address to exit. */
    uint8_t shell_exit[] = {0x6a, 0, 0x6a, 0, 0xeb, (uint8_t)(EXIT_OFFSET - SHELL_EXIT_OFFSET - 6)};
    _Static_assert(EXIT_OFFSET + sizeof(finish) <= SHELL_EXIT_OFFSET, "exit overlap");
    memcpy(page + SHELL_EXIT_OFFSET, shell_exit, sizeof(shell_exit));
    /* Deliver completed audio buffers on the guest CPU at clock polls.
     * AQ_POLL fills three cdecl arguments on the stack and returns the PC. */
    uint8_t pump[] = {
        0x55, 0x89, 0xe5, 0x83, 0xe4, 0xf0, 0x83, 0xec, 0x10, 0x89, 0xe3,
        0xb8, 0, 0, 0, 0, 0xcd, 0x80, 0x85, 0xc0, 0x74, 0x04, 0xff, 0xd0,
        0xeb, 0xf1, 0xc9, 0xc3,
    };
    uint32_t poll = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + AQ_POLL;
    memcpy(pump + 12, &poll, 4);
    memcpy(page + AUDIO_PUMP_OFFSET, pump, sizeof(pump));
    page[MOM_I386_STUB_RET_OFFSET] = 0xc3; /* ret */
    /* Legacy dyld module initializer/terminator runner. Two entry points
     * push a mode word (0 = init, 1 = term) and jump to common code; the
     * host trap returns the next guest function to call (mode in ebx), or
     * 0 when the list is exhausted. Entry pushes the mode below the
     * return address, so it sits at [ebp+4] and is discarded before ret. */
    uint8_t modrun[] = {
        0x6a, 0x00, 0xeb, 0x04, /* init entry: push 0; jmp common */
        0x6a, 0x01, 0xeb, 0x00, /* term entry: push 1; jmp common */
        0x55,                   /* common: push ebp */
        0x89, 0xe5,             /* mov ebp,esp */
        0x53, 0x56, 0x57,       /* push ebx; push esi; push edi */
        0x83, 0xe4, 0xf0,       /* and esp,-16 */
        0x8b, 0x5d, 0x04,       /* loop: mov ebx,[ebp+4] (mode, pushed after retaddr) */
        0xb8, 0, 0, 0, 0,       /* mov eax, MOD_NEXT trap */
        0xcd, 0x80,             /* int $0x80 */
        0x85, 0xc0,             /* test eax,eax */
        0x74, 0x04,             /* je done */
        0xff, 0xd0,             /* call *eax */
        0xeb, 0xee,             /* jmp loop (-18) */
        0x8d, 0x65, 0xf4,       /* done: lea esp,[ebp-12] */
        0x5f, 0x5e, 0x5b, 0x5d, /* pop edi; pop esi; pop ebx; pop ebp */
        0x83, 0xc4, 0x04,       /* add esp,4 (discard mode below retaddr) */
        0xc3,                   /* ret */
    };
    _Static_assert(MOD_RUN_OFFSET + sizeof(modrun) <= SORT_OFFSET,
                   "mod runner stub size");
    uint32_t mod_trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + MOD_NEXT;
    memcpy(modrun + 21, &mod_trap, 4);
    memcpy(page + MOD_RUN_OFFSET, modrun, sizeof(modrun));
    /* __cxa_finalize(dso): unlink a matching record before calling its
     * destructor, then restart at the head in case the callback mutated it.
     * ESI holds the DSO (zero means all), EDI points at the current link. */
    uint8_t finalize[] = {
        0x55, 0x89, 0xe5, 0x57, 0x56, 0x83, 0xe4, 0xf0, 0x83, 0xec, 0x0c,
        0x8b, 0x75, 0x08, 0xbf, 0, 0, 0, 0, /* mov esi,[ebp+8]; restart: mov edi,head */
        0x8b, 0x07, 0x85, 0xc0, 0x74, 0x1c, /* next: mov eax,[edi]; test; jz done */
        0x85, 0xf6, 0x74, 0x09, 0x39, 0x70, 0x0c, 0x74, 0x04,
        0x89, 0xc7, 0xeb, 0xed,             /* mov edi,eax; jmp next */
        0x8b, 0x10, 0x89, 0x17,             /* mov edx,[eax]; mov [edi],edx */
        0xff, 0x70, 0x08, 0xff, 0x50, 0x04, /* push [eax+8]; call [eax+4] */
        0x83, 0xc4, 0x04, 0xeb, 0xd9,       /* add esp,4; jmp restart */
        0x8d, 0x65, 0xf8, 0x5e, 0x5f, 0xc9, 0xc3,
    };
    _Static_assert(EXIT_OFFSET + sizeof(finish) <= FINALIZE_OFFSET, "exit stub size");
    _Static_assert(FINALIZE_OFFSET + sizeof(finalize) <= THREAD_EXIT_OFFSET, "finalize stub size");
    memcpy(finalize + 15, &head, 4);
    memcpy(page + FINALIZE_OFFSET, finalize, sizeof(finalize));
    /* i386 insertion sort. Both the comparison callback and the byte swaps
     * execute on the guest CPU. ebx = index, esi = current, edi = previous. */
    static const uint8_t sort[] = {
        0x55, 0x89, 0xe5, 0x53, 0x56, 0x57, 0x83, 0xe4, 0xf0, 0x83, 0xec, 0x10,
        0xbb, 1, 0, 0, 0, /* mov ebx,1 */
        0x3b, 0x5d, 0x0c, 0x73, 0x3c, /* outer: cmp ebx,count; jae done */
        0x8b, 0x75, 0x10, 0x0f, 0xaf, 0xf3, 0x03, 0x75, 8,
        0x3b, 0x75, 8, 0x76, 0x2b, /* inner: cmp esi,base; jbe next */
        0x89, 0xf7, 0x2b, 0x7d, 0x10, 0x89, 0x3c, 0x24, 0x89, 0x74, 0x24, 4,
        0xff, 0x55, 0x14, 0x85, 0xc0, 0x7e, 0x18, /* cmp(prev,cur) <= 0 */
        0x8b, 0x4d, 0x10, 0x49, 0x8a, 4, 0x0e, 0x8a, 0x14, 0x0f,
        0x88, 4, 0x0f, 0x88, 0x14, 0x0e, 0x85, 0xc9, 0x75, 0xef,
        0x89, 0xfe, 0xeb, 0xd0, /* mov esi,edi; jmp inner */
        0x43, 0xeb, 0xbf, /* next: inc ebx; jmp outer */
        0x8d, 0x65, 0xf4, 0x5f, 0x5e, 0x5b, 0x5d, 0xc3,
    };
    memcpy(page + SORT_OFFSET, sort, sizeof(sort));
    /* Guest bsearch: esi is the first element, ebx the remaining count and
     * edi the midpoint. The comparator runs on the i386 stack. */
    static const uint8_t search[] = {
        0x55,0x89,0xe5,0x53,0x56,0x57,0x83,0xe4,0xf0,0x83,0xec,0x10,0x8b,0x45,0x08,0x89,
        0x04,0x24,0x8b,0x75,0x0c,0x8b,0x5d,0x10,0x85,0xdb,0x74,0x21,0x89,0xdf,0xd1,0xef,
        0x0f,0xaf,0x7d,0x14,0x01,0xf7,0x89,0x7c,0x24,0x04,0xff,0x55,0x18,0x85,0xc0,0x74,
        0x0e,0x78,0x06,0x89,0xfe,0x03,0x75,0x14,0x4b,0xd1,0xeb,0xeb,0xdb,0x31,0xff,0x89,
        0xf8,0x8d,0x65,0xf4,0x5f,0x5e,0x5b,0xc9,0xc3,
    };
    _Static_assert(BSEARCH_OFFSET + sizeof(search) <= THUNK_OFFSET, "bsearch stub size");
    memcpy(page + BSEARCH_OFFSET, search, sizeof(search));
    /* Keep hot string comparisons in the guest, including page crossings.
     * ecx and edx walk the inputs; al is compared as an unsigned byte. */
    static const uint8_t compare[] = {
        0x8b, 0x4c, 0x24, 4, 0x8b, 0x54, 0x24, 8,
        0x0f, 0xb6, 0x01, 0x3a, 0x02, 0x75, 7, /* mismatch */
        0x41, 0x42, 0x85, 0xc0, 0x75, 0xf3, 0xc3,
        0x0f, 0xb6, 0x12, 0x29, 0xd0, 0xc3,
    };
    _Static_assert(SORT_OFFSET + sizeof(sort) <= STRCMP_OFFSET, "sort stub size");
    _Static_assert(STRCMP_OFFSET + sizeof(compare) <= SETJMP_OFFSET, "strcmp stub size");
    memcpy(page + STRCMP_OFFSET, compare, sizeof(compare));
    /* Guest-only jmp_buf: ebx, esi, edi, ebp, caller esp, return PC.
     * Signal masks and floating-point state are not restored yet. */
    static const uint8_t save_env[] = {
        0x8b, 0x54, 0x24, 4, /* mov edx,[esp+4] */
        0x89, 0x1a, 0x89, 0x72, 4, 0x89, 0x7a, 8, 0x89, 0x6a, 12,
        0x8d, 0x44, 0x24, 4, 0x89, 0x42, 16, /* save caller esp */
        0x8b, 4, 0x24, 0x89, 0x42, 20, 0x31, 0xc0, 0xc3,
    };
    static const uint8_t restore_env[] = {
        0x8b, 0x54, 0x24, 4, 0x8b, 0x44, 0x24, 8,
        0x85, 0xc0, 0x75, 1, 0x40, /* return value zero becomes one */
        0x8b, 0x1a, 0x8b, 0x72, 4, 0x8b, 0x7a, 8, 0x8b, 0x6a, 12,
        0x8b, 0x62, 16, 0xff, 0x62, 20, /* restore esp; jmp [edx+20] */
    };
    memcpy(page + SETJMP_OFFSET, save_env, sizeof(save_env));
    memcpy(page + LONGJMP_OFFSET, restore_env, sizeof(restore_env));
    /* Preserve ebx, resolve the import and tail-jump with the original stack. */
    for (uint32_t i = 0; i < MOM_I386_LAZY_COUNT; i++) {
        uint8_t stub[] = {0x53, 0xbb, 0, 0, 0, 0, 0xb8, 0, 0, 0, 0,
                          0xcd, 0x80, 0x5b, 0xff, 0xe0};
        _Static_assert(sizeof(stub) == MOM_I386_LAZY_STRIDE, "lazy stub size");
        uint32_t trap = MOM_FEX_SYSCALL_LAZY_BIND;
        memcpy(stub + 2, &i, 4);
        memcpy(stub + 7, &trap, 4);
        memcpy(page + MOM_I386_LAZY_OFFSET + i * sizeof(stub), stub, sizeof(stub));
    }
    heap_used = 256; /* Reserve the guest errno slot and alignment. */
    heap2_used = 256;
    heap2_mapped = 0;
    memset(heap_bins, 0, sizeof(heap_bins));
    memset(heap_bin_used, 0, sizeof(heap_bin_used));
    heap_bin_end = 0;
    /* Darwin i386 cdecl -> MOM host trap registers. Preserve the four
     * callee-saved registers before loading any argument words. */
    static const uint8_t save[] = {0x55, 0x57, 0x56, 0x53};
    static const uint8_t restore[] = {0x5b, 0x5e, 0x5f, 0x5d, 0xc3};
    static const uint8_t registers[] = {3, 1, 2, 6, 7, 5};
    size_t offset = THUNK_OFFSET;
    memset(thunk_offsets, 0, sizeof(thunk_offsets));
    memset(gli_offsets, 0, sizeof(gli_offsets));
    for (size_t i = 0; i < CALL_COUNT; i++) {
        size_t size = thunk_size(i);
        if (offset + size > HANDLE_OFFSET || calls[i].words > 6) {
            MRC_LOGE("mom", "framework thunks exhausted at %s (offset %#zx)", calls[i].name ? calls[i].name : "?", offset);
            break;
        }
        thunk_offsets[i] = offset;
        uint8_t *code = page + offset;
        if (i == TF2_SHADER) {
            uint32_t trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + i;
            memcpy(code, shader_wrapper, size);
            for (size_t j = 0; j + 6 < size; ++j)
                if (shader_wrapper[j] == 0xb8 && shader_wrapper[j + 5] == 0xcd)
                    memcpy(code + j + 1, &trap, 4);
            offset += size;
            continue;
        }
        if (i == TLV_BOOTSTRAP) {
            /* Darwin i386 TLV descriptors arrive in eax, not on the stack. */
            uint8_t tlv[] = {0x53,0x51,0x52,0x89,0xc3,0xb8,0,0,0,0,0xcd,0x80,0x5a,0x59,0x5b,0xc3};
            uint32_t trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + i;
            memcpy(tlv + 6, &trap, 4);
            memcpy(code, tlv, sizeof(tlv));
            offset += size;
            continue;
        }
        if (i == THREAD_EXIT) {
            /* A returning start routine leaves its result in eax. */
            uint8_t done[] = {0x50, 0x6a, 0, 0xb8, 0, 0, 0, 0, 0xff, 0xe0};
            uint32_t target = guest_base + offset;
            memcpy(done + 4, &target, 4);
            memcpy(page + THREAD_EXIT_OFFSET, done, sizeof(done));
        }
        if (i >= CPP_BAD_ALLOC_DESTROY && i <= CPP_BAD_ALLOC_WHAT) {
            uint32_t method = guest_base + offset;
            memcpy(page + BAD_ALLOC_VTABLE + 8 + 4 * (i - CPP_BAD_ALLOC_DESTROY),
                   &method, 4);
        }
        memcpy(code, save, sizeof(save));
        code += sizeof(save);
        if (i == MACH_ABSOLUTE_TIME || i == EVT_RECEIVE) {
            /* Poll audio completions on every clock read. Gating this by
             * call count starves the guest audio thread when the main
             * thread reads the clock only once per frame. */
            *code++ = 0xe8;
            int32_t delta = AUDIO_PUMP_OFFSET - (code + 4 - page);
            memcpy(code, &delta, 4);
            code += 4;
        }
        for (uint8_t word = 0; word < calls[i].words; word++) {
            /* Pass the address of the first variadic word as a guest va_list. */
            int variadic = i == GLI_MISSING || i == AQ_NEW || i == EVT_PARAM || i == TEXT_CONTROL || i == MP_TASK ||
                           i == FORK_READ || i == FORK_WRITE || i == REF_CREATE || i == ITER_BULK ||
                           i == VOL_INFO || i == CF_STRING_BYTES || i == MODE_RATE ||
                           i == FONT_CREATE || i == OSX_FONT_CREATE || i == FONT_KERN || i == CG_BITMAP_CREATE ||
                           (i >= C_ASPRINTF && i <= C_SSCANF) ||
                           (i >= HOST_glActiveTexture && i < GL_CALL_END);
            *code++ = variadic && word + 1 == calls[i].words ? 0x8d : 0x8b;
            *code++ = 0x44 | (registers[word] << 3);
            *code++ = 0x24;
            *code++ = 20 + 4 * word;
        }
        if (calls[i].kind == RET_CONTEXT) {
            *code++ = 0x6a; /* push 0 (result slot); mov ebp,esp */
            *code++ = 0;
            *code++ = 0x89;
            *code++ = 0xe5;
        }
        uint32_t trap = MOM_FEX_SYSCALL_HOST_BASE + MOM_I386_FRAMEWORK_FIRST_OP + i;
        if (i == C_DLOPEN) trap = MOM_FEX_SYSCALL_DLOPEN;
        if (i == C_DLSYM) trap = MOM_FEX_SYSCALL_DLSYM;
        if (i == C_DLCLOSE) trap = MOM_FEX_SYSCALL_DLCLOSE;
        if (i == C_EXIT) trap = 0x02000001; /* Darwin exit, guest only */
        *code++ = 0xb8; /* mov eax, imm32 */
        memcpy(code, &trap, sizeof(trap));
        code += sizeof(trap);
        *code++ = 0xcd; /* int $0x80 */
        *code++ = 0x80;
        emit_return_fixup(&code, calls[i].kind);
        if (i == DM_INDEX) {
            /* Call iterator(userData, index, mode) on the guest stack. */
            static const uint8_t invoke[] = {
                0x85,0xc0,0x74,16,0x50,0xff,0x74,0x24,28,0xff,0x74,0x24,44,
                0xff,0xd6,0x83,0xc4,12,0x31,0xc0
            };
            memcpy(code, invoke, sizeof(invoke));
            code += sizeof(invoke);
        }
        if (i == EVT_RUN_LOOP || i == EVT_SEND) {
            /* Invoke the command handler on the guest CPU, with its user data. */
            /* Guest heap addresses can have bit 31 set. Compare the exact sentinel. */
            if (i == EVT_SEND) {
                *code++ = 0x3d; /* cmp eax,eventNotHandledErr */
                int32_t unhandled = -9878;
                memcpy(code, &unhandled, 4);
                code += 4;
            } else {
                *code++ = 0x85;
                *code++ = 0xc0; /* test eax,eax */
            }
            static const uint8_t dispatch[] = {
                0x74, 13,       /* je restore */
                0xff, 0x70, 8, 0xff, 0x70, 4, 0x6a, 0,
                0xff, 0x10, 0x83, 0xc4, 12,
            };
            memcpy(code, dispatch, sizeof(dispatch));
            code += sizeof(dispatch);
        }
        if (i == C_DLCLOSE) {
            /* The private trap returns -1, 0, or a DSO for __cxa_finalize.
             * The guest finalizer returns zero when the list is exhausted. */
            uint8_t close_dso[] = {
                0x83, 0xf8, 0xff, 0x74, 0x0d, /* cmp eax,-1; je restore */
                0x85, 0xc0, 0x74, 0x09,       /* test eax,eax; jz restore */
                0x50, 0xe8, 0, 0, 0, 0,       /* push eax; call finalize */
                0x83, 0xc4, 0x04,             /* add esp,4 */
            };
            int32_t delta = FINALIZE_OFFSET - (code + 15 - page);
            memcpy(close_dso + 11, &delta, 4);
            memcpy(code, close_dso, sizeof(close_dso));
            code += sizeof(close_dso);
        }
#ifdef MOM_HOST_SDL2
        if (i == HOST_SDL_PollEvent || i == HOST_SDL_WaitEventTimeout) {
            /* Deliver SDL's event watch on the guest CPU during polling. */
            static const uint8_t watch[] = {
                0x83,0xf8,1,0x76,16,0x6a,0,0x53,0xff,0x70,4,0xff,0x10,
                0x83,0xc4,12,0xb8,1,0,0,0
            };
            memcpy(code, watch, sizeof(watch));
            code += sizeof(watch);
        }
        if (i == HOST_SDL_JoystickGetDeviceGUID) {
            /* i386 callee pops the hidden structure-return pointer. */
            memcpy(code, restore, sizeof(restore) - 1);
            memcpy(code + sizeof(restore) - 1, "\xc2\x04\x00", 3);
            offset += size;
            continue;
        }
#endif
        memcpy(code, restore, sizeof(restore));
        offset += size;
    }
    /* GLI has a leading context argument before the normal GL parameters. */
    for (size_t i = 0; i < CALL_COUNT; ++i) {
        if (!(i >= HOST_glActiveTexture && i < GL_CALL_END) &&
            i != GL_STRING && i != GL_INTEGERS && i != GL_ERROR) continue;
        size_t size = thunk_size(i);
        if (!thunk_offsets[i] || offset + size > HANDLE_OFFSET) break;
        memcpy(page + offset, page + thunk_offsets[i], size);
        for (unsigned word = 0; word < calls[i].words; ++word)
            page[offset + sizeof(save) + word * 4 + 3] += 4;
        gli_offsets[i] = offset;
        offset += size;
    }
    for (size_t i = 0; i < GLOBAL_COUNT; i++) {
        CFTypeRef object = host_constant(i);
        if (!object) {
            uint32_t value = 0;
            const char *name = globals[i].name;
            if (!strcmp(name, "_bootstrap_port")) value = bootstrap_port;
            if (!strcmp(name, "_mach_task_self_")) value = mach_task_self();
            if (!strcmp(name, "_kIOMasterPortDefault")) value = kIOMainPortDefault;
            if (!strcmp(name, "___stack_chk_guard")) value = arc4random();
            if (!strcmp(name, "___stdinp") || !strcmp(name, "___stdoutp") ||
                !strcmp(name, "___stderrp"))
                value = guest_base + GLOBAL_OFFSET + 4 * i;
            memcpy(page + GLOBAL_OFFSET + 4 * i, &value, 4);
            continue;
        }
        size_t canonical = 0;
        while (canonical < i && host_constant(canonical) != object) canonical++;
        uint32_t offset = GLOBAL_OFFSET + 4 * i;
        uint32_t token = guest_base + GLOBAL_OFFSET + 4 * canonical;
        memcpy(page + offset, &token, sizeof(token));
    }
}

static int symbol_name_matches(const char *requested, const char *name) {
    if (!requested || !name) return 0;
    if (!strcmp(requested, name)) return 1;
    static const char legacy_suffix[] = "$UNIX2003";
    size_t requested_length = strlen(requested);
    size_t suffix_length = sizeof(legacy_suffix) - 1;
    if (requested_length <= suffix_length ||
        strcmp(requested + requested_length - suffix_length, legacy_suffix))
        return 0;
    size_t base_length = requested_length - suffix_length;
    return strlen(name) == base_length &&
           !strncmp(requested, name, base_length);
}

static void *bridge_pointer(mom_process_t *process, uint64_t address,
                            size_t size, int write);

static uint32_t dummy_storage(mom_process_t *process, const char *name,
                              size_t size, int *created) {
    for (size_t i = 0; i < dummy_count; i++)
        if (!strcmp(dummy_data[i].name, name)) {
            if (created) *created = 0;
            return dummy_data[i].address;
        }
    if (created) *created = 1;
    if (dummy_count >= sizeof(dummy_data) / sizeof(dummy_data[0])) return 0;
    uint32_t address = bridge_malloc(process, size);
    if (!address) return 0;
    uint32_t *slot = bridge_pointer(process, address, size, 1);
    if (!slot) return 0;
    memset(slot, 0, size);
    strlcpy(dummy_data[dummy_count].name, name,
            sizeof(dummy_data[dummy_count].name));
    dummy_data[dummy_count].address = address;
    dummy_count++;
    return address;
}

static uint32_t dummy_typeinfo(mom_process_t *process, const char *name) {
    int created = 0;
    uint32_t address = dummy_storage(process, name, 12, &created);
    if (!address || !created) return address;
    uint64_t base = stub_base(process);
    char key[64], *text = bridge_pointer(process, address, 12, 1);
    uint32_t words[3] = {(uint32_t)(base + RTTI_SINGLE), 0, 0};
    snprintf(key, sizeof(key), "%s#", name);
    uint32_t name_address = dummy_storage(process, key, strlen(name + 5) + 1, NULL);
    if (name_address) {
        char *chars = bridge_pointer(process, name_address, strlen(name + 5) + 1, 1);
        if (chars) memcpy(chars, name + 5, strlen(name + 5) + 1);
        words[1] = name_address;
    }
    if (text) memcpy(text, words, sizeof(words));
    return address;
}

static uint32_t dummy_vtable(mom_process_t *process, const char *name) {
    int created = 0;
    uint32_t block = dummy_storage(process, name, 520, &created);
    if (!block || !created) return block ? block + 8 : 0;
    char type_name[64];
    snprintf(type_name, sizeof(type_name), "__ZTI%s", name + 5);
    uint32_t typeinfo = dummy_typeinfo(process, type_name);
    uint32_t *slot = bridge_pointer(process, block, 520, 1);
    if (slot && typeinfo) slot[1] = typeinfo; /* RTTI pointer before the address point. */
    return block + 8;
}

uint64_t mom_i386_framework_symbol(const mom_process_t *process,
                                   const char *name) {
    uint64_t base = stub_base(process);
    if (!base) return 0;
    if (!strcmp(name, "__DefaultRuneLocale")) return base + RUNE_OFFSET;
    if (!strcmp(name, "_NSZeroSize") || !strcmp(name, "_CGPointZero"))
        name = "_NSZeroPoint";
    if (!strcmp(name, "_kCFTypeArrayCallBacks"))
        return dummy_storage((mom_process_t *)process, name, 20, NULL);
    if (!strcmp(name, "_kCFTypeDictionaryKeyCallBacks") ||
        !strcmp(name, "_kCFTypeDictionaryValueCallBacks") ||
        !strcmp(name, "_NSNonRetainedObjectMapKeyCallBacks") ||
        !strcmp(name, "_NSObjectMapValueCallBacks"))
        return dummy_storage((mom_process_t *)process, name, 24, NULL);
    if (!strcmp(name, "_NSZeroRect"))
        return dummy_storage((mom_process_t *)process, name, 16, NULL);
    if (!strcmp(name, "_kABEmailProperty"))
        return dummy_storage((mom_process_t *)process, name, 8, NULL);
    if (!strcmp(name, "_NSAppKitVersionNumber")) {
        int created = 0;
        uint32_t address = dummy_storage((mom_process_t *)process, name, 8, &created);
        if (address && created) {
            double version = 1349.0; /* AppKit 10.13 era, enough for legacy VLC checks. */
            mom_process_write(process, address, &version, sizeof(version));
        }
        return address;
    }
    if (!strcmp(name, "__ZTIi")) return base + INT_TYPEINFO_OFFSET;
    if (!strcmp(name, "__ZTISt9bad_alloc")) return base + BAD_ALLOC_TYPEINFO;
    if (!strcmp(name, "__ZTVSt9bad_alloc")) return base + BAD_ALLOC_VTABLE;
    /* Distinct address points identify the three Itanium RTTI layouts. */
    if (!strcmp(name, "__ZTVN10__cxxabiv117__class_type_infoE")) return base + RTTI_CLASS;
    if (!strcmp(name, "__ZTVN10__cxxabiv120__si_class_type_infoE")) return base + RTTI_SINGLE;
    if (!strcmp(name, "__ZTVN10__cxxabiv121__vmi_class_type_infoE")) return base + RTTI_MULTIPLE;
    if (!strcmp(name, "__ZNSs4_Rep20_S_empty_rep_storageE")) return EMPTY_STRING_REP;
    if (!strcmp(name, "_exit")) return base + EXIT_OFFSET;
    if (!strcmp(name, "_ExitToShell")) return base + SHELL_EXIT_OFFSET;
    if (!strcmp(name, "___cxa_finalize")) return base + FINALIZE_OFFSET;
    if (!strcmp(name, "_qsort")) return base + SORT_OFFSET;
    if (!strcmp(name, "_bsearch")) return base + BSEARCH_OFFSET;
    if (!strcmp(name, "_strcmp")) return base + STRCMP_OFFSET;
    if (!strcmp(name, "_scandir$INODE64")) return base + SCAN_OFFSET;
    if (!strcmp(name, "_setjmp") || !strcmp(name, "__setjmp")) return base + SETJMP_OFFSET;
    if (!strcmp(name, "_longjmp") || !strcmp(name, "__longjmp")) return base + LONGJMP_OFFSET;
    if (!strcmp(name, "___bzero")) name = "_bzero";
    if (!strcmp(name, "_CFStringCreateWithCStringNoCopy"))
        name = "_CFStringCreateWithCString";
    if (!strcmp(name, "__Znwm") || !strcmp(name, "__Znam")) name = "_malloc";
    if (!strcmp(name, "_NewPtr")) name = "_malloc";
    if (!strcmp(name, "_GetEventDispatcherTarget")) name = "_GetApplicationEventTarget";
    if (!strcmp(name, "_MPAllocateAligned")) name = "_NewPtrClear";
    if (!strcmp(name, "_MPFree")) name = "_free";
    if (!strcmp(name, "_MPCurrentTaskID")) name = "_pthread_self";
    if (!strcmp(name, "_MPYield")) return base + thunk_offsets[C_YIELD];
    if (!strcmp(name, "_MPDeleteEvent") || !strcmp(name, "_MPDeleteQueue"))
        name = "_MPDeleteSemaphore";
    if (!strcmp(name, "_NewSndCallBackUPP")) name = "_NewEventHandlerUPP";
    if (!strcmp(name, "_aglDestroyPixelFormat")) name = "_CGLDestroyPixelFormat";
    if (!strcmp(name, "_GetMainDevice")) name = "_DMGetFirstScreenDevice";
    if (!strcmp(name, "_DisposePtr")) name = "_free";
    if (symbol_name_matches(name, "_timezone") || !strcmp(name, "_daylight")) {
        mom_process_t *p = (mom_process_t *)process;
        uint32_t address = dummy_storage(p, name, 4, NULL);
        tzset();
        int32_t value = !strcmp(name, "_daylight") ? daylight : timezone;
        return address && !mom_process_write(p, address, &value, 4) ? address : 0;
    }
    if (!strcmp(name, "_select") || !strcmp(name, "_select$UNIX2003"))
        name = "_select$DARWIN_EXTSN";
    if (!strcmp(name, "__ZNSs4_Rep11_S_terminalE"))
        return dummy_storage((mom_process_t *)process, name, 4, NULL);
    if (!strcmp(name, "__ZNSt3__15mutex4lockEv") || !strcmp(name, "__ZNSt3__115recursive_mutex4lockEv") ||
        !strcmp(name, "__ZNSt3__121recursive_timed_mutex4lockEv")) name = "_pthread_mutex_lock";
    if (!strcmp(name, "__ZNSt3__15mutex6unlockEv") || !strcmp(name, "__ZNSt3__115recursive_mutex6unlockEv") ||
        !strcmp(name, "__ZNSt3__121recursive_timed_mutex6unlockEv")) name = "_pthread_mutex_unlock";
    if (!strcmp(name, "__ZNSt3__121recursive_timed_mutexC1Ev")) name = "__ZNSt3__115recursive_mutexC1Ev";
    if (!strcmp(name, "__ZNSt3__118condition_variable10notify_oneEv")) name = "_pthread_cond_signal";
    if (!strcmp(name, "__ZNSt3__118condition_variable10notify_allEv")) name = "_pthread_cond_broadcast";
    if (!strcmp(name, "__ZNSt8bad_castD1Ev") || !strcmp(name, "__ZNSt12length_errorD1Ev") ||
        !strcmp(name, "__ZNSt13runtime_errorD1Ev") || !strcmp(name, "__ZNSt14overflow_errorD1Ev"))
        name = "__ZNSt9bad_allocD1Ev";
    if (!strcmp(name, "__ZNSt3__17codecvtIcc11__mbstate_tE2idE"))
        return dummy_storage((mom_process_t *)process, name, 8, NULL);
    if (!strcmp(name, "__ZdlPv") || !strcmp(name, "__ZdaPv")) name = "_free";
    for (size_t i = 0; i < CALL_COUNT; i++) {
        if (i >= STEAM_INIT && i <= STEAM_TRY_CATCH && !steam_functions[i - STEAM_INIT])
            continue;
        if (thunk_offsets[i] && symbol_name_matches(name, calls[i].name))
            return base + thunk_offsets[i];
    }
    for (size_t i = 0; i < GLOBAL_COUNT; i++)
        if (symbol_name_matches(name, globals[i].name))
            return base + GLOBAL_OFFSET + 4 * i;
    mom_process_t *mutable_process = (mom_process_t *)process;
    if (!strcmp(name, "_h_errno"))
        return dummy_storage(mutable_process, name, 4, NULL);
    if (!strcmp(name, "_in6addr_any"))
        return dummy_storage(mutable_process, name, 16, NULL);
    if (!strcmp(name, "_errno"))
        return MOM_I386_BRIDGE_HEAP_BASE + (current_thread ? 192 + 4 * current_thread : 0);
    if (!strcmp(name, "___sF")) {
        int created = 0;
        uint32_t address = dummy_storage(mutable_process, name, 3 * 512, &created);
        if (address && created) {
            /* Darwin FILE._file sits after _p, _r, _w and _flags. */
            for (unsigned i = 0; i < 3; i++) {
                int16_t descriptor = (int16_t)i;
                mom_process_write(process, address + i * 512 + 14, &descriptor, 2);
            }
        }
        return address;
    }
    if (!strcmp(name, "__cthread_init_routine") || !strcmp(name, "_mach_init_routine"))
        return dummy_storage(mutable_process, name, 4, NULL);
    if (!strcmp(name, "_CGAffineTransformIdentity")) {
        int created = 0;
        uint32_t address = dummy_storage(mutable_process, name, 48, &created);
        if (address && created) {
            double identity[6] = {1, 0, 0, 1, 0, 0};
            mom_process_write(process, address, identity, sizeof(identity));
        }
        return address;
    }
    if (!strcmp(name, "_kHIViewWindowContentID")) {
        int created = 0;
        uint32_t address = dummy_storage(mutable_process, name, 8, &created);
        if (address && created) {
            uint32_t view_id[2] = {0x636e746e, 0}; /* 'cntn', 0 */
            mom_process_write(process, address, view_id, sizeof(view_id));
        }
        return address;
    }
    if (!strncmp(name, "__ZTI", 5)) return dummy_typeinfo(mutable_process, name);
    if (!strncmp(name, "__ZTV", 5)) return dummy_vtable(mutable_process, name);
    return 0;
}

static CFTypeRef guest_constant(uint64_t base, uint64_t token) {
    uint64_t start = base + GLOBAL_OFFSET;
    if (token < start || token >= start + GLOBAL_COUNT * 4 ||
        (token - start) % 4)
        return NULL;
    return host_constant((token - start) / 4);
}

/* Get-rule values may be enumerated in large arrays without CFRelease. */
static uint32_t borrowed_object(mom_process_t *process, CFTypeRef object) {
    if (!object) return 0;
    if (!borrowed_base) borrowed_base = bridge_malloc(process, sizeof(borrowed_objects));
    if (!borrowed_base) return 0;
    size_t i = 0;
    while (i < borrowed_count && borrowed_objects[i] != object) ++i;
    if (i == sizeof(borrowed_objects) / sizeof(*borrowed_objects)) return 0;
    if (i == borrowed_count) borrowed_objects[borrowed_count++] = CFRetain(object);
    return borrowed_base + 4 * i;
}

static CFTypeRef guest_object(const mom_process_t *process, uint64_t token) {
    if (token >= borrowed_base && token - borrowed_base < 4 * borrowed_count &&
        !((token - borrowed_base) & 3))
        return borrowed_objects[(token - borrowed_base) / 4];
    uint64_t base = stub_base(process);
    if (!base) return NULL;
    CFTypeRef object = guest_constant(base, token);
    if (object) return object;
    size_t index = 0;
    if (!find_handle(process, token, &index) ||
        handles[index].kind != HANDLE_CF)
        return NULL;
    return (CFTypeRef)handles[index].object;
}

static CFTypeRef guest_typed(const mom_process_t *process, uint64_t token,
                             CFTypeID type) {
    CFTypeRef object = guest_object(process, token);
    return object && CFGetTypeID(object) == type ? object : NULL;
}

static CFStringRef guest_string(const mom_process_t *process, uint64_t token) {
    CFTypeRef object = guest_typed(process, token, CFStringGetTypeID());
    return (CFStringRef)object;
}

static CGFloat cgfloat_from_word(uint64_t word) {
    uint32_t bits = (uint32_t)word;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void *bridge_pointer(mom_process_t *process, uint64_t address,
                            size_t size, int write) {
    if (!address) return NULL;
    if (!mom_process_check_range(process, address, size, write)) return NULL;
    uint64_t host = mom_process_guest_to_host(process, address);
    if (!host) return NULL;
    return (void *)(uintptr_t)host;
}

static uint32_t guest_errno_slot(void) {
    return MOM_I386_BRIDGE_HEAP_BASE + (current_thread ? 192 + 4 * current_thread : 0);
}

static void set_guest_errno(mom_process_t *process, int error) {
    void *slot = bridge_pointer(process, guest_errno_slot(),
                                sizeof(int32_t), 1);
    if (slot) {
        int32_t value = error;
        memcpy(slot, &value, sizeof(value));
    }
}

static char *guest_string_copy(mom_process_t *process, uint64_t address,
                               size_t *length_out);
static uint64_t copy_out(mom_process_t *process, uint64_t address,
                         const char *source, size_t size);

static void write_scratch_u64(mom_process_t *process, uint64_t value) {
    void *slot = bridge_pointer(
        process, MOM_I386_BRIDGE_HEAP_BASE + SCRATCH_OFFSET,
        sizeof(value), 1);
    if (slot) memcpy(slot, &value, sizeof(value));
}

static int64_t return_double(mom_process_t *process, double value) {
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    write_scratch_u64(process, bits);
    return 0;
}

static int64_t return_float(mom_process_t *process, float value) {
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    void *slot = bridge_pointer(
        process, MOM_I386_BRIDGE_HEAP_BASE + SCRATCH_OFFSET,
        sizeof(bits), 1);
    if (slot) memcpy(slot, &bits, sizeof(bits));
    return 0;
}

static int64_t return_u64(mom_process_t *process, uint64_t value) {
    write_scratch_u64(process, value);
    return (int64_t)(uint32_t)value;
}

static double double_from_words(const uint64_t args[8], size_t word) {
    uint64_t bits = ((uint32_t)args[word]) |
                    ((uint64_t)(uint32_t)args[word + 1] << 32);
    double value = 0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static uint64_t u64_from_words(const uint64_t args[8], size_t word) {
    return ((uint64_t)(uint32_t)args[word]) |
           ((uint64_t)(uint32_t)args[word + 1] << 32);
}

static float float_from_word(uint64_t word) {
    uint32_t bits = (uint32_t)word;
    float value = 0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static int64_t bridge_strtod(mom_process_t *process, const uint64_t args[8],
                             int atof_only) {
    char *source = guest_string_copy(process, args[0], NULL);
    if (!source) {
        set_guest_errno(process, EFAULT);
        return return_double(process, 0.0);
    }
    char *end = NULL;
    errno = 0;
    double value = atof_only ? atof(source) : strtod(source, &end);
    if (errno) set_guest_errno(process, errno);
    if (!atof_only && args[1] && end) {
        uint32_t end_address =
            (uint32_t)args[0] + (uint32_t)(end - source);
        copy_out(process, args[1], (const char *)&end_address,
                 sizeof(end_address));
    }
    free(source);
    return return_double(process, value);
}

static int64_t bridge_strtoll(mom_process_t *process, const uint64_t args[8],
                              int unsigned_result) {
    char *source = guest_string_copy(process, args[0], NULL);
    if (!source) {
        set_guest_errno(process, EFAULT);
        return return_u64(process, 0);
    }
    char *end = NULL;
    errno = 0;
    int base = (int32_t)args[2];
    uint64_t value = unsigned_result
                         ? (uint64_t)strtoull(source, &end, base)
                         : (uint64_t)strtoll(source, &end, base);
    if (errno) set_guest_errno(process, errno);
    if (args[1] && end) {
        uint32_t end_address =
            (uint32_t)args[0] + (uint32_t)(end - source);
        copy_out(process, args[1], (const char *)&end_address,
                 sizeof(end_address));
    }
    free(source);
    return return_u64(process, value);
}

enum {
    HEAP_HEADER = 16,
    HEAP_ALIGN = 16,
};

static size_t heap_bin(size_t total) {
    return total <= SMALL_HEAP_LIMIT ? total / HEAP_ALIGN
                                    : SMALL_HEAP_LIMIT / HEAP_ALIGN + total / LARGE_HEAP_ALIGN;
}

/* Merge adjacent free blocks only under pressure. Validate the entire chain
 * before rebuilding bins, since headers live in guest-writable memory. */
static int heap_coalesce_region(mom_process_t *process, uint64_t base, uint64_t *used,
                               size_t *available, size_t *largest) {
    uint8_t *heap = bridge_pointer(process, base, *used, 1);
    if (!heap) return 0;
    for (size_t pos = 256; pos < *used;) {
        uint32_t *h = (uint32_t *)(heap + pos);
        if (*used - pos < HEAP_HEADER || h[2] != base + pos ||
            h[1] < HEAP_HEADER + HEAP_ALIGN || h[1] % HEAP_ALIGN ||
            h[1] > *used - pos || h[0] > h[1] - HEAP_HEADER)
            return 0;
        pos += h[1];
    }
    for (size_t pos = 256; pos < *used;) {
        uint32_t *h = (uint32_t *)(heap + pos);
        if (!h[0]) {
            while (pos + h[1] < *used) {
                uint32_t *next = (uint32_t *)(heap + pos + h[1]);
                if (next[0]) break;
                h[1] += next[1];
            }
            *available += h[1];
            if (*largest < h[1]) *largest = h[1];
            if (pos + h[1] == *used) {
                *used = pos;
                break;
            }
            size_t bin = heap_bin(h[1]);
            h[3] = heap_bins[bin];
            heap_bins[bin] = h[2];
            heap_bin_used[bin / 64] |= 1ULL << (bin % 64);
            if (heap_bin_end <= bin) heap_bin_end = bin + 1;
        }
        pos += h[1];
    }
    return 1;
}

static int heap_coalesce(mom_process_t *process) {
    memset(heap_bins, 0, sizeof(heap_bins));
    memset(heap_bin_used, 0, sizeof(heap_bin_used));
    heap_bin_end = 0;
    size_t available = 0, largest = 0;
    int ok = heap_coalesce_region(process, MOM_I386_BRIDGE_HEAP_BASE, &heap_used, &available, &largest);
    if (heap2_used > 256)
        ok = heap_coalesce_region(process, MOM_I386_BRIDGE_HEAP2_BASE, &heap2_used, &available, &largest) && ok;
    MRC_LOGD("mom", "i386 coalesced free=%zu largest=%zu heap2=%llu", available, largest,
             (unsigned long long)heap2_used);
    return ok;
}

static uint32_t bridge_malloc(mom_process_t *process, size_t size) {
    if (!size) size = 1;
    if (size > UINT32_MAX - HEAP_HEADER) {
        set_guest_errno(process, ENOMEM);
        return 0;
    }
    size_t total = (HEAP_HEADER + size + HEAP_ALIGN - 1) & ~(size_t)(HEAP_ALIGN - 1);
    if (total > SMALL_HEAP_LIMIT)
        total = (total + LARGE_HEAP_ALIGN - 1) & ~(size_t)(LARGE_HEAP_ALIGN - 1);
    size_t bin = heap_bin(total);
    int retried = 0;
retry:
    /* First fit over the size-ordered bins (bitmap of non-empty bins),
     * splitting the remainder back into its own bin. Exact-fit-only
     * reuse fragmented the heap past 2 GiB under TF2. */
    for (size_t b = bin; b < heap_bin_end;) {
        size_t word = b / 64;
        uint64_t bits = heap_bin_used[word] & (~0ULL << (b % 64));
        if (!bits) {
            b = (word + 1) * 64;
            continue;
        }
        b = word * 64 + __builtin_ctzll(bits);
        if (b >= HEAP_BIN_COUNT) break;
        uint32_t base = heap_bins[b];
        uint32_t *header = NULL;
        int primary = base >= MOM_I386_BRIDGE_HEAP_BASE;
        uint64_t start = primary ? MOM_I386_BRIDGE_HEAP_BASE : MOM_I386_BRIDGE_HEAP2_BASE;
        uint64_t end = start + (primary ? heap_used : heap2_used);
        if (base >= start + 256 && !(base % HEAP_ALIGN) &&
            (uint64_t)base + HEAP_HEADER <= end)
            header = bridge_pointer(process, base, HEAP_HEADER, 1);
        if (!header || header[0] || header[2] != base || header[1] < total ||
            (uint64_t)base + header[1] > end) {
            heap_bins[b] = 0;
            heap_bin_used[b / 64] &= ~(1ULL << (b % 64));
            ++b;
            continue;
        }
        uint32_t block = header[1];
        heap_bins[b] = header[3];
        if (!heap_bins[b]) heap_bin_used[b / 64] &= ~(1ULL << (b % 64));
        if (block - total >= HEAP_HEADER + HEAP_ALIGN) {
            uint32_t *rem = bridge_pointer(process, base + total, HEAP_HEADER, 1);
            if (rem) {
                size_t rbin = heap_bin(block - total);
                rem[0] = 0;
                rem[1] = block - total;
                rem[2] = base + total;
                rem[3] = rbin < HEAP_BIN_COUNT ? heap_bins[rbin] : 0;
                if (rbin < HEAP_BIN_COUNT) {
                    heap_bins[rbin] = base + total;
                    heap_bin_used[rbin / 64] |= 1ULL << (rbin % 64);
                }
                header[1] = total;
            }
        }
        header[0] = size;
        header[3] = 0;
        return base + HEAP_HEADER;
    }
    if (heap_used > MOM_I386_BRIDGE_HEAP_SIZE ||
        total > MOM_I386_BRIDGE_HEAP_SIZE - heap_used) {
        if (!retried && (!heap2_mapped || total > MOM_I386_BRIDGE_HEAP2_SIZE - heap2_used) &&
            heap_coalesce(process)) {
            retried = 1;
            goto retry;
        }
        /* Overflow to secondary low-gap heap. */
        if (heap2_used <= MOM_I386_BRIDGE_HEAP2_SIZE &&
            total <= MOM_I386_BRIDGE_HEAP2_SIZE - heap2_used) {
            uint64_t base2 = MOM_I386_BRIDGE_HEAP2_BASE + heap2_used;
            if (!heap2_mapped) {
                uint64_t window = mom_process_window_base(process);
                uint64_t start = MOM_I386_BRIDGE_HEAP2_BASE;
                size_t span = MOM_I386_BRIDGE_HEAP2_SIZE;
                if (window && mom_process_range_available(process, start, span) &&
                    !mprotect((void *)(uintptr_t)(window + start), span, PROT_READ | PROT_WRITE)) {
                    heap2_mapped = mom_process_add_aux_range(process, start, span,
                                      MRC_PROT_READ | MRC_PROT_WRITE) == MRC_OK;
                    if (!heap2_mapped) mprotect((void *)(uintptr_t)(window + start), span, PROT_NONE);
                }
            }
            void *h2 = heap2_mapped ? bridge_pointer(process, base2, HEAP_HEADER, 1) : NULL;
            if (h2) {
                uint32_t stored2[] = {(uint32_t)size, (uint32_t)total, (uint32_t)base2, 0};
                memcpy(h2, stored2, sizeof(stored2));
                heap2_used += total;
                return (uint32_t)(base2 + HEAP_HEADER);
            }
        }
        MRC_LOGD("mom", "i386 heap exhausted: used=%llu heap2=%llu requested=%zu",
                 (unsigned long long)heap_used, (unsigned long long)heap2_used, size);
        set_guest_errno(process, ENOMEM);
        return 0;
    }
    uint64_t base = MOM_I386_BRIDGE_HEAP_BASE + heap_used;
    void *header = bridge_pointer(process, base, HEAP_HEADER, 1);
    if (!header) {
        set_guest_errno(process, ENOMEM);
        return 0;
    }
    uint32_t stored[] = {(uint32_t)size, (uint32_t)total, (uint32_t)base, 0};
    memcpy(header, stored, sizeof(stored));
    heap_used += total;
    return (uint32_t)(base + HEAP_HEADER);
}

static uint32_t *bridge_allocation(mom_process_t *process, uint64_t address) {
    int in_primary = address >= MOM_I386_BRIDGE_HEAP_BASE + 256 + HEAP_HEADER &&
                     address < MOM_I386_BRIDGE_HEAP_BASE + heap_used;
    int in_secondary = address >= MOM_I386_BRIDGE_HEAP2_BASE + 256 + HEAP_HEADER &&
                       address < MOM_I386_BRIDGE_HEAP2_BASE + heap2_used;
    if ((!in_primary && !in_secondary) || address % HEAP_ALIGN)
        return NULL;
    uint64_t region_base = in_primary ? MOM_I386_BRIDGE_HEAP_BASE : MOM_I386_BRIDGE_HEAP2_BASE;
    uint64_t region_used = in_primary ? heap_used : heap2_used;
    uint32_t base = address - HEAP_HEADER;
    uint32_t *header = bridge_pointer(process, base, HEAP_HEADER, 1);
    if (!header || !header[0] || header[2] != base ||
        header[1] < HEAP_HEADER + (uint64_t)header[0] || header[1] % HEAP_ALIGN ||
        (uint64_t)base + header[1] > region_base + region_used)
        return NULL;
    return header;
}

static void bridge_free(mom_process_t *process, uint64_t address) {
    uint32_t *header = bridge_allocation(process, address);
    if (!header) return;
    uint32_t base = header[2];
    size_t bin = heap_bin(header[1]);
    header[0] = 0;
    if ((uint64_t)base + header[1] == MOM_I386_BRIDGE_HEAP_BASE + heap_used) {
        heap_used -= header[1];
        return;
    }
    if ((uint64_t)base + header[1] == MOM_I386_BRIDGE_HEAP2_BASE + heap2_used) {
        heap2_used -= header[1];
        return;
    }
    if (bin < HEAP_BIN_COUNT) {
        header[3] = heap_bins[bin];
        heap_bins[bin] = base;
        heap_bin_used[bin / 64] |= 1ULL << (bin % 64);
        if (heap_bin_end <= bin) heap_bin_end = bin + 1;
    }
}

static uint32_t bridge_realloc(mom_process_t *process, uint64_t old_address,
                               size_t size) {
    if (!old_address) return bridge_malloc(process, size);
    if (!size) {
        bridge_free(process, old_address);
        return 0;
    }
    uint64_t address = (uint32_t)old_address;
    uint32_t *header = bridge_allocation(process, address);
    if (!header) {
        set_guest_errno(process, EINVAL);
        return 0;
    }
    /* Guests use all bytes advertised by malloc_size, including alignment slack. */
    uint32_t old_size = header[1] - HEAP_HEADER;
    if (size <= old_size) {
        header[0] = size;
        return address;
    }
    uint32_t replacement = bridge_malloc(process, size);
    if (!replacement) return 0;
    size_t copy = old_size;
    if (copy) {
        void *destination = bridge_pointer(process, replacement, copy, 1);
        const void *source = bridge_pointer(process, address, copy, 0);
        if (!destination || !source) {
            set_guest_errno(process, EFAULT);
            return 0;
        }
        memcpy(destination, source, copy);
    }
    bridge_free(process, old_address);
    return replacement;
}

static char *guest_string_copy(mom_process_t *process, uint64_t address,
                               size_t *length_out) {
    if (!address) return NULL;
    /* The i386 window is contiguous. Validate each page before scanning it,
     * shrinking the last probe for mappings ending inside a page. */
    const char *first = NULL;
    for (size_t length = 0; length < STRING_LIMIT;) {
        if (address > UINT32_MAX - length) return NULL;
        uint64_t pos = address + length;
        size_t bytes = 4096 - (pos & 4095);
        if (bytes > STRING_LIMIT - length) bytes = STRING_LIMIT - length;
        const char *chunk;
        while (!(chunk = bridge_pointer(process, pos, bytes, 0))) {
            if (bytes == 1) return NULL;
            bytes /= 2;
        }
        if (!first) first = chunk;
        const char *end = memchr(chunk, 0, bytes);
        if (end) {
            length += end - chunk;
            char *copy = malloc(length + 1);
            if (!copy) return NULL;
            memcpy(copy, first, length + 1);
            if (length_out) *length_out = length;
            return copy;
        }
        length += bytes;
    }
    return NULL;
}

static int number_layout(int guest_type, CFNumberType *host_type,
                         size_t *size) {
    switch (guest_type) {
    case kCFNumberSInt8Type:
    case kCFNumberCharType:
        *host_type = kCFNumberSInt8Type;
        *size = 1;
        return 1;
    case kCFNumberSInt16Type:
    case kCFNumberShortType:
        *host_type = kCFNumberSInt16Type;
        *size = 2;
        return 1;
    case kCFNumberSInt32Type:
    case kCFNumberIntType:
    case kCFNumberLongType: /* i386 long */
    case kCFNumberCFIndexType:
    case kCFNumberNSIntegerType:
        *host_type = kCFNumberSInt32Type;
        *size = 4;
        return 1;
    case kCFNumberSInt64Type:
    case kCFNumberLongLongType:
        *host_type = kCFNumberSInt64Type;
        *size = 8;
        return 1;
    case kCFNumberFloat32Type:
    case kCFNumberFloatType:
    case kCFNumberCGFloatType: /* i386 CGFloat is float */
        *host_type = kCFNumberFloat32Type;
        *size = 4;
        return 1;
    case kCFNumberFloat64Type:
    case kCFNumberDoubleType:
        *host_type = kCFNumberFloat64Type;
        *size = 8;
        return 1;
    default:
        return 0;
    }
}

static uint64_t copy_out(mom_process_t *process, uint64_t address,
                         const char *source, size_t size) {
    if (!address) return 0;
    void *destination = bridge_pointer(process, address, size, 1);
    if (!destination) return 0;
    memcpy(destination, source, size);
    return address;
}

static int64_t bridge_strlcpy(mom_process_t *process, uint64_t dst,
                              uint64_t src_addr, uint64_t size_arg) {
    size_t source_length = 0;
    char *source = guest_string_copy(process, src_addr, &source_length);
    if (!source) return 0;
    size_t size = (uint32_t)size_arg;
    if (size) {
        size_t copy = source_length < size - 1 ? source_length : size - 1;
        char *destination = bridge_pointer(process, dst, copy + 1, 1);
        if (destination) {
            memcpy(destination, source, copy);
            destination[copy] = '\0';
        }
    }
    free(source);
    return (int32_t)source_length;
}

static int64_t bridge_strlcat(mom_process_t *process, uint64_t dst,
                              uint64_t src_addr, uint64_t size_arg) {
    size_t source_length = 0;
    char *source = guest_string_copy(process, src_addr, &source_length);
    if (!source) return 0;
    size_t size = (uint32_t)size_arg;
    size_t dst_length = 0;
    while (dst_length < size) {
        char *p = bridge_pointer(process, dst + dst_length, 1, 0);
        if (!p || !*p) break;
        dst_length++;
    }
    if (dst_length == size) {
        free(source);
        return (int32_t)(size + source_length);
    }
    size_t room = size - dst_length - 1;
    size_t copy = source_length < room ? source_length : room;
    char *destination = bridge_pointer(process, dst + dst_length, copy + 1, 1);
    if (destination) {
        memcpy(destination, source, copy);
        destination[copy] = '\0';
    }
    free(source);
    return (int32_t)(dst_length + source_length);
}

static int64_t bridge_strtol(mom_process_t *process, const uint64_t args[8],
                             int unsigned_result) {
    size_t length = 0;
    char *source = guest_string_copy(process, args[0], &length);
    if (!source) return 0;
    char *end = NULL;
    int64_t result = unsigned_result
                         ? (int64_t)(uint32_t)strtoul(source, &end,
                                                      (int32_t)args[2])
                         : (int64_t)strtol(source, &end, (int32_t)args[2]);
    if (args[1] && end) {
        uint32_t end_address =
            (uint32_t)args[0] + (uint32_t)(end - source);
        copy_out(process, args[1], (const char *)&end_address,
                 sizeof(end_address));
    }
    free(source);
    return result;
}

/* i386 va_list is a cursor over four-byte-aligned guest stack words.
 * Decode one conversion at a time; never pass guest pointers to libc. */
static const wchar_t *wide_input(mom_process_t *process, uint64_t address, size_t limit);

static int format_i386(mom_process_t *process, char *out, size_t capacity,
                       const char *fmt, uint64_t cursor) {
    size_t length = 0;
    while (*fmt) {
        if (length >= STRING_LIMIT) return -1;
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') fmt++;
            if (length + 1 < capacity) out[length] = *fmt;
            length++;
            fmt++;
            continue;
        }
        const char *start = fmt++;
        fmt += strspn(fmt, "-+ #0");
        for (int part = 0; part < 2; part++) {
            if (part) {
                if (*fmt != '.') break;
                fmt++;
            }
            unsigned width = 0;
            while (isdigit((unsigned char)*fmt)) {
                width = width * 10 + (*fmt++ - '0');
                if (width > STRING_LIMIT) return -1;
            }
        }
        char spec[48];
        size_t n = fmt - start;
        if (n > sizeof(spec) - 4) return -1;
        memcpy(spec, start, n);
        int wide = 0, modifier = 0;
        if (*fmt && strchr("lhztj", *fmt)) {
            modifier = *fmt++;
            wide = modifier == 'j' || (modifier == 'l' && *fmt == 'l');
            if (modifier == 'h') spec[n++] = 'h';
            if ((*fmt == 'h' || *fmt == 'l') && *fmt == modifier) {
                if (*fmt == 'h') spec[n++] = 'h';
                fmt++;
            }
        }
        char conversion = *fmt++;
        if (!conversion || !strchr("diouxXcspfeEgGaAF", conversion)) return -1;
        int floating = strchr("feEgGaAF", conversion) != NULL;
        int wide_string = modifier == 'l' && !wide && conversion == 's';
        if (wide_string) spec[n++] = 'l';
        else if (modifier && (strchr("csp", conversion) || floating)) return -1;
        if (wide) {
            spec[n++] = 'l';
            spec[n++] = 'l';
        }
        spec[n++] = conversion;
        spec[n] = 0;
        size_t size = floating || wide ? 8 : 4;
        uint64_t bits = 0;
        if (mom_process_read(process, cursor, &bits, size) != MRC_OK) return -1;
        cursor += size;
        size_t room = length < capacity ? capacity - length : 0;
        char *dst = room ? out + length : NULL;
        int count;
        if (wide_string) {
            const wchar_t *text = wide_input(process, bits, STRING_LIMIT);
            if (!text) return -1;
            count = snprintf(dst, room, spec, text);
        } else if (conversion == 's') {
            char *text = bits ? guest_string_copy(process, bits, NULL) : NULL;
            if (bits && !text) return -1;
            count = snprintf(dst, room, spec, text ? text : "(null)");
            free(text);
        } else if (conversion == 'p') {
            count = snprintf(dst, room, spec, (void *)(uintptr_t)bits);
        } else if (floating) {
            double value;
            memcpy(&value, &bits, 8);
            count = snprintf(dst, room, spec, value);
        } else if (strchr("dic", conversion)) {
            count = wide ? snprintf(dst, room, spec, (long long)bits)
                         : snprintf(dst, room, spec, (int32_t)bits);
        } else {
            count = wide ? snprintf(dst, room, spec, (unsigned long long)bits)
                         : snprintf(dst, room, spec, (uint32_t)bits);
        }
        if (count < 0) return -1;
        length += count;
    }
    if (capacity) out[length < capacity ? length : capacity - 1] = 0;
    return length <= STRING_LIMIT ? (int)length : -1;
}

/* Legacy libstdc++ string: data pointer preceded by a 12-byte _Rep.
 * Deep copies keep the reference count at zero (one owner). */
static char *string_data(mom_process_t *process, uint32_t object, uint32_t *length) {
    uint32_t data;
    if (mom_process_read(process, object, &data, 4) != MRC_OK || data < 12 ||
        mom_process_read(process, data - 12, length, 4) != MRC_OK ||
        *length > STRING_LIMIT)
        return NULL;
    return bridge_pointer(process, data, *length + 1, 0);
}

static uint32_t legacy_string(mom_process_t *process, uint64_t op,
                              const uint64_t args[8]) {
    uint32_t object = args[0], prefix = 0, extra = 0;
    char *old = NULL, *src = NULL;
    if (op >= STRING_APPEND && op <= STRING_RESERVE) {
        old = string_data(process, object, &prefix);
        if (!old) return 0;
    }
    if (op == STRING_COPY || op == STRING_ASSIGN || op == STRING_APPEND) {
        src = string_data(process, args[1], &extra);
        if (!src) return 0;
    } else if (op == STRING_APPEND_BYTES) {
        extra = args[2];
        src = bridge_pointer(process, args[1], extra, 0);
        if (!src && extra) return 0;
    } else if (op == STRING_APPEND_CHARS) {
        extra = args[1];
    } else if (op == STRING_INIT) {
        size_t n = 0;
        src = guest_string_copy(process, args[1], &n);
        if (!src) return 0;
        extra = n;
    }
    uint64_t length = (uint64_t)prefix + extra;
    uint64_t capacity = op == STRING_RESERVE && args[1] > length ? args[1] : length;
    uint32_t data = EMPTY_STRING_REP + 12;
    if (capacity) {
        uint32_t rep = capacity <= STRING_LIMIT ? bridge_malloc(process, capacity + 13) : 0;
        uint32_t *header = bridge_pointer(process, rep, capacity + 13, 1);
        if (!header) {
            if (op == STRING_INIT) free(src);
            return 0;
        }
        header[0] = length;
        header[1] = capacity;
        header[2] = 0;
        char *dst = (char *)(header + 3);
        if (prefix) memcpy(dst, old, prefix);
        if (extra && src) memcpy(dst + prefix, src, extra);
        else if (extra) memset(dst + prefix, (unsigned char)args[2], extra);
        dst[length] = 0;
        data = rep + 12;
    }
    if (op == STRING_INIT) free(src);
    return mom_process_write(process, object, &data, 4) == MRC_OK ? object : 0;
}

void mom_i386_dlerror_set(mom_process_t *process, const char *name) {
    guest_thread_t *t = &threads[current_thread];
    t->dlerror = 0;
    if (!name) return;
    char message[512];
    snprintf(message, sizeof(message), "MOM could not resolve %.470s", name);
    size_t size = strlen(message) + 1;
    t->dlerror = copy_out(process, bridge_malloc(process, size), message, size);
}

static const wchar_t *wide_input(mom_process_t *process, uint64_t address, size_t limit) {
    _Static_assert(sizeof(wchar_t) == 4, "Darwin wide characters are 32 bits");
    if (!address || (address & 3)) return NULL;
    size_t maximum = MIN(limit, STRING_LIMIT);
    for (size_t i = 0; i < maximum;) {
        uint64_t pos = address + 4 * i;
        if (pos > UINT32_MAX) return NULL;
        size_t count = MIN(maximum - i, (4096 - (pos & 4095)) / 4);
        const wchar_t *chunk;
        while (!(chunk = bridge_pointer(process, pos, 4 * count, 0))) {
            if (count == 1) return NULL;
            count /= 2;
        }
        const wchar_t *nul = wmemchr(chunk, 0, count);
        if (nul) return bridge_pointer(process, address, 4 * (i + (nul - chunk) + 1), 0);
        i += count;
    }
    return limit < STRING_LIMIT ? bridge_pointer(process, address, 4*limit, 0) : NULL;
}

static uint64_t wall_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static uint32_t schedule_thread(mom_process_t *process, uint32_t sp, int result) {
    guest_thread_t *self = &threads[current_thread];
    self->sp = sp;
    if (mom_process_write(process, sp, &result, 4) != MRC_OK) return 0;
    for (;;) {
        uint64_t earliest = UINT64_MAX;
        for (unsigned n = 1; n <= THREAD_LIMIT; n++) {
            unsigned id = (current_thread + n) % THREAD_LIMIT;
            guest_thread_t *t = &threads[id];
            if (t->state == WAIT_DELAY) {
                if (wall_ns() >= t->deadline) t->state = READY;
                else if (t->deadline < earliest) earliest = t->deadline;
            }
            if (t->state == WAIT_COND && t->deadline) {
                if (wall_ns() >= t->deadline) {
                    int error = ETIMEDOUT;
                    mom_process_write(process, t->sp, &error, 4);
                    t->state = WAIT_LOCK;
                } else if (t->deadline < earliest) earliest = t->deadline;
            }
            if (t->state == WAIT_MP) {
                uint32_t *header = bridge_allocation(process, t->condition);
                uint32_t *state = header && header[0] == 16 ? header + 4 : NULL;
                int error = 0;
                if (!state || state[0] != t->mutex) error = paramErr;
                else if (state[0] == 0x4d500001 && state[2]) {
                    if (t->result_ptr) mom_process_write(process, t->result_ptr, state + 2, 4);
                    state[2]--;
                }
                else if (state[0] == 0x4d500000 && !state[2]) {
                    state[2] = 1;
                    state[3] = id;
                } else if (wall_ns() >= t->deadline) error = kMPTimeoutErr;
                else {
                    if (t->deadline < earliest) earliest = t->deadline;
                    continue;
                }
                mom_process_write(process, t->sp, &error, 4);
                t->state = READY;
            }
            if (t->state == WAIT_LOCK) {
                uint32_t *lock = bridge_pointer(process, t->mutex, 16, 1);
                if (!lock || lock[2]) continue;
                lock[2] = 1;
                lock[3] = id;
                t->state = READY;
            }
            if (t->state == WAIT_JOIN && threads[t->join].state == FINISHED) {
                guest_thread_t *child = &threads[t->join];
                if (t->result_ptr)
                    mom_process_write(process, t->result_ptr, &child->result, 4);
                child->state = UNUSED;
                t->state = READY;
            }
            if (t->state != READY) continue;
            current_thread = id;
            return t->sp;
        }
        if (earliest == UINT64_MAX) {
            if (self->state == FINISHED || self->state == UNUSED) return 0;
            self->state = READY;
            int error = EDEADLK;
            mom_process_write(process, sp, &error, 4);
            return sp;
        }
        uint64_t now = wall_ns();
        if (now < earliest) {
            uint64_t delay = (earliest - now) / 1000;
            usleep(delay > 100000 ? 100000 : (useconds_t)delay);
        }
    }
}

static GLuint carbon_default_fbo;
static uint32_t carbon_current_gl;

static GLenum guest_gl_buffer(GLenum buffer, GLenum binding) {
    if (carbon_default_fbo && (buffer == GL_BACK || buffer == GL_FRONT)) {
        GLint current;
        glGetIntegerv(binding, &current);
        if (current == carbon_default_fbo) return GL_COLOR_ATTACHMENT0_EXT;
    }
    return buffer;
}

#include "i386_gl.inc"
#ifdef MOM_HOST_SDL2
#include "i386_sdl.inc"
#endif

/* Old Objective-C class references and selectors are guest C strings.
 * Dispatch only known signatures; no guest-selected host IMP calls. */
static uint32_t objc_message(mom_process_t *process, const uint64_t a[8],
                             const char *selector) {
    size_t slot = 0;
    int known = find_handle(process, a[0], &slot);
    if (!known && !strcmp(selector, "alloc")) {
        char *name = guest_string_copy(process, a[0], NULL);
        if (!name) return 0;
        slot = free_handle_slot();
        id obj = nil;
        if (slot < HANDLE_COUNT) {
            if (!strcmp(name, "NSAutoreleasePool")) obj = [NSAutoreleasePool alloc];
            if (!strcmp(name, "NSOpenGLPixelFormat")) obj = [NSOpenGLPixelFormat alloc];
            if (!strcmp(name, "NSOpenGLContext")) obj = [NSOpenGLContext alloc];
        }
        free(name);
        if (!obj) return 0;
        handles[slot] = (bridge_handle_t){HANDLE_OBJC, obj};
        return handle_token(process, slot);
    }
    if (!known || handles[slot].kind != HANDLE_OBJC) return 0;
    id obj = (id)handles[slot].object;
    if (!strcmp(selector, "release")) {
        handles[slot] = (bridge_handle_t){0};
        [obj release];
        return 0;
    }
    if (!strcmp(selector, "init") && [obj isKindOfClass:[NSAutoreleasePool class]]) {
        obj = [obj init];
    } else if (!strcmp(selector, "initWithAttributes:") &&
               [obj isKindOfClass:[NSOpenGLPixelFormat class]]) {
        NSOpenGLPixelFormatAttribute attrs[130] = {0};
        for (unsigned i = 0; i < 128; i++) {
            if (mom_process_read(process, a[2] + 4 * i, &attrs[i], 4) != MRC_OK)
                return 0;
            if (!attrs[i]) break;
            switch (attrs[i]) {
            case 7: case 8: case 11: case 12: case 13: case 14: case 55:
            case 56: case 70: case 84: case 99:
                i++;
                if (mom_process_read(process, a[2] + 4 * i, &attrs[i], 4) != MRC_OK)
                    return 0;
            }
        }
        obj = [(NSOpenGLPixelFormat *)obj initWithAttributes:attrs];
    } else if (!strcmp(selector, "initWithFormat:shareContext:") &&
               [obj isKindOfClass:[NSOpenGLContext class]]) {
        size_t fmt;
        if (a[3] || !find_handle(process, a[2], &fmt) ||
            handles[fmt].kind != HANDLE_OBJC ||
            ![(id)handles[fmt].object isKindOfClass:[NSOpenGLPixelFormat class]])
            return 0;
        obj = [(NSOpenGLContext *)obj initWithFormat:handles[fmt].object shareContext:nil];
    } else if (!strcmp(selector, "makeCurrentContext") &&
               [obj isKindOfClass:[NSOpenGLContext class]]) {
        [(NSOpenGLContext *)obj makeCurrentContext];
        return 0;
    } else {
        return 0;
    }
    handles[slot] = (bridge_handle_t){obj ? HANDLE_OBJC : HANDLE_FREE, obj};
    return obj ? a[0] : 0;
}

/* Darwin i386 Itanium ABI. Only inspect guest metadata, never pass guest
 * vtables or C++ objects to the host runtime. */
typedef struct {
    uint32_t source, source_type, target_type, result;
    unsigned remaining;
    int source_found, ambiguous;
} cast_search_t;

static int same_type(mom_process_t *process, uint32_t a, uint32_t b) {
    if (a == b) return 1;
    uint32_t x, y;
    if (mom_process_read(process, a + 4ULL, &x, 4) != MRC_OK ||
        mom_process_read(process, b + 4ULL, &y, 4) != MRC_OK || !x || !y) return 0;
    if (x == y) return 1;
    char *left = guest_string_copy(process, x, NULL);
    char *right = guest_string_copy(process, y, NULL);
    int equal = left && right && !strcmp(left, right);
    free(left);
    free(right);
    return equal;
}

static int visit_public_bases(mom_process_t *process, cast_search_t *search,
                              uint32_t type, uint32_t object, unsigned depth) {
    uint32_t vtable;
    if (!type || !object || depth > 64 || !search->remaining ||
        mom_process_read(process, type, &vtable, 4) != MRC_OK) return 0;
    search->remaining--;
    if (object == search->source && same_type(process, type, search->source_type))
        search->source_found = 1;
    if (same_type(process, type, search->target_type)) {
        if (search->result && search->result != object) search->ambiguous = 1;
        search->result = object;
    }
    uint32_t kind = vtable - stub_base(process) - 8;
    if (kind == RTTI_CLASS) return 1;
    if (kind == RTTI_SINGLE) {
        uint32_t parent;
        return mom_process_read(process, type + 8ULL, &parent, 4) == MRC_OK &&
               visit_public_bases(process, search, parent, object, depth + 1);
    }
    uint32_t count;
    if (kind != RTTI_MULTIPLE ||
        mom_process_read(process, type + 12ULL, &count, 4) != MRC_OK || count > 256)
        return 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t entry[2];
        if (mom_process_read(process, type + 16ULL + i * 8, entry, 8) != MRC_OK)
            return 0;
        if (!(entry[1] & 2)) continue; /* private or protected */
        int32_t offset = (int32_t)entry[1] >> 8;
        if (entry[1] & 1) {
            uint32_t ptr;
            if (mom_process_read(process, object, &ptr, 4) != MRC_OK ||
                mom_process_read(process, (int64_t)ptr + offset, &offset, 4) != MRC_OK)
                return 0;
        }
        int64_t parent = (int64_t)object + offset;
        if (parent <= 0 || parent > UINT32_MAX ||
            !visit_public_bases(process, search, entry[0], parent, depth + 1)) return 0;
    }
    return 1;
}

static uint32_t guest_dynamic_cast(mom_process_t *process, const uint64_t args[8]) {
    uint32_t ptr, header[2];
    if (!args[0] || !args[1] || !args[2] ||
        mom_process_read(process, args[0], &ptr, 4) != MRC_OK || ptr < 8 ||
        mom_process_read(process, ptr - 8, header, 8) != MRC_OK) return 0;
    int64_t top = (int64_t)args[0] + (int32_t)header[0];
    /* A nonnegative Itanium src2dst hint identifies a unique public
     * nonvirtual base. Check the dynamic type and offset-to-top first. */
    if (top > 0 && top <= UINT32_MAX && (int32_t)args[3] >= 0 &&
        top + (int32_t)args[3] == args[0] && header[1] == args[2])
        return (uint32_t)top;
    cast_search_t search = {.source = args[0], .source_type = args[1],
                            .target_type = args[2], .remaining = 1024};
    if (top <= 0 || top > UINT32_MAX ||
        !visit_public_bases(process, &search, header[1], top, 0) ||
        !search.source_found || search.ambiguous) return 0;
    return search.result;
}

#include "i386_files.inc"
#include "i386_string.inc"
#include "i386_fonts.inc"
#include "i386_audio.inc"
#ifdef MOM_HOST_SDL2
#include "i386_carbon.inc"
#endif

/* RIPEMD160 contexts are plain guest buffers; delegate to the host
 * libcrypto (LibreSSL in the dyld cache) through the guest window. */
static int64_t ripemd_call(mom_process_t *process, unsigned op, const uint64_t args[8]) {
    static int (*host_init)(void *);
    static int (*host_update)(void *, const void *, size_t);
    static int (*host_final)(unsigned char *, void *);
    static unsigned char *(*host_one)(const unsigned char *, size_t, unsigned char *);
    static int tried;
    if (!tried) {
        tried = 1;
        void *lib = dlopen("/usr/lib/libcrypto.dylib", RTLD_NOW);
        if (lib) {
            host_init = dlsym(lib, "RIPEMD160_Init");
            host_update = dlsym(lib, "RIPEMD160_Update");
            host_final = dlsym(lib, "RIPEMD160_Final");
            host_one = dlsym(lib, "RIPEMD160");
        }
    }
    switch (op) {
    case RIPEMD_INIT: {
        void *ctx = bridge_pointer(process, args[0], 128, 1);
        return ctx && host_init ? host_init(ctx) : 0;
    }
    case RIPEMD_UPDATE: {
        void *ctx = bridge_pointer(process, args[0], 128, 1);
        const void *data = bridge_pointer(process, args[1], args[2], 0);
        return ctx && data && host_update ? host_update(ctx, data, args[2]) : 0;
    }
    case RIPEMD_FINAL: {
        unsigned char *md = bridge_pointer(process, args[0], 20, 1);
        void *ctx = bridge_pointer(process, args[1], 128, 1);
        return md && ctx && host_final ? host_final(md, ctx) : 0;
    }
    default: {
        const unsigned char *data = bridge_pointer(process, args[0], args[1], 0);
        unsigned char *md = bridge_pointer(process, args[2], 20, 1);
        if (!data || !md || !host_one) return 0;
        host_one(data, args[1], md);
        return (int64_t)args[2];
    }
    }
}

/* Legacy dyld _dyld_func_lookup() and the crt1 module initializer runner.
 * The guest __dyld word 1 points at a DYLD_FUNC_LOOKUP thunk; crt1 asks
 * for "__dyld_make_delayed_module_initializer_calls" (run every
 * __mod_init_func entry) and "__dyld_mod_term_funcs" (registered with
 * atexit), then calls the returned guest stub. MOD_NEXT feeds that stub
 * one entry at a time so each initializer runs on the guest CPU with the
 * guest stack/TLS, in crt1 order. Terminators run in reverse. */
static int64_t dyld_legacy_call(mom_process_t *process, unsigned op,
                                const uint64_t args[8]) {
    if (op == MOD_NEXT) {
        if (args[0]) { /* mode 1: terminators, reverse order */
            if (!mod_term_next) return 0;
            return mod_term_funcs[--mod_term_next];
        }
        if (mod_init_next >= mod_init_count) return 0;
        uint32_t func = mod_init_funcs[mod_init_next++];
        MRC_LOGD("mom", "mod_init %zu at %#x", mod_init_next - 1, func);
        return func;
    }
    char *name = guest_string_copy(process, args[0], NULL);
    uint64_t base = stub_base(process);
    uint32_t impl = 0;
    if (name && base) {
        if (!strcmp(name, "__dyld_make_delayed_module_initializer_calls"))
            impl = (uint32_t)(base + MOD_RUN_OFFSET);
        else if (!strcmp(name, "__dyld_mod_term_funcs"))
            impl = (uint32_t)(base + MOD_RUN_OFFSET + 4);
    }
    MRC_LOGD("mom", "dyld_func_lookup %s -> %#x", name ? name : "(null)", impl);
    if (args[1]) mom_process_write(process, args[1], &impl, 4);
    free(name);
    return impl != 0;
}

/* Minimal ATS/ATSU over CoreText, for COSXFont (Source games). Guest
 * style/layouts are bridge blocks whose first words are a magic and a
 * 1-based index into the host tables below. ATSFontRef is a UInt32 id. */
#define ATS_MAGIC 0x41545355u /* "ATSU" */
static struct {
    CFStringRef name;
    CTFontRef font;
} ats_font_cache[128];
static size_t ats_font_count;
static struct {
    int font; /* 0-based cache index, -1 = unset */
    double size;
} ats_styles[64];
static struct {
    CFMutableStringRef text;
    int style; /* 0-based ats_styles index, -1 = unset */
    uint32_t glyph_array;
} ats_layouts[64];

static CTFontRef ats_font_by_id(uint32_t id) {
    return id && id <= ats_font_count ? ats_font_cache[id - 1].font : NULL;
}

static void ats_ensure_init(void) {
    static int done;
    if (done) return;
    done = 1;
    for (size_t i = 0; i < sizeof(ats_styles) / sizeof(ats_styles[0]); ++i)
        ats_styles[i].font = -1;
    for (size_t i = 0; i < sizeof(ats_layouts) / sizeof(ats_layouts[0]); ++i)
        ats_layouts[i].style = -1;
}

static uint32_t ats_find_font(mom_process_t *process, uint64_t name_token, int by_ps) {
    CFStringRef name = guest_string(process, name_token);
    if (!name) return 0;
    for (size_t i = 0; i < ats_font_count; ++i)
        if (CFEqual(ats_font_cache[i].name, name)) return (uint32_t)i + 1;
    CTFontRef font = CTFontCreateWithName(name, 12, NULL);
    int usable = font != NULL;
    if (usable && by_ps) {
        CFStringRef ps = CTFontCopyPostScriptName(font);
        usable = ps && CFEqual(ps, name);
        if (ps) CFRelease(ps);
    }
    if (!usable) {
        if (font) CFRelease(font);
        font = NULL;
        CTFontCollectionRef all = CTFontCollectionCreateFromAvailableFonts(NULL);
        if (all) {
            CFArrayRef descs = CTFontCollectionCreateMatchingFontDescriptorsForFamily(all, name, NULL);
            if (descs && CFArrayGetCount(descs)) {
                CTFontDescriptorRef desc = (CTFontDescriptorRef)CFArrayGetValueAtIndex(descs, 0);
                font = CTFontCreateWithFontDescriptor(desc, 12, NULL);
            }
            if (descs) CFRelease(descs);
            CFRelease(all);
        }
    }
    if (!font) font = CTFontCreateWithName(CFSTR("Helvetica"), 12, NULL);
    if (!font || ats_font_count >= sizeof(ats_font_cache) / sizeof(ats_font_cache[0])) {
        if (font) CFRelease(font);
        return 0;
    }
    ats_font_cache[ats_font_count].name = CFRetain(name);
    ats_font_cache[ats_font_count].font = font;
    return (uint32_t)++ats_font_count;
}

static int32_t ats_fixed(double v) { return (int32_t)lround(v * 65536.0); }

static uint32_t ats_token(mom_process_t *process, uint64_t token, int *index) {
    uint32_t words[2];
    if (!token || mom_process_read(process, token, words, sizeof(words)) ||
        words[0] != ATS_MAGIC || !words[1])
        return 0;
    *index = (int)words[1] - 1;
    return token;
}

static uint32_t ats_new_token(mom_process_t *process, int index) {
    uint32_t block = bridge_malloc(process, 16);
    if (!block) return 0;
    uint32_t words[2] = {ATS_MAGIC, (uint32_t)index + 1};
    if (mom_process_write(process, block, words, sizeof(words))) {
        bridge_free(process, block);
        return 0;
    }
    return block;
}

static void ats_write_font_metrics(mom_process_t *process, CTFontRef font, uint64_t addr) {
    double size = CTFontGetSize(font);
    if (size <= 0) size = 12;
    UniChar chars[95];
    CGGlyph glyphs[95];
    CGSize advances[95];
    CGRect rects[95];
    for (int i = 0; i < 95; ++i) chars[i] = (UniChar)(32 + i);
    CTFontGetGlyphsForCharacters(font, chars, glyphs, 95);
    CTFontGetAdvancesForGlyphs(font, kCTFontHorizontalOrientation, glyphs, advances, 95);
    CTFontGetBoundingRectsForGlyphs(font, kCTFontHorizontalOrientation, glyphs, rects, 95);
    double avg = 0, max = 0, min_lsb = 1e9, min_rsb = 1e9;
    for (int i = 0; i < 95; ++i) {
        if (chars[i] >= 'a' && chars[i] <= 'z') avg += advances[i].width;
        if (advances[i].width > max) max = advances[i].width;
        if (chars[i] != ' ') {
            if (rects[i].origin.x < min_lsb) min_lsb = rects[i].origin.x;
            double rsb = advances[i].width - (rects[i].origin.x + rects[i].size.width);
            if (rsb < min_rsb) min_rsb = rsb;
        }
    }
    avg /= 26;
    if (min_lsb > 1e8) min_lsb = 0;
    if (min_rsb > 1e8) min_rsb = 0;
    double values[] = {
        CTFontGetAscent(font), CTFontGetDescent(font), CTFontGetLeading(font),
        avg, max, min_lsb, min_rsb, 0, 0, CTFontGetCapHeight(font),
        CTFontGetXHeight(font),
        (CTFontGetSymbolicTraits(font) & kCTFontItalicTrait) ? -12 : 0,
        CTFontGetUnderlinePosition(font), CTFontGetUnderlineThickness(font)
    };
    uint32_t words[14] = {0};
    for (int i = 0; i < 13; ++i) {
        float f = (float)(values[i] / size);
        memcpy(&words[i + 1], &f, 4);
    }
    mom_process_write(process, addr, words, sizeof(words));
}

/* Guest bitmap contexts created with NULL data; GetData copies the pixels
 * into a cached guest buffer the guest can read. */
static struct {
    CGContextRef ctx;
    uint32_t data;
} cg_bitmaps[32];

static CGContextRef guest_context(mom_process_t *process, uint64_t token) {
    CFTypeRef object = guest_object(process, token);
    return object && CFGetTypeID(object) == CGContextGetTypeID()
               ? (CGContextRef)object
               : NULL;
}

static void cg_release_handle(mom_process_t *process, uint64_t token) {
    size_t index = 0;
    if (find_handle(process, token, &index) && handles[index].kind == HANDLE_CF) {
        matching_dicts[index] = NULL;
        handles[index].kind = HANDLE_FREE;
        handles[index].object = NULL;
    }
}

/* Darwin i386 struct tm: nine ints, long gmtoff at 36, const char* zone at 40. */
static int write_guest_tm(mom_process_t *p, uint64_t addr, const struct tm *tm) {
    int32_t fields[9] = {tm->tm_sec, tm->tm_min, tm->tm_hour, tm->tm_mday,
                         tm->tm_mon, tm->tm_year, tm->tm_wday, tm->tm_yday,
                         tm->tm_isdst};
    if (mom_process_write(p, addr, fields, sizeof(fields))) return -1;
    int32_t gmtoff = (int32_t)tm->tm_gmtoff;
    if (mom_process_write(p, addr + 36, &gmtoff, 4)) return -1;
    uint32_t zone = 0;
    if (tm->tm_zone) {
        size_t len = strlen(tm->tm_zone) + 1;
        zone = dummy_storage(p, tm->tm_zone, len, NULL);
        if (zone) mom_process_write(p, zone, tm->tm_zone, len);
    }
    return mom_process_write(p, addr + 40, &zone, 4) ? -1 : 0;
}

#include "i386_source_shaders.inc"

static int64_t framework_dispatch(mom_process_t *process,
                                mom_personality_t *personality,
                                uint64_t operation, const uint64_t args[8]) {
    uint64_t base = stub_base(process);
    if (!base) return -ENOSYS;
    uint64_t op = operation - MOM_I386_FRAMEWORK_FIRST_OP;
    if (op == TF2_SHADER) return source_shader_call(process, args);
    {
        static int framework_trace = -1;
        if (framework_trace < 0)
            framework_trace = getenv("MOM_FRAMEWORK_TRACE") != NULL;
        if (framework_trace && op < CALL_COUNT)
            fprintf(stderr, "[fw] %s (%#llx %#llx %#llx %#llx)\n",
                    calls[op].name ? calls[op].name : "(null)",
                    (unsigned long long)args[0], (unsigned long long)args[1],
                    (unsigned long long)args[2], (unsigned long long)args[3]);
    }
    if (op == DYLD_FUNC_LOOKUP || op == MOD_NEXT)
        return dyld_legacy_call(process, op, args);
    if (op >= FONT_CREATE && op <= OSX_FONT_KERN) return source_font_call(process, op, args);
#ifdef MOM_HOST_SDL2
    if (op == AQ_POLL && sound_device && !current_thread) {
        uint32_t callback = sound_poll(process, args[0]);
        if (callback) return callback;
    }
#endif
    if (op >= AQ_NEW && op <= AQ_POLL) return audio_queue_call(process, op, args);
    if (op >= RIPEMD_INIT && op <= RIPEMD_ONE) return ripemd_call(process, op, args);
#ifdef MOM_HOST_SDL2
    if (op >= QD_ADD_PT && op < CARBON_END) return carbon_call(process, op, args);
#endif
    if (op >= STEAM_INIT && op <= STEAM_TRY_CATCH) {
        void *fn = steam_functions[op - STEAM_INIT];
        if (!fn) return 0;
        if (op == STEAM_INIT) {
            int initialized = ((bool (*)(void))fn)();
            MRC_LOGD("mom", "SteamAPI_InitSafe = %d", initialized);
            return initialized;
        }
        if (op == STEAM_INTERNAL_INIT) {
            /* Steamworks uses a double-NUL terminated interface version list. */
            char versions[8192] = {0}, error[1024] = {0};
            if (args[0]) {
                size_t i = 0;
                for (; i < sizeof(versions); i++) {
                    if (mom_process_read(process, args[0] + i, versions + i, 1) != MRC_OK)
                        return 1;
                    if (!versions[i] && (!i || !versions[i - 1])) break;
                }
                if (i == sizeof(versions)) return 1;
            }
            int rc = ((int (*)(const char *, char *))fn)(args[0] ? versions : NULL, error);
            if (args[1]) mom_process_write(process, args[1], error, sizeof(error));
            MRC_LOGD("mom", "SteamInternal_SteamAPI_Init = %d", rc);
            return rc;
        }
        if (op == STEAM_PIPE || op == STEAM_USER) return ((int32_t (*)(void))fn)();
        if (op == STEAM_APPID) ((void (*)(uint32_t))fn)(args[0]);
        else if (op == STEAM_TRY_CATCH) ((void (*)(bool))fn)(!!args[0]);
        else ((void (*)(void))fn)();
        return 0;
    }
    if (op >= HOST_glActiveTexture && op < GL_CALL_END)
        return gl_dispatch(process, op, args[0]);
#ifdef MOM_HOST_SDL2
    if (op >= HOST_SDL_Init && op < CALL_COUNT)
        return sdl_dispatch(process, op, args);
#endif
    static const uint8_t services[CALL_COUNT] = {
        [C_STAT] = MOM_FEX_HOST_STAT, [C_FSTAT] = MOM_FEX_HOST_FSTAT,
        [C_ACCESS] = MOM_FEX_HOST_ACCESS, [C_CHDIR] = MOM_FEX_HOST_CHDIR,
        [C_GETCWD] = MOM_FEX_HOST_GETCWD, [C_OPEN] = MOM_FEX_HOST_OPEN,
        [C_CLOSE] = MOM_FEX_HOST_CLOSE, [C_FCHMOD] = MOM_FEX_HOST_FCHMOD,
        [C_READ] = MOM_FEX_HOST_READ, [C_WRITE] = MOM_FEX_HOST_WRITE,
        [C_UNLINK] = MOM_FEX_HOST_UNLINK,
        [C_GETPID] = MOM_FEX_HOST_GETPID, [C_TIME] = MOM_FEX_HOST_TIME,
    };
    if (op < CALL_COUNT && services[op]) {
        mom_fex_syscall_result_t result = {0};
        mom_fex_host_service(process, personality, services[op], args,
                             calls[op].words, &result);
        int32_t value = (int32_t)result.value;
        if (value < 0) {
            set_guest_errno(process, -value);
            return op == C_GETCWD ? 0 : -1;
        }
        if (op == C_GETCWD) return args[0];
        return value;
    }
    switch (op) {
    case C_LOCALE: {
        int category = args[0];
        if (category < LC_ALL || category > LC_MESSAGES) return 0;
        static const int masks[] = {LC_ALL_MASK, LC_COLLATE_MASK, LC_CTYPE_MASK,
                                    LC_MONETARY_MASK, LC_NUMERIC_MASK, LC_TIME_MASK,
                                    LC_MESSAGES_MASK};
        if (args[1]) {
            char *name = guest_string_copy(process, args[1], NULL);
            if (!name) return 0;
            locale_t next = newlocale(masks[category], name, guest_locale);
            free(name);
            if (!next) return 0;
            guest_locale = next;
        }
        const char *name = querylocale(category == LC_ALL ? LC_CTYPE_MASK :
                                       masks[category], guest_locale);
        if (!name) return 0;
        size_t bytes = strlen(name) + 1;
        return copy_out(process, bridge_malloc(process, bytes), name, bytes);
    }
    case C_MBSTOWCS:
    case C_WCSTOMBS: {
        size_t size = (uint32_t)args[2];
        size_t bytes = op == C_MBSTOWCS ? size * 4 : size;
        if (args[0] && !size) return 0;
        void *dst = bridge_pointer(process, args[0], bytes, 1);
        if (args[0] && !dst) return -1;
        size_t count;
        if (op == C_MBSTOWCS) {
            char *text = guest_string_copy(process, args[1], NULL);
            if (!text) return -1;
            count = mbstowcs_l(dst, text, size, guest_locale);
            free(text);
        } else {
            const wchar_t *text = wide_input(process, args[1], STRING_LIMIT);
            if (!text) return -1;
            count = wcstombs_l(dst, text, size, guest_locale);
        }
        if (count == (size_t)-1) set_guest_errno(process, errno);
        return (int32_t)count;
    }
    case C_WCSTOD:
    case C_WCSTOL:
    case C_WCSTOLL: {
        const wchar_t *text = wide_input(process, args[0], STRING_LIMIT);
        wchar_t *end = NULL;
        double real = 0;
        long long integer = 0;
        errno = 0;
        if (!text) errno = EFAULT;
        else if (op == C_WCSTOD) real = wcstod(text, &end);
        else {
            integer = wcstoll(text, &end, (int32_t)args[2]);
            if (op == C_WCSTOL && (integer < INT32_MIN || integer > INT32_MAX)) {
                integer = integer < 0 ? INT32_MIN : INT32_MAX;
                errno = ERANGE;
            }
        }
        if (errno) set_guest_errno(process, errno);
        if (args[1] && end) {
            uint32_t stop = args[0] + (end - text) * sizeof(wchar_t);
            if (mom_process_write(process, args[1], &stop, 4) != MRC_OK)
                set_guest_errno(process, EFAULT);
        }
        if (op == C_WCSTOD) return return_double(process, real);
        return op == C_WCSTOLL ? return_u64(process, integer) : integer;
    }
    case C_WCSLEN:
    case C_WCSCHR:
    case C_WCSSTR:
    case C_WCSCOLL:
    case C_WCSCMP:
    case C_WCSNCMP: {
        size_t limit = op == C_WCSNCMP ? (uint32_t)args[2] : STRING_LIMIT;
        if (!limit) return 0;
        const wchar_t *a = wide_input(process, args[0], limit);
        if (!a) return 0;
        if (op == C_WCSLEN) return wcslen(a);
        if (op == C_WCSCHR) {
            const wchar_t *match = wcschr(a, args[1]);
            return match ? args[0] + (match - a) * 4 : 0;
        }
        const wchar_t *b = wide_input(process, args[1], limit);
        if (!b) return 0;
        if (op == C_WCSSTR) {
            const wchar_t *match = wcsstr(a, b);
            return match ? args[0] + (match - a) * 4 : 0;
        }
        return op == C_WCSCOLL ? wcscoll(a, b) : wcsncmp(a, b, limit);
    }
    case C_WCSCPY:
    case C_WCSNCPY:
    case C_WCSCAT:
    case C_WCSNCAT: {
        size_t limit = calls[op].words == 2 ? STRING_LIMIT : (uint32_t)args[2];
        if (!limit) return args[0];
        const wchar_t *src = wide_input(process, args[1], limit);
        if (!src) return 0;
        size_t count = wcsnlen(src, limit);
        uint64_t dst = args[0];
        if (op == C_WCSNCAT || op == C_WCSCAT) {
            const wchar_t *prefix = wide_input(process, dst, STRING_LIMIT);
            if (!prefix) return 0;
            dst += wcslen(prefix) * 4;
        }
        size_t bytes = (op == C_WCSNCPY ? limit : count + 1) * 4;
        uint8_t *out = bridge_pointer(process, dst, bytes, 1);
        if (!out) return 0;
        memmove(out, src, count * 4);
        memset(out + count * 4, 0, bytes - count * 4);
        return args[0];
    }
    case CONVERTER_NEW: {
        AudioStreamBasicDescription src, dst;
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT || !bridge_pointer(process, args[2], 4, 1) ||
            mom_process_read(process, args[0], &src, sizeof(src)) != MRC_OK ||
            mom_process_read(process, args[1], &dst, sizeof(dst)) != MRC_OK)
            return paramErr;
        AudioConverterRef converter = NULL;
        OSStatus rc = AudioConverterNew(&src, &dst, &converter);
        if (rc) return rc;
        handles[slot] = (bridge_handle_t){HANDLE_CONVERTER, converter};
        uint32_t token = handle_token(process, slot);
        mom_process_write(process, args[2], &token, 4);
        return 0;
    }
    case CONVERTER_FREE:
    case CONVERTER_SET: {
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_CONVERTER)
            return paramErr;
        AudioConverterRef converter = handles[slot].object;
        if (op == CONVERTER_FREE) {
            handles[slot] = (bridge_handle_t){0};
            return AudioConverterDispose(converter);
        }
        if (args[1] != kAudioConverterSampleRateConverterQuality &&
            args[1] != kAudioConverterCodecQuality &&
            args[1] != kAudioConverterEncodeBitRate &&
            args[1] != kAudioConverterPrimeMethod)
            return kAudioConverterErr_PropertyNotSupported;
        uint32_t value;
        if (args[2] != 4 || mom_process_read(process, args[3], &value, 4) != MRC_OK)
            return paramErr;
        return AudioConverterSetProperty(converter, args[1], 4, &value);
    }
    case AUDIO_HW_GET:
    case AUDIO_DEVICE_GET:
    case AUDIO_DEVICE_INFO:
    case AUDIO_OBJECT_GET: {
        AudioObjectID device = args[0];
        AudioObjectPropertyAddress address = {0, kAudioObjectPropertyScopeGlobal, 0};
        uint32_t size_ptr = args[4], data_ptr = args[5];
        if (op == AUDIO_HW_GET) {
            device = kAudioObjectSystemObject;
            address.mSelector = args[0];
            size_ptr = args[1];
            data_ptr = args[2];
        } else if (op == AUDIO_OBJECT_GET) {
            if (args[2] || mom_process_read(process, args[1], &address, sizeof(address)) != MRC_OK)
                return paramErr;
        } else {
            address.mSelector = args[3];
            address.mScope = args[2] ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput;
            address.mElement = args[1];
        }
        switch (address.mSelector) {
        case kAudioHardwarePropertyDefaultInputDevice:
        case kAudioHardwarePropertyDefaultOutputDevice:
        case kAudioHardwarePropertyDevices:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyBufferFrameSize:
        case kAudioDevicePropertyBufferFrameSizeRange:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyStreams:
        case kAudioDevicePropertyVolumeScalar:
        case kAudioDevicePropertyMute:
            break;
        default: return kAudioHardwareUnknownPropertyError;
        }
        UInt32 size = 0;
        OSStatus rc;
        if (op == AUDIO_DEVICE_INFO) {
            rc = AudioObjectGetPropertyDataSize(device, &address, 0, NULL, &size);
            Boolean writable = 0;
            if (!rc && data_ptr) {
                rc = AudioObjectIsPropertySettable(device, &address, &writable);
                if (mom_process_write(process, data_ptr, &writable, 1) != MRC_OK) return paramErr;
            }
        } else {
            if (mom_process_read(process, size_ptr, &size, 4) != MRC_OK || !size)
                return paramErr;
            void *data = bridge_pointer(process, data_ptr, size, 1);
            if (!data) return paramErr;
            rc = AudioObjectGetPropertyData(device, &address, 0, NULL, &size, data);
        }
        if (size_ptr && mom_process_write(process, size_ptr, &size, 4) != MRC_OK)
            return paramErr;
        return rc;
    }
    case AU_FIND: {
        AudioComponentDescription desc;
        if (mom_process_read(process, args[1], &desc, sizeof(desc)) != MRC_OK)
            return 0;
        AudioComponent prior = NULL;
        size_t slot = 0;
        if (args[0]) {
            if (!find_handle(process, args[0], &slot) ||
                handles[slot].kind != HANDLE_COMPONENT) return 0;
            prior = handles[slot].object;
        }
        AudioComponent component = AudioComponentFindNext(prior, &desc);
        if (!component) return 0;
        for (slot = 0; slot < HANDLE_COUNT; slot++)
            if (handles[slot].kind == HANDLE_COMPONENT && handles[slot].object == component)
                return handle_token(process, slot);
        slot = free_handle_slot();
        if (slot == HANDLE_COUNT) return 0;
        handles[slot] = (bridge_handle_t){HANDLE_COMPONENT, component};
        return handle_token(process, slot);
    }
    case AU_OPEN: {
        size_t component, slot = free_handle_slot();
        if (!find_handle(process, args[0], &component) ||
            handles[component].kind != HANDLE_COMPONENT || slot == HANDLE_COUNT ||
            !bridge_pointer(process, args[1], 4, 1)) return paramErr;
        AudioUnit unit = NULL;
        OSStatus rc = AudioComponentInstanceNew(handles[component].object, &unit);
        if (rc) return rc;
        handles[slot] = (bridge_handle_t){HANDLE_UNIT, unit};
        uint32_t token = handle_token(process, slot);
        mom_process_write(process, args[1], &token, 4);
        return 0;
    }
    case AU_CLOSE:
    case AU_SET:
    case AU_GET:
    case AU_INIT:
    case AU_UNINIT:
    case AU_START:
    case AU_STOP: {
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_UNIT)
            return paramErr;
        AudioUnit unit = handles[slot].object;
        if (op == AU_CLOSE) {
            handles[slot] = (bridge_handle_t){0};
            return AudioComponentInstanceDispose(unit);
        }
        if (op == AU_INIT) return AudioUnitInitialize(unit);
        if (op == AU_UNINIT) return AudioUnitUninitialize(unit);
        if (op == AU_START) return AudioOutputUnitStart(unit);
        if (op == AU_STOP) return AudioOutputUnitStop(unit);
        /* Only pointer-free properties have compatible wire layouts. */
        switch (args[1]) {
        case kAudioUnitProperty_StreamFormat:
        case kAudioUnitProperty_MaximumFramesPerSlice:
        case kAudioOutputUnitProperty_EnableIO:
        case kAudioOutputUnitProperty_CurrentDevice:
        case kAudioUnitProperty_ShouldAllocateBuffer:
            break;
        default: return kAudioUnitErr_InvalidProperty;
        }
        UInt32 size = args[5];
        if (op == AU_GET && mom_process_read(process, args[5], &size, 4) != MRC_OK)
            return paramErr;
        void *data = bridge_pointer(process, args[4], size, op == AU_GET);
        if (!data || !size) return paramErr;
        if (op == AU_SET)
            return AudioUnitSetProperty(unit, args[1], args[2], args[3], data, size);
        OSStatus rc = AudioUnitGetProperty(unit, args[1], args[2], args[3], data, &size);
        if (mom_process_write(process, args[5], &size, 4) != MRC_OK) return paramErr;
        return rc;
    }
    case C_ICONV_OPEN: {
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT) {
            set_guest_errno(process, EMFILE);
            return -1;
        }
        char *to = guest_string_copy(process, args[0], NULL);
        char *from = guest_string_copy(process, args[1], NULL);
        iconv_t cd = to && from ? iconv_open(to, from) : (iconv_t)-1;
        int error = to && from ? errno : EFAULT;
        free(to);
        free(from);
        if (cd == (iconv_t)-1) {
            set_guest_errno(process, error);
            return -1;
        }
        handles[slot] = (bridge_handle_t){HANDLE_ICONV, cd};
        return handle_token(process, slot);
    }
    case C_ICONV_CLOSE:
    case C_ICONV: {
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_ICONV) {
            set_guest_errno(process, EBADF);
            return -1;
        }
        iconv_t cd = handles[slot].object;
        if (op == C_ICONV_CLOSE) {
            handles[slot] = (bridge_handle_t){0};
            int rc = iconv_close(cd);
            if (rc) set_guest_errno(process, errno);
            return rc;
        }
        uint32_t address[2] = {0}, count[2] = {0};
        char *buffer[2] = {0};
        size_t left[2] = {0};
        for (int i = 0; i < 2; i++) {
            uint64_t ptr = args[1 + 2 * i], len = args[2 + 2 * i];
            if (ptr && mom_process_read(process, ptr, &address[i], 4) != MRC_OK)
                goto iconv_fault;
            if (!address[i]) {
                if (i && address[0]) goto iconv_fault;
                continue;
            }
            if (!bridge_pointer(process, ptr, 4, 1) || !bridge_pointer(process, len, 4, 1) ||
                mom_process_read(process, len, &count[i], 4) != MRC_OK) goto iconv_fault;
            left[i] = count[i];
            buffer[i] = bridge_pointer(process, address[i], left[i], i);
            if (!buffer[i]) goto iconv_fault;
        }
        size_t rc = iconv(cd, buffer[0] ? &buffer[0] : NULL, &left[0],
                          buffer[1] ? &buffer[1] : NULL, &left[1]);
        int error = errno;
        /* E2BIG and EILSEQ still consume the successfully converted prefix. */
        for (int i = 0; i < 2; i++) {
            if (!address[i]) continue;
            address[i] += count[i] - left[i];
            count[i] = left[i];
            mom_process_write(process, args[1 + 2 * i], &address[i], 4);
            mom_process_write(process, args[2 + 2 * i], &count[i], 4);
        }
        if (rc == (size_t)-1) set_guest_errno(process, error);
        return rc;
    iconv_fault:
        set_guest_errno(process, EFAULT);
        return -1;
    }
    case C_TCGETATTR:
    case C_TCSETATTR: {
        struct {
            uint32_t input, output, control, local;
            cc_t cc[NCCS];
            uint32_t ispeed, ospeed;
        } guest;
        _Static_assert(sizeof(guest) == 44, "Darwin i386 termios");
        struct termios host = {0};
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        if (fd < 0 || tcgetattr(fd, &host)) {
            set_guest_errno(process, errno);
            return -1;
        }
        if (op == C_TCGETATTR) {
            guest.input = host.c_iflag;
            guest.output = host.c_oflag;
            guest.control = host.c_cflag;
            guest.local = host.c_lflag;
            memcpy(guest.cc, host.c_cc, NCCS);
            guest.ispeed = host.c_ispeed;
            guest.ospeed = host.c_ospeed;
            if (mom_process_write(process, args[1], &guest, sizeof(guest)) == MRC_OK)
                return 0;
        } else if (mom_process_read(process, args[2], &guest, sizeof(guest)) == MRC_OK) {
            host.c_iflag = guest.input;
            host.c_oflag = guest.output;
            host.c_cflag = guest.control;
            host.c_lflag = guest.local;
            memcpy(host.c_cc, guest.cc, NCCS);
            host.c_ispeed = guest.ispeed;
            host.c_ospeed = guest.ospeed;
            int rc = tcsetattr(fd, args[1], &host);
            if (rc) set_guest_errno(process, errno);
            return rc;
        }
        set_guest_errno(process, EFAULT);
        return -1;
    }
    case C_FCNTL: {
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        if (fd < 0 || (args[1] != F_GETFL && args[1] != F_SETFL &&
                       args[1] != F_GETFD && args[1] != F_SETFD)) {
            set_guest_errno(process, fd < 0 ? EBADF : EINVAL);
            return -1;
        }
        int result = fcntl(fd, args[1], (int)args[2]);
        if (result < 0) set_guest_errno(process, errno);
        return result;
    }
    case C_PIPE:
    case C_SOCKETPAIR: {
        int pair[2], guest[2];
        mom_fd_table_t *fds = mom_personality_fds(personality);
        if (op == C_PIPE ? pipe(pair) : socketpair(args[0], args[1], args[2], pair)) {
            set_guest_errno(process, errno);
            return -1;
        }
        for (int i = 0; i < 2; ++i) {
            int yes = 1;
            if (op == C_SOCKETPAIR)
                setsockopt(pair[i], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
            guest[i] = mom_fd_table_install(fds, pair[i], NULL);
            if (guest[i] < 0) {
                set_guest_errno(process, errno);
                if (i) mom_fd_table_close(fds, guest[0]);
                else close(pair[0]);
                close(pair[1]);
                return -1;
            }
        }
        if (!mom_process_write(process, args[op == C_PIPE ? 0 : 3], guest, sizeof(guest))) return 0;
        mom_fd_table_close(fds, guest[0]);
        mom_fd_table_close(fds, guest[1]);
        set_guest_errno(process, EFAULT);
        return -1;
    }
    case C_SEND:
    case C_RECV: {
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        void *buf = bridge_pointer(process, args[1], args[2], op == C_RECV);
        if (fd < 0 || (!buf && args[2])) {
            set_guest_errno(process, fd < 0 ? EBADF : EFAULT);
            return -1;
        }
        int flags = args[3] | MSG_DONTWAIT;
        ssize_t rc = op == C_SEND ? send(fd, buf, args[2], flags) : recv(fd, buf, args[2], flags);
        if (rc < 0) set_guest_errno(process, errno);
        return rc;
    }
    case C_POLL: {
        struct pollfd host[MOM_GUEST_FD_LIMIT];
        if (args[1] > MOM_GUEST_FD_LIMIT) {
            set_guest_errno(process, EINVAL);
            return -1;
        }
        size_t count = args[1];
        struct pollfd *guest = bridge_pointer(process, args[0], count * sizeof(*guest), 1);
        if (count && (!guest || (args[0] & 3))) {
            set_guest_errno(process, EFAULT);
            return -1;
        }
        for (size_t i = 0; i < count; ++i) {
            host[i] = guest[i];
            if (host[i].fd >= 0)
                host[i].fd = mom_fd_table_get(mom_personality_fds(personality), host[i].fd);
        }
        int rc = poll(host, count, 0);
        if (rc < 0) {
            set_guest_errno(process, errno);
            return -1;
        }
        for (size_t i = 0; i < count; ++i) {
            guest[i].revents = host[i].revents;
            if (guest[i].fd >= 0 && host[i].fd < 0) {
                guest[i].revents = POLLNVAL;
                ++rc;
            }
        }
        if (!rc && args[2]) {
            threads[current_thread].state = WAIT_DELAY;
            threads[current_thread].deadline = wall_ns() + MIN(args[2], 10) * 1000000;
        }
        return rc;
    }
    case C_SELECT: {
        if (args[0] > MOM_GUEST_FD_LIMIT) {
            set_guest_errno(process, EINVAL);
            return -1;
        }
        int nfds = args[0], high = 0;
        size_t bytes = ((nfds + 31) / 32) * 4;
        uint32_t bits[3][(MOM_GUEST_FD_LIMIT + 31) / 32] = {0};
        fd_set sets[3], *active[3] = {0};
        struct timeval timeout;
        int32_t tv[2];
        if (args[4]) {
            if (mom_process_read(process, args[4], tv, sizeof(tv)) != MRC_OK)
                goto select_fault;
            timeout = (struct timeval){tv[0], tv[1]};
        }
        for (int i = 0; i < 3; i++) {
            if (!args[i + 1] || !bytes) continue;
            if (!bridge_pointer(process, args[i + 1], bytes, 1) ||
                mom_process_read(process, args[i + 1], bits[i], bytes) != MRC_OK)
                goto select_fault;
            active[i] = &sets[i];
            FD_ZERO(active[i]);
            for (int g = 0; g < nfds; g++) {
                if (!(bits[i][g / 32] & (1u << (g % 32)))) continue;
                int fd = mom_fd_table_get(mom_personality_fds(personality), g);
                if (fd < 0 || fd >= FD_SETSIZE) {
                    set_guest_errno(process, fd < 0 ? EBADF : EINVAL);
                    return -1;
                }
                FD_SET(fd, active[i]);
                if (fd >= high) high = fd + 1;
            }
        }
        int rc = select(high, active[0], active[1], active[2], args[4] ? &timeout : NULL);
        if (rc < 0) {
            set_guest_errno(process, errno);
            return -1;
        }
        for (int i = 0; i < 3; i++) {
            if (!active[i]) continue;
            for (int g = 0; g < nfds; g++) {
                uint32_t mask = 1u << (g % 32);
                if (!(bits[i][g / 32] & mask)) continue;
                int fd = mom_fd_table_get(mom_personality_fds(personality), g);
                if (!FD_ISSET(fd, active[i])) bits[i][g / 32] &= ~mask;
            }
            mom_process_write(process, args[i + 1], bits[i], bytes);
        }
        return rc;
    select_fault:
        set_guest_errno(process, EFAULT);
        return -1;
    }
    case C_GETUID:
        return getuid();
    case C_GETEUID: return geteuid();
    case C_GETGID: return getgid();
    case C_GETEGID: return getegid();
    case C_ADD32: {
        uint32_t *ptr = bridge_pointer(process, args[1], 4, 1);
        if (!ptr || (args[1] & 3)) return 0;
        return __atomic_add_fetch(ptr, (uint32_t)args[0], __ATOMIC_SEQ_CST);
    }
    case C_FPUTC: {
        FILE *file = guest_file(process, args[1]);
        return file ? fputc(args[0], file) : EOF;
    }
    case C_PAGESIZE: return getpagesize();
    case KEYMGR_DWARF2:
        /* Guest exceptions do not use unwind sections under MOM. */
        return 0;
    case KEYMGR_GET:
        return args[0] < sizeof(keymgr_ptrs) / sizeof(keymgr_ptrs[0])
                   ? keymgr_ptrs[args[0]]
                   : 0;
    case KEYMGR_GET2: {
        if (args[0] >= sizeof(keymgr_ptrs) / sizeof(keymgr_ptrs[0]) ||
            mom_process_write(process, args[1], &keymgr_ptrs[args[0]], 4) != MRC_OK)
            return -1;
        return 0;
    }
    case KEYMGR_SET:
        if (args[0] >= sizeof(keymgr_ptrs) / sizeof(keymgr_ptrs[0])) return -1;
        keymgr_ptrs[args[0]] = args[1];
        return 0;
    case C_OPENDIR: {
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT) {
            set_guest_errno(process, EMFILE);
            return 0;
        }
        char *path = guest_string_copy(process, args[0], NULL);
        DIR *dir = path ? opendir(path) : NULL;
        if (!dir) set_guest_errno(process, path ? errno : EFAULT);
        free(path);
        if (!dir) return 0;
        directory_entries[slot] = bridge_malloc(process, 264);
        if (!directory_entries[slot]) {
            closedir(dir);
            return 0;
        }
        handles[slot] = (bridge_handle_t){HANDLE_DIR, dir};
        return handle_token(process, slot);
    }
    case C_READDIR:
    case C_READDIR_R:
    case C_CLOSEDIR: {
        size_t slot;
        uint32_t result = 0;
        if (op == C_READDIR_R && mom_process_write(process, args[2], &result, 4)) return EFAULT;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_DIR) {
            if (op == C_READDIR_R) return EBADF;
            set_guest_errno(process, EBADF);
            return op == C_READDIR ? 0 : -1;
        }
        DIR *dir = handles[slot].object;
        if (op == C_CLOSEDIR) {
            bridge_free(process, directory_entries[slot]);
            handles[slot] = (bridge_handle_t){0};
            return closedir(dir);
        }
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry || entry->d_namlen > 255) {
            if (op == C_READDIR_R) return entry ? EOVERFLOW : errno;
            if (entry || errno) set_guest_errno(process, entry ? EOVERFLOW : errno);
            return 0;
        }
        struct {
            uint32_t inode;
            uint16_t length;
            uint8_t type, namelen;
            char name[256];
        } record = {entry->d_ino, (entry->d_namlen + 12) & ~3, entry->d_type, entry->d_namlen};
        memcpy(record.name, entry->d_name, entry->d_namlen);
        if (op == C_READDIR_R) {
            result = args[1];
            if (mom_process_write(process, result, &record, sizeof(record)) ||
                mom_process_write(process, args[2], &result, 4)) return EFAULT;
            return 0;
        }
        return mom_process_write(process, directory_entries[slot], &record, sizeof(record)) == MRC_OK
                   ? directory_entries[slot] : 0;
    }
    case C_CHMOD: {
        char *path = guest_string_copy(process, args[0], NULL);
        int rc = path ? chmod(path, (mode_t)args[1]) : -1;
        if (rc) set_guest_errno(process, path ? errno : EFAULT);
        free(path);
        return rc;
    }
    case C_SHM_OPEN: {
        char *name = guest_string_copy(process, args[0], NULL);
        if (!name) {
            set_guest_errno(process, EFAULT);
            return -1;
        }
        int fd = shm_open(name, args[1], (mode_t)args[2]);
        int error = errno;
        free(name);
        if (fd >= 0) {
            mom_fd_flags_t flags = {.cloexec = 1};
            int guest = mom_fd_table_install(mom_personality_fds(personality), fd, &flags);
            if (guest >= 0) return guest;
            error = errno;
            close(fd);
        }
        set_guest_errno(process, error);
        return -1;
    }
    case C_GETLOADAVG: {
        double values[3];
        int count = getloadavg(values, args[1] > 3 ? 3 : (int)args[1]);
        if (count > 0 && mom_process_write(process, args[0], values,
                                           count * sizeof(double)) != MRC_OK) {
            set_guest_errno(process, EFAULT);
            return -1;
        }
        return count;
    }
    case C_GETRUSAGE: {
        struct rusage r = {0};
        if (getrusage((int32_t)args[0], &r)) {
            set_guest_errno(process, errno);
            return -1;
        }
        /* Two i386 timevals followed by fourteen 32-bit longs. */
        int32_t usage[] = {
            r.ru_utime.tv_sec, r.ru_utime.tv_usec, r.ru_stime.tv_sec, r.ru_stime.tv_usec,
            r.ru_maxrss > INT32_MAX ? INT32_MAX : r.ru_maxrss, r.ru_ixrss, r.ru_idrss,
            r.ru_isrss, r.ru_minflt, r.ru_majflt, r.ru_nswap, r.ru_inblock, r.ru_oublock,
            r.ru_msgsnd, r.ru_msgrcv, r.ru_nsignals, r.ru_nvcsw, r.ru_nivcsw};
        if (mom_process_write(process, args[1], usage, sizeof(usage)) == MRC_OK) return 0;
        set_guest_errno(process, EFAULT);
        return -1;
    }
    case C_ISATTY: {
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        if (fd >= 0 && isatty(fd)) return 1;
        set_guest_errno(process, fd < 0 ? EBADF : errno);
        return 0;
    }
    case C_FINITE:
        return isfinite(double_from_words(args, 0)) != 0;
    case C_ISNANF:
        return isnan(float_from_word(args[0])) != 0;
    case C_INET_ADDR: {
        char *name = guest_string_copy(process, args[0], NULL);
        in_addr_t addr = name ? inet_addr(name) : INADDR_NONE;
        free(name);
        return addr;
    }
    case C_GETHOSTNAME: {
        char *dst = bridge_pointer(process, args[0], args[1], 1);
        if (dst && gethostname(dst, args[1]) == 0) return 0;
        set_guest_errno(process, dst ? errno : EFAULT);
        return -1;
    }
    case C_GETHOSTBYNAME: {
        char *name = guest_string_copy(process, args[0], NULL);
        if (!name) return 0;
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM,
                                 .ai_flags = AI_CANONNAME};
        struct addrinfo *list = NULL;
        if (getaddrinfo(name, NULL, &hints, &list)) {
            free(name);
            return 0;
        }
        /* Darwin i386 hostent and NULL-terminated guest pointer arrays. */
        struct {
            uint32_t name, aliases, family, length, addresses;
            uint32_t alias_end, pointers[17], ipv4[16];
            char canonical[NI_MAXHOST];
        } record = {0};
        uint32_t *slot = &threads[current_thread].hostent_buffer;
        if (!*slot) *slot = bridge_malloc(process, sizeof(record));
        uint32_t guest = *slot;
        record.name = guest + offsetof(typeof(record), canonical);
        record.aliases = guest + offsetof(typeof(record), alias_end);
        record.family = AF_INET;
        record.length = 4;
        record.addresses = guest + offsetof(typeof(record), pointers);
        strlcpy(record.canonical, list->ai_canonname ?: name, sizeof(record.canonical));
        unsigned n = 0;
        for (struct addrinfo *p = list; p && n < 16; p = p->ai_next) {
            record.ipv4[n] = ((struct sockaddr_in *)p->ai_addr)->sin_addr.s_addr;
            record.pointers[n] = guest + offsetof(typeof(record), ipv4) + n * 4;
            n++;
        }
        freeaddrinfo(list);
        free(name);
        return guest && mom_process_write(process, guest, &record, sizeof(record)) == MRC_OK
                   ? guest : 0;
    }
    case C_FLOCK: {
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        if (fd >= 0 && flock(fd, args[1]) == 0) return 0;
        set_guest_errno(process, fd < 0 ? EBADF : errno);
        return -1;
    }
    case C_DUP: {
        int fd = mom_fd_table_dup(mom_personality_fds(personality), args[0], 0);
        if (fd < 0) set_guest_errno(process, errno);
        return fd;
    }
    case C_DLERROR: {
        uint32_t message = threads[current_thread].dlerror;
        threads[current_thread].dlerror = 0;
        return message;
    }
    case OBJC_MESSAGE: {
        if (!args[0]) return 0;
        char *selector = guest_string_copy(process, args[1], NULL);
        if (!selector) return 0;
        uint32_t result = objc_message(process, args, selector);
        free(selector);
        return result;
    }
    case DISPLAY_ID: return CGOpenGLDisplayMaskToDisplayID(args[0]);
    case DISPLAY_ACTIVE: return CGDisplayIsActive(args[0]);
    case DISPLAY_MAIN: return CGMainDisplayID();
    case DISPLAY_WIDE: return CGDisplayPixelsWide(args[0]);
    case DISPLAY_HIGH: return CGDisplayPixelsHigh(args[0]);
    case DISPLAY_MODES: return borrowed_object(process, CGDisplayAvailableModes(args[0]));
    case CG_COLORSPACE_RGB:
        return wrap_object(process, CGColorSpaceCreateDeviceRGB(), 0);
    case CG_COLORSPACE_RELEASE: {
        CFTypeRef color_space = guest_object(process, args[0]);
        if (color_space) CGColorSpaceRelease((CGColorSpaceRef)color_space);
        cg_release_handle(process, args[0]);
        return 0;
    }
    case CG_BITMAP_CREATE: {
        uint32_t tail[2];
        if (mom_process_read(process, args[5], tail, sizeof(tail)) != MRC_OK ||
            !args[1] || !args[2] || args[1] > 16384 || args[2] > 16384)
            return 0;
        CGColorSpaceRef color_space =
            (CGColorSpaceRef)guest_typed(process, tail[0], CGColorSpaceGetTypeID());
        if (tail[0] && !color_space) return 0;
        CGContextRef ctx = CGBitmapContextCreate(
            NULL, (int32_t)args[1], (int32_t)args[2], (int32_t)args[3], (int32_t)args[4],
            color_space, tail[1]);
        if (!ctx) return 0;
        uint64_t token = wrap_object(process, ctx, 0);
        if (!token) {
            CGContextRelease(ctx);
            return 0;
        }
        for (size_t i = 0; i < sizeof(cg_bitmaps) / sizeof(cg_bitmaps[0]); ++i) {
            if (!cg_bitmaps[i].ctx) {
                cg_bitmaps[i] = (typeof(cg_bitmaps[0])){ctx, 0};
                break;
            }
        }
        return token;
    }
    case CG_BITMAP_GET_DATA: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (!ctx) return 0;
        size_t slot = sizeof(cg_bitmaps) / sizeof(cg_bitmaps[0]);
        for (size_t i = 0; i < sizeof(cg_bitmaps) / sizeof(cg_bitmaps[0]); ++i)
            if (cg_bitmaps[i].ctx == ctx) { slot = i; break; }
        if (slot == sizeof(cg_bitmaps) / sizeof(cg_bitmaps[0])) return 0;
        size_t total = (size_t)CGBitmapContextGetBytesPerRow(ctx) *
                       CGBitmapContextGetHeight(ctx);
        void *host_data = CGBitmapContextGetData(ctx);
        if (!host_data || !total) return 0;
        if (!cg_bitmaps[slot].data) cg_bitmaps[slot].data = bridge_malloc(process, total);
        if (!cg_bitmaps[slot].data) return 0;
        void *guest_data = bridge_pointer(process, cg_bitmaps[slot].data, total, 1);
        if (!guest_data) return 0;
        memcpy(guest_data, host_data, total);
        return cg_bitmaps[slot].data;
    }
    case CG_CONTEXT_CLEAR_RECT: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx)
            CGContextClearRect(ctx, CGRectMake(cgfloat_from_word(args[1]),
                                               cgfloat_from_word(args[2]),
                                               cgfloat_from_word(args[3]),
                                               cgfloat_from_word(args[4])));
        return 0;
    }
    case CG_CONTEXT_FLUSH: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) CGContextFlush(ctx);
        return 0;
    }
    case CG_CONTEXT_RELEASE: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) {
            CGContextRelease(ctx);
            for (size_t i = 0; i < sizeof(cg_bitmaps) / sizeof(cg_bitmaps[0]); ++i) {
                if (cg_bitmaps[i].ctx == ctx) {
                    if (cg_bitmaps[i].data) bridge_free(process, cg_bitmaps[i].data);
                    cg_bitmaps[i] = (typeof(cg_bitmaps[0])){0};
                }
            }
        }
        cg_release_handle(process, args[0]);
        return 0;
    }
    case CG_CTX_SET_ALLOW_AA: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) CGContextSetAllowsAntialiasing(ctx, args[1]);
        return 0;
    }
    case CG_CTX_SET_LINE_WIDTH: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) CGContextSetLineWidth(ctx, cgfloat_from_word(args[1]));
        return 0;
    }
    case CG_CTX_SET_RGB_STROKE: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx)
            CGContextSetRGBStrokeColor(ctx, cgfloat_from_word(args[1]),
                                       cgfloat_from_word(args[2]),
                                       cgfloat_from_word(args[3]),
                                       cgfloat_from_word(args[4]));
        return 0;
    }
    case CG_CTX_SET_SHOULD_AA: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) CGContextSetShouldAntialias(ctx, args[1]);
        return 0;
    }
    case CG_CTX_SET_TEXT_MODE: {
        CGContextRef ctx = guest_context(process, args[0]);
        if (ctx) CGContextSetTextDrawingMode(ctx, (CGTextDrawingMode)args[1]);
        return 0;
    }
    case CF_STRING_CREATE_WITH_BYTES: {
        if (args[2] > 1024 * 1024) return 0;
        const void *bytes = bridge_pointer(process, args[1], args[2], 0);
        if (args[2] && !bytes) return 0;
        CFStringRef string = CFStringCreateWithBytes(
            NULL, bytes, args[2], (CFStringEncoding)args[3], args[4] != 0);
        return string ? (int64_t)wrap_object(process, string, 0) : 0;
    }
    case CF_CHARSET_PREDEFINED:
        return borrowed_object(process, CFCharacterSetGetPredefined(
                                           (CFCharacterSetPredefinedSet)(int32_t)args[0]));
    case CF_CHARSET_IS_LONG_MEMBER: {
        CFCharacterSetRef set = guest_typed(process, args[0], CFCharacterSetGetTypeID());
        return set && CFCharacterSetIsLongCharacterMember(set, (uint32_t)args[1]);
    }
    case DISPLAY_ACTIVE_LIST: {
        if (args[0] > 4096) return kCGErrorIllegalArgument;
        CGDirectDisplayID *ids = args[1] ? bridge_pointer(process, args[1], args[0] * 4, 1) : NULL;
        uint32_t *count = bridge_pointer(process, args[2], 4, 1);
        if (!count || (args[1] && !ids)) return kCGErrorIllegalArgument;
        return CGGetActiveDisplayList(args[0], ids, count);
    }
    case VM_MAP:
    case VM_UNMAP: {
        uint64_t window = mom_process_window_base(process);
        uint64_t page = getpagesize(), address = args[0];
        uint64_t length = (args[1] + page - 1) & ~(page - 1);
        if (!window || !length || length > 0x40000000 || (address & (page - 1))) return -1;
        if (op == VM_UNMAP) {
            for (size_t i = 0; i < 256; ++i) {
                if (guest_maps[i].base != address || guest_maps[i].size != length) continue;
                void *ptr = (void *)(uintptr_t)(window + address);
                if (mprotect(ptr, length, PROT_NONE)) return -1;
                madvise(ptr, length, MADV_DONTNEED);
                mom_process_remove_aux_range(process, address, length);
                guest_maps[i].size = 0;
                return 0;
            }
            return -1;
        }
        if (args[2] != (PROT_READ | PROT_WRITE) ||
            (args[3] & ~MAP_FIXED) != (MAP_ANON | MAP_PRIVATE)) return -1;
        if (!(args[3] & MAP_FIXED)) {
            for (address = 0x20000000; address + length <= 0x70000000; address += 0x100000)
                if (mom_process_range_available(process, address, length)) break;
        }
        if (address < 0x10000 || address + length > 0x70000000 ||
            !mom_process_range_available(process, address, length)) return -1;
        size_t slot = 0;
        while (slot < 256 && guest_maps[slot].size) ++slot;
        if (slot == 256) return -1;
        void *ptr = (void *)(uintptr_t)(window + address);
        if (mprotect(ptr, length, PROT_READ | PROT_WRITE)) return -1;
        if (mom_process_add_aux_range(process, address, length, MRC_PROT_READ | MRC_PROT_WRITE)) {
            mprotect(ptr, length, PROT_NONE);
            return -1;
        }
        memset(ptr, 0, length);
        guest_maps[slot].base = address;
        guest_maps[slot].size = length;
        MRC_LOGD("mom", "guest mmap: %#x + %#x", (unsigned)address, (unsigned)length);
        return address;
    }
    case DISPLAY_TRANSFER:
        /* The windowed guest does not own the host display's gamma table. */
        return kCGErrorNotImplemented;
    case DISPLAY_MASK: return CGDisplayIDToOpenGLDisplayMask(args[0]);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    case DISPLAY_PORT: return CGDisplayIOServicePort(args[0]);
    case FS_PATH_MAKE_REF: {
        _Static_assert(sizeof(FSRef) == 80, "Darwin FSRef ABI");
        if (!bridge_pointer(process, args[1], sizeof(FSRef), 1) ||
            (args[2] && !bridge_pointer(process, args[2], 1, 1))) return paramErr;
        char *path = guest_string_copy(process, args[0], NULL);
        if (!path) return paramErr;
        FSRef ref = {0};
        Boolean directory = false;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        OSStatus rc = FSPathMakeRef((const UInt8 *)path, &ref, &directory);
        /* Source passes virtual resource names relative to its search roots. */
        if (rc == fnfErr && steam_library && !strncmp(path, "resource/", 9) &&
            !strstr(path, "../")) {
            const char *roots[] = {"hl2", "platform", "hl2_complete"};
            for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
                char candidate[PATH_MAX];
                int n = snprintf(candidate, sizeof(candidate), "%s/%s", roots[i], path);
                if (n <= 0 || n >= (int)sizeof(candidate)) continue;
                rc = FSPathMakeRef((const UInt8 *)candidate, &ref, &directory);
                if (rc != fnfErr) break;
            }
        }
#pragma clang diagnostic pop
        MRC_LOGD("mom", "FSPathMakeRef(%s) = %d", path, (int)rc);
        free(path);
        if (rc) return rc;
        if (mom_process_write(process, args[1], &ref, sizeof(ref)) != MRC_OK ||
            (args[2] && mom_process_write(process, args[2], &directory, 1) != MRC_OK))
            return paramErr;
        return noErr;
    }
    case ATS_ACTIVATE_FILE: {
        /* kATSFontContextLocal, unspecified format, no callback or container. */
        FSRef ref;
        if (args[1] != 2 || args[2] || args[3] || args[4] || args[5] ||
            mom_process_read(process, args[0], &ref, sizeof(ref)) != MRC_OK)
            return paramErr;
        CFURLRef url = CFURLCreateFromFSRef(NULL, &ref);
        if (!url) return fnfErr;
        CFErrorRef error = NULL;
        Boolean ok = CTFontManagerRegisterFontsForURL(url, kCTFontManagerScopeProcess, &error);
        if (error) {
            if (CFEqual(CFErrorGetDomain(error), kCTFontManagerErrorDomain) &&
                CFErrorGetCode(error) == kCTFontManagerErrorAlreadyRegistered) ok = true;
            CFRelease(error);
        }
        CFRelease(url);
        MRC_LOGD("mom", "ATSFontActivateFromFileReference: %s", ok ? "registered" : "failed");
        return ok ? noErr : paramErr;
    }
    case ATS_FONT_FIND_NAME:
        return ats_find_font(process, args[0], 0);
    case ATS_FONT_FIND_PS:
        return ats_find_font(process, args[0], 1);
    case ATS_FONT_HMETRICS:
    case ATS_FONT_VMETRICS: {
        CTFontRef font = ats_font_by_id(args[0]);
        if (!font || !args[2]) return paramErr;
        ats_write_font_metrics(process, font, args[2]);
        return noErr;
    }
    case ATSU_CREATE_STYLE: {
        ats_ensure_init();
        if (!args[0]) return paramErr;
        int slot = -1;
        for (int i = 0; i < (int)(sizeof(ats_styles) / sizeof(ats_styles[0])); ++i)
            if (ats_styles[i].font < 0) { slot = i; break; }
        if (slot < 0) return memFullErr;
        ats_styles[slot] = (typeof(ats_styles[0])){0};
        ats_styles[slot].font = -1;
        uint32_t token = ats_new_token(process, slot);
        if (!token) return memFullErr;
        return mom_process_write(process, args[0], &token, 4) ? paramErr : noErr;
    }
    case ATSU_DISPOSE_STYLE: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_styles) / sizeof(ats_styles[0])))
            return paramErr;
        ats_styles[index].font = -1;
        ats_styles[index].size = 0;
        bridge_free(process, args[0]);
        return noErr;
    }
    case ATSU_SET_ATTRIBUTES: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_styles) / sizeof(ats_styles[0])) ||
            args[1] > 64)
            return paramErr;
        for (uint64_t i = 0; i < args[1]; ++i) {
            uint32_t tag, value_ptr;
            if (mom_process_read(process, args[2] + 4 * i, &tag, 4) ||
                mom_process_read(process, args[4] + 4 * i, &value_ptr, 4))
                return paramErr;
            if (tag == 261) { /* kATSUFontTag */
                uint32_t ref = 0;
                if (!value_ptr || mom_process_read(process, value_ptr, &ref, 4) ||
                    !ats_font_by_id(ref))
                    return paramErr;
                ats_styles[index].font = (int)ref - 1;
            } else if (tag == 262) { /* kATSUSizeTag, Fixed */
                int32_t size = 0;
                if (!value_ptr || mom_process_read(process, value_ptr, &size, 4))
                    return paramErr;
                ats_styles[index].size = size / 65536.0;
            }
        }
        return noErr;
    }
    case ATSU_CREATE_LAYOUT: {
        ats_ensure_init();
        if (!args[0]) return paramErr;
        int slot = -1;
        for (int i = 0; i < (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])); ++i)
            if (!ats_layouts[i].text && !ats_layouts[i].glyph_array && ats_layouts[i].style < 0) { slot = i; break; }
        if (slot < 0) return memFullErr;
        ats_layouts[slot] = (typeof(ats_layouts[0])){0};
        ats_layouts[slot].style = -1;
        ats_layouts[slot].text = CFStringCreateMutable(NULL, 0);
        uint32_t token = ats_new_token(process, slot);
        if (!token) return memFullErr;
        return mom_process_write(process, args[0], &token, 4) ? paramErr : noErr;
    }
    case ATSU_DISPOSE_LAYOUT: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])))
            return paramErr;
        if (ats_layouts[index].text) CFRelease(ats_layouts[index].text);
        if (ats_layouts[index].glyph_array) bridge_free(process, ats_layouts[index].glyph_array);
        ats_layouts[index] = (typeof(ats_layouts[0])){0};
        ats_layouts[index].style = -1;
        bridge_free(process, args[0]);
        return noErr;
    }
    case ATSU_SET_TEXT_PTR: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])) ||
            !ats_layouts[index].text || args[3] > 65536)
            return paramErr;
        const UniChar *text = bridge_pointer(process, args[1] + args[2] * 2, args[3] * 2, 0);
        if (args[3] && !text) return paramErr;
        CFStringRef replacement = CFStringCreateWithCharacters(NULL, text, args[3]);
        if (replacement) {
            CFStringReplaceAll(ats_layouts[index].text, replacement);
            CFRelease(replacement);
        }
        if (args[4]) {
            uint32_t count = args[3];
            mom_process_write(process, args[4], &count, 4);
        }
        return noErr;
    }
    case ATSU_SET_RUN_STYLE: {
        int layout, style;
        if (!ats_token(process, args[0], &layout) ||
            layout >= (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])) ||
            !ats_token(process, args[1], &style) ||
            style >= (int)(sizeof(ats_styles) / sizeof(ats_styles[0])))
            return paramErr;
        ats_layouts[layout].style = style;
        return noErr;
    }
    case ATSU_SET_CONTROLS:
    case ATSU_SET_TRANSIENT:
        return noErr;
    case ATSU_GET_BOUNDS: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])) || !args[1])
            return paramErr;
        int style = ats_layouts[index].style;
        CTFontRef font = style >= 0 && ats_styles[style].font >= 0
                             ? ats_font_cache[ats_styles[style].font].font : NULL;
        double width = 0;
        if (font && ats_layouts[index].text) {
            double scale = ats_styles[style].size > 0
                               ? ats_styles[style].size / CTFontGetSize(font) : 1;
            CFIndex len = CFStringGetLength(ats_layouts[index].text);
            for (CFIndex at = 0; at < len;) {
                UniChar chars[256];
                CFIndex chunk = MIN(len - at, 256);
                CFStringGetCharacters(ats_layouts[index].text, CFRangeMake(at, chunk), chars);
                CGGlyph glyphs[256];
                CGSize advances[256];
                if (CTFontGetGlyphsForCharacters(font, chars, glyphs, chunk)) {
                    CTFontGetAdvancesForGlyphs(font, kCTFontHorizontalOrientation, glyphs, advances, chunk);
                    for (CFIndex i = 0; i < chunk; ++i) width += advances[i].width;
                }
                at += chunk;
            }
            width *= scale;
        }
        int32_t bounds[2] = {ats_fixed(width), 0};
        return mom_process_write(process, args[1], bounds, sizeof(bounds)) ? paramErr : noErr;
    }
    case ATSU_GLYPH_IDEAL:
    case ATSU_GLYPH_SCREEN: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_styles) / sizeof(ats_styles[0])) ||
            ats_styles[index].font < 0 || args[1] > 4096 || !args[2] || !args[3])
            return paramErr;
        CTFontRef font = ats_font_cache[ats_styles[index].font].font;
        double scale = 1;
        if (ats_styles[index].size > 0 && CTFontGetSize(font) > 0)
            scale = ats_styles[index].size / CTFontGetSize(font);
        size_t count = args[1];
        CGGlyph *glyphs = malloc(sizeof(CGGlyph) * (count ? count : 1));
        CGSize *advances = malloc(sizeof(CGSize) * (count ? count : 1));
        CGRect *rects = malloc(sizeof(CGRect) * (count ? count : 1));
        uint32_t *out = malloc((op == ATSU_GLYPH_IDEAL ? 24 : 40) * (count ? count : 1));
        const uint16_t *guest_glyphs = bridge_pointer(process, args[2], count * 2, 0);
        if (!glyphs || !advances || !rects || !out || (count && !guest_glyphs)) {
            free(glyphs); free(advances); free(rects); free(out);
            return paramErr;
        }
        memcpy(glyphs, guest_glyphs, count * sizeof(CGGlyph));
        CTFontGetAdvancesForGlyphs(font, kCTFontHorizontalOrientation, glyphs, advances, count);
        CTFontGetBoundingRectsForGlyphs(font, kCTFontHorizontalOrientation, glyphs, rects, count);
        for (size_t i = 0; i < count; ++i) {
            double adv = advances[i].width * scale;
            double lsb = rects[i].origin.x * scale;
            double rsb = (advances[i].width - rects[i].origin.x - rects[i].size.width) * scale;
            if (op == ATSU_GLYPH_IDEAL) {
                uint32_t m[6] = {(uint32_t)ats_fixed(adv), 0, (uint32_t)ats_fixed(lsb), 0,
                                 (uint32_t)ats_fixed(rsb), 0};
                memcpy(out + i * 6, m, sizeof(m));
            } else {
                uint32_t m[10] = {(uint32_t)ats_fixed(adv), 0,
                                  (uint32_t)ats_fixed(lsb),
                                  (uint32_t)ats_fixed((rects[i].origin.y + rects[i].size.height) * scale),
                                  (uint32_t)lround(rects[i].size.height * scale),
                                  (uint32_t)lround(rects[i].size.width * scale),
                                  (uint32_t)ats_fixed(lsb), 0, (uint32_t)ats_fixed(rsb), 0};
                memcpy(out + i * 10, m, sizeof(m));
            }
        }
        int bad = mom_process_write(process, args[3], out,
                                    count * (op == ATSU_GLYPH_IDEAL ? 24 : 40)) != MRC_OK;
        free(glyphs); free(advances); free(rects); free(out);
        return bad ? paramErr : noErr;
    }
    case ATSU_DIRECT_DATA: {
        int index;
        if (!ats_token(process, args[0], &index) ||
            index >= (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])) || !args[1] || !args[2])
            return paramErr;
        int style = ats_layouts[index].style;
        CTFontRef font = style >= 0 && ats_styles[style].font >= 0
                             ? ats_font_cache[ats_styles[style].font].font
                             : ats_font_count ? ats_font_cache[0].font : NULL;
        if (!font || !ats_layouts[index].text) return paramErr;
        double scale = 1;
        if (style >= 0 && ats_styles[style].size > 0 && CTFontGetSize(font) > 0)
            scale = ats_styles[style].size / CTFontGetSize(font);
        CFIndex len = CFStringGetLength(ats_layouts[index].text);
        if (ats_layouts[index].glyph_array) {
            bridge_free(process, ats_layouts[index].glyph_array);
            ats_layouts[index].glyph_array = 0;
        }
        uint32_t array = 0;
        if (len) {
            UniChar *chars = malloc(len * sizeof(UniChar));
            CGGlyph *glyphs = malloc(len * sizeof(CGGlyph));
            CGSize *advances = malloc(len * sizeof(CGSize));
            CFStringGetCharacters(ats_layouts[index].text, CFRangeMake(0, len), chars);
            CTFontGetGlyphsForCharacters(font, chars, glyphs, len);
            CTFontGetAdvancesForGlyphs(font, kCTFontHorizontalOrientation, glyphs, advances, len);
            array = bridge_malloc(process, len * 16);
            if (array) {
                double x = 0;
                for (CFIndex i = 0; i < len; ++i) {
                    uint32_t info[4] = {(uint32_t)i, glyphs[i],
                                        (uint32_t)ats_fixed(x * scale), 0};
                    if (mom_process_write(process, array + i * 16, info, sizeof(info))) {
                        bridge_free(process, array);
                        array = 0;
                        break;
                    }
                    x += advances[i].width;
                }
            }
            free(chars); free(glyphs); free(advances);
        }
        ats_layouts[index].glyph_array = array;
        if (mom_process_write(process, args[1], &len, 4) ||
            mom_process_write(process, args[2], &array, 4))
            return paramErr;
        return noErr;
    }
    case ATSU_DIRECT_RELEASE: {
        int index;
        if (ats_token(process, args[0], &index) &&
            index < (int)(sizeof(ats_layouts) / sizeof(ats_layouts[0])) &&
            ats_layouts[index].glyph_array == args[1]) {
            bridge_free(process, args[1]);
            ats_layouts[index].glyph_array = 0;
        }
        return noErr;
    }
    case ATSU_DRAW_TEXT:
        return noErr;
    case MP_UPTIME:
        return return_u64(process, wall_ns());
    case MP_DURATION:
    case MP_ADD_DURATION: {
        int64_t d = (int32_t)args[0];
        uint64_t start = op == MP_ADD_DURATION ? args[1] | (args[2] << 32) : 0;
        return return_u64(process, start + (d < 0 ? -d * 1000 : d * 1000000));
    }
    case MP_DELAY: {
        uint64_t when;
        if (mom_process_read(process, args[0], &when, 8)) return paramErr;
        threads[current_thread].state = WAIT_DELAY;
        threads[current_thread].deadline = when;
        return noErr;
    }
    case MP_NEW_REGION:
    case MP_QUEUE:
    case MP_EVENT:
    case MP_NEW_SEM: {
        uint32_t sem = op == MP_NEW_SEM;
        if (sem && (!args[0] || args[1] > args[0])) return paramErr;
        uint32_t id = bridge_malloc(process, 16);
        if (!id) return memFullErr;
        uint32_t state[] = {0x4d500000 + sem, sem ? args[0] : 0, sem ? args[1] : 0, 0};
        if (op == MP_QUEUE || op == MP_EVENT) {
            state[0] = 0x4d500001;
            state[1] = 1;
        }
        if (mom_process_write(process, id, state, sizeof(state)) != MRC_OK ||
            mom_process_write(process, args[sem ? 2 : 0], &id, 4) != MRC_OK) {
            bridge_free(process, id);
            return paramErr;
        }
        return noErr;
    }
    case MP_SET_EVENT:
    case MP_WAIT_QUEUE:
    case MP_WAIT_EVENT:
    case MP_DEL_REGION:
    case MP_ENTER:
    case MP_LEAVE:
    case MP_DEL_SEM:
    case MP_SIGNAL:
    case MP_WAIT: {
        uint32_t *header = bridge_allocation(process, args[0]);
        if (!header || header[0] != 16) return paramErr;
        uint32_t *state = header + 4;
        if (state[0] != 0x4d500000u + (op >= MP_DEL_SEM)) return paramErr;
        if (op == MP_SET_EVENT) {
            state[2] |= args[1];
            return noErr;
        }
        if (op == MP_WAIT_EVENT && state[2]) {
            if (args[1]) mom_process_write(process, args[1], state + 2, 4);
            state[2] = 0;
            return noErr;
        }
        unsigned wait_arg = op == MP_WAIT_EVENT ? 2 : op == MP_WAIT_QUEUE ? 4 : 1;
        uint32_t result_ptr = op == MP_WAIT_EVENT ? args[1] : 0;
        if (op == MP_WAIT_EVENT || op == MP_WAIT_QUEUE) op = MP_WAIT;
        if (op == MP_DEL_REGION || op == MP_DEL_SEM) bridge_free(process, args[0]);
        else if ((op == MP_ENTER && state[2] && state[3] != current_thread) ||
                 (op == MP_WAIT && !state[2])) {
            int32_t duration = args[wait_arg];
            if (!duration) return kMPTimeoutErr;
            guest_thread_t *t = &threads[current_thread];
            t->state = WAIT_MP;
            t->result_ptr = result_ptr;
            t->condition = args[0];
            t->mutex = state[0];
            t->deadline = duration == INT32_MAX ? UINT64_MAX :
                wall_ns() + (duration < 0 ? -(int64_t)duration * 1000 : (int64_t)duration * 1000000);
        } else if (op == MP_ENTER) {
            state[3] = current_thread;
            state[2]++;
        } else if (op == MP_LEAVE) {
            if (!state[2] || state[3] != current_thread) return paramErr;
            state[2]--;
        } else if (op == MP_WAIT) {
            state[2]--;
        } else if (state[2] < state[1]) state[2]++;
        return noErr;
    }
    case NS_EXEC_PATH: {
        const char *path = mom_process_image_path(process);
        uint32_t size;
        if (!path || mom_process_read(process, args[1], &size, 4) != MRC_OK) return -1;
        uint32_t required = strlen(path) + 1;
        if (!args[0] || size < required) {
            mom_process_write(process, args[1], &required, 4);
            return -1;
        }
        return mom_process_write(process, args[0], path, required) == MRC_OK ? 0 : -1;
    }
    case NS_SYMBOL_DEFINED:
        /* The legacy NSModule registry is separate from dlopen handles. */
        return 0;
    case BOOTSTRAP_LOOKUP:
        /* No Mach services have been registered in the guest namespace. */
        return BOOTSTRAP_UNKNOWN_SERVICE;
    case QT_ENTER:
        return noErr;
    case QT_OPEN_FILE:
        /* No decoder for legacy QuickTime tracks yet. */
        return unimpErr;
    case QT_MOVIE_DONE:
        return 1;
    case GESTALT: {
        SInt32 version = 0;
        OSErr rc = noErr;
        if (args[0] == 0x7174696d) version = 0x06000000; /* qtim */
        else rc = Gestalt(args[0], &version);
        if (!rc && mom_process_write(process, args[1], &version, 4) != MRC_OK)
            return paramErr;
        return rc;
    }
#pragma clang diagnostic pop
    case CGL_CURRENT: {
        CGLContextObj ctx = CGLGetCurrentContext();
        if (!ctx) return 0;
        for (size_t i = 0; i < HANDLE_COUNT; i++)
            if (handles[i].kind == HANDLE_CONTEXT && handles[i].object == ctx)
                return handle_token(process, i);
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT) return 0;
        handles[slot] = (bridge_handle_t){HANDLE_CONTEXT, CGLRetainContext(ctx)};
        return handle_token(process, slot);
    }
    case CGL_SET_CURRENT:
    case CGL_PARAM:
    case CGL_SET_PARAM:
    case CGL_ENABLE:
    case CGL_DESTROY: {
        if (op == CGL_SET_CURRENT && !args[0]) return CGLSetCurrentContext(NULL);
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_CONTEXT)
            return kCGLBadContext;
        CGLContextObj ctx = handles[slot].object;
        if (op == CGL_SET_CURRENT) return CGLSetCurrentContext(ctx);
        if (op == CGL_ENABLE) return CGLEnable(ctx, args[1]);
        if (op == CGL_DESTROY) {
            CGLReleaseContext(ctx);
            handles[slot] = (bridge_handle_t){0};
            return 0;
        }
        GLint values[4] = {0};
        if (args[1] == kCGLCPClientStorage || args[1] == kCGLCPSurfaceTexture)
            return kCGLBadValue;
        size_t bytes = args[1] == kCGLCPSwapRectangle ? 16 :
                       args[1] == kCGLCPSurfaceBackingSize ? 8 : 4;
        if (op == CGL_SET_PARAM) {
            if (args[1] == kCGLCPReclaimResources)
                return CGLSetParameter(ctx, args[1], values);
            if (mom_process_read(process, args[2], values, bytes) != MRC_OK)
                return kCGLBadAddress;
            return CGLSetParameter(ctx, args[1], values);
        }
        CGLError rc = CGLGetParameter(ctx, args[1], values);
        return mom_process_write(process, args[2], values, bytes) == MRC_OK
                   ? rc : kCGLBadAddress;
    }
    case CGL_CHOOSE: {
        CGLPixelFormatAttribute attrs[130] = {0};
        for (unsigned i = 0; i < 128; i++) {
            if (mom_process_read(process, args[0] + 4 * i, &attrs[i], 4) != MRC_OK)
                return kCGLBadAddress;
            if (!attrs[i]) break;
        }
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT || !bridge_pointer(process, args[1], 4, 1) ||
            !bridge_pointer(process, args[2], 4, 1)) return kCGLBadAddress;
        CGLPixelFormatObj pixel = NULL;
        GLint count = 0;
        CGLError rc = CGLChoosePixelFormat(attrs, &pixel, &count);
        uint32_t token = 0;
        if (!rc && pixel) {
            handles[slot] = (bridge_handle_t){HANDLE_FORMAT, pixel};
            token = handle_token(process, slot);
        }
        mom_process_write(process, args[1], &token, 4);
        mom_process_write(process, args[2], &count, 4);
        return rc;
    }
    case CGL_FREE_FORMAT:
    case CGL_CREATE: {
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_FORMAT)
            return kCGLBadPixelFormat;
        CGLPixelFormatObj pixel = handles[slot].object;
        if (op == CGL_FREE_FORMAT) {
            CGLReleasePixelFormat(pixel);
            handles[slot] = (bridge_handle_t){0};
            return 0;
        }
        CGLContextObj ctx = NULL, share = NULL;
        if (args[1]) {
            if (!find_handle(process, args[1], &slot) || handles[slot].kind != HANDLE_CONTEXT)
                return kCGLBadContext;
            share = handles[slot].object;
        }
        slot = free_handle_slot();
        if (slot == HANDLE_COUNT || !bridge_pointer(process, args[2], 4, 1))
            return kCGLBadAddress;
        CGLError rc = CGLCreateContext(pixel, share, &ctx);
        uint32_t token = 0;
        if (!rc && ctx) {
            handles[slot] = (bridge_handle_t){HANDLE_CONTEXT, ctx};
            token = handle_token(process, slot);
        }
        mom_process_write(process, args[2], &token, 4);
        return rc;
    }
    case MOUNT_INFO:
        return legacy_mounts(process, args[0], args[1]);
    case IO_MASTER: {
        uint32_t port = kIOMainPortDefault;
        return (args[0] && args[0] != bootstrap_port) || mom_process_write(process, args[1], &port, 4)
                   ? kIOReturnBadArgument : KERN_SUCCESS;
    }
    case IO_CLASS_NAME: {
        io_name_t name = {0};
        kern_return_t rc = IOObjectGetClass(args[0], name);
        if (!rc && mom_process_write(process, args[1], name, strlen(name) + 1))
            return kIOReturnBadArgument;
        return rc;
    }
    case IO_ITERATOR: {
        char *plane = guest_string_copy(process, args[1], NULL);
        if (!plane) return kIOReturnBadArgument;
        io_iterator_t iterator = IO_OBJECT_NULL;
        kern_return_t rc = IORegistryEntryCreateIterator(args[0], plane, args[2], &iterator);
        free(plane);
        if (!rc && mom_process_write(process, args[3], &iterator, 4)) {
            IOObjectRelease(iterator);
            return kIOReturnBadArgument;
        }
        return rc;
    }
    case IO_DICT_SET: {
        size_t slot;
        CFTypeRef dict = guest_typed(process, args[0], CFDictionaryGetTypeID());
        CFTypeRef value = guest_object(process, args[2]);
        if (!dict || !value || !find_handle(process, args[0], &slot) ||
            matching_dicts[slot] != dict) return paramErr;
        CFStringRef key = copy_file_string(process, args[1]);
        if (!key) return paramErr;
        CFDictionarySetValue((CFMutableDictionaryRef)dict, key, value);
        CFRelease(key);
        return noErr;
    }
    case IO_MATCH: {
        char *name = guest_string_copy(process, args[0], NULL);
        if (!name) return 0;
        CFDictionaryRef dict = IOServiceMatching(name);
        MRC_LOGD("mom", "IOServiceMatching(%s)", name);
        free(name);
        uint32_t token = wrap_object(process, dict, 0);
        size_t slot;
        if (token && find_handle(process, token, &slot)) matching_dicts[slot] = dict;
        if (!token && dict) CFRelease(dict);
        return token;
    }
    case IO_SERVICES:
    case IO_PARENT: {
        if (!bridge_pointer(process, args[2], 4, 1)) return kIOReturnBadArgument;
        io_object_t object = IO_OBJECT_NULL;
        kern_return_t rc;
        if (op == IO_SERVICES) {
            size_t slot;
            CFDictionaryRef dict = guest_typed(process, args[1], CFDictionaryGetTypeID());
            if (!dict || !find_handle(process, args[1], &slot)) return kIOReturnBadArgument;
            matching_dicts[slot] = NULL;
            handles[slot] = (bridge_handle_t){0}; /* Matching consumes the reference. */
            rc = IOServiceGetMatchingServices(args[0], dict, &object);
        } else {
            char *plane = guest_string_copy(process, args[1], NULL);
            if (!plane) return kIOReturnBadArgument;
            rc = IORegistryEntryGetParentEntry(args[0], plane, &object);
            free(plane);
        }
        mom_process_write(process, args[2], &object, 4);
        return rc;
    }
    case IO_NEXT: {
        io_object_t next = IOIteratorNext(args[0]);
        MRC_LOGD("mom", "IOIteratorNext: %s", next ? "found" : "end");
        return next;
    }
    case IO_RELEASE: return IOObjectRelease(args[0]);
    case IO_PROPERTY:
    case IO_SEARCH: {
        unsigned index = op == IO_PROPERTY ? 1 : 2;
        if (args[index + 1]) return 0;
        CFStringRef key = copy_file_string(process, args[index]);
        if (!key) return 0;
        CFTypeRef value;
        if (op == IO_PROPERTY) {
            value = IORegistryEntryCreateCFProperty(args[0], key, NULL, args[3]);
        } else {
            char *plane = guest_string_copy(process, args[1], NULL);
            if (!plane) {
                CFRelease(key);
                return 0;
            }
            value = IORegistryEntrySearchCFProperty(args[0], plane, key, NULL, args[4]);
            free(plane);
        }
        CFRelease(key);
        uint32_t token = wrap_object(process, value, 0);
        if (!token && value) CFRelease(value);
        return token;
    }
    case PASTE_CREATE: {
        if (!bridge_pointer(process, args[1], 4, 1)) return paramErr;
        CFStringRef name = guest_string(process, args[0]);
        CFStringRef literal = NULL;
        if (!name) {
            /* Legacy __cfstring literals: isa, flags, bytes, length. */
            uint32_t fields[4];
            if (mom_process_read(process, args[0], fields, 16) != MRC_OK ||
                fields[3] > 1024) return paramErr;
            const UInt8 *data = bridge_pointer(process, fields[2], fields[3], 0);
            if (!data) return paramErr;
            name = literal = CFStringCreateWithBytes(NULL, data, fields[3],
                                                     kCFStringEncodingUTF8, false);
        }
        if (!name) return paramErr;
        PasteboardRef board = NULL;
        OSStatus rc = PasteboardCreate(name, &board);
        if (literal) CFRelease(literal);
        if (rc) return rc;
        uint32_t token = wrap_object(process, board, 0);
        if (!token) {
            CFRelease(board);
            return memFullErr;
        }
        mom_process_write(process, args[1], &token, 4);
        return 0;
    }
    case PASTE_SYNC:
    case PASTE_COUNT: {
        PasteboardRef board = (PasteboardRef)guest_typed(process, args[0], PasteboardGetTypeID());
        if (!board) return paramErr;
        if (op == PASTE_SYNC) return PasteboardSynchronize(board);
        ItemCount count = 0;
        OSStatus rc = PasteboardGetItemCount(board, &count);
        if (mom_process_write(process, args[1], &count, 4) != MRC_OK) return paramErr;
        return rc;
    }
    case DATA_CREATE: {
        if (args[0] || args[2] > STRING_LIMIT) return 0;
        const UInt8 *bytes = bridge_pointer(process, args[1], args[2], 0);
        if (args[2] && !bytes) return 0;
        CFDataRef data = CFDataCreate(NULL, bytes, args[2]);
        uint32_t token = wrap_object(process, data, 0);
        if (!token && data) CFRelease(data);
        return token;
    }
    case DATA_PTR:
    case DATA_LENGTH: {
        CFDataRef data = guest_typed(process, args[0], CFDataGetTypeID());
        if (!data) return 0;
        size_t length = CFDataGetLength(data);
        if (op == DATA_LENGTH) return length;
        if (!length) return 0;
        return copy_out(process, bridge_malloc(process, length),
                        (const char *)CFDataGetBytePtr(data), length);
    }
    case CGL_QUERY: {
        size_t slot = free_handle_slot();
        if (slot == HANDLE_COUNT || !bridge_pointer(process, args[1], 4, 1) ||
            !bridge_pointer(process, args[2], 4, 1)) return kCGLBadAddress;
        CGLRendererInfoObj info = NULL;
        GLint count = 0;
        CGLError rc = CGLQueryRendererInfo(args[0], &info, &count);
        uint32_t token = 0;
        if (!rc && info) {
            handles[slot] = (bridge_handle_t){HANDLE_RENDERER, info};
            token = handle_token(process, slot);
        }
        mom_process_write(process, args[1], &token, 4);
        mom_process_write(process, args[2], &count, 4);
        return rc;
    }
    case CGL_DESCRIBE:
    case CGL_FREE_RENDERER: {
        size_t slot;
        if (!find_handle(process, args[0], &slot) || handles[slot].kind != HANDLE_RENDERER)
            return kCGLBadRendererInfo;
        CGLRendererInfoObj info = handles[slot].object;
        if (op == CGL_FREE_RENDERER) {
            handles[slot] = (bridge_handle_t){0};
            return CGLDestroyRendererInfo(info);
        }
        GLint value = 0;
        CGLError rc = CGLDescribeRenderer(info, args[1], args[2], &value);
        if (mom_process_write(process, args[3], &value, 4) != MRC_OK) return kCGLBadAddress;
        return rc;
    }
    case GL_ERROR: return glGetError();
    case GL_INTEGERS: {
        GLint values[16] = {0};
        size_t count = 1;
        switch (args[0]) {
        case GL_VIEWPORT:
        case GL_SCISSOR_BOX:
        case GL_COLOR_WRITEMASK:
        case GL_COLOR_CLEAR_VALUE: count = 4; break;
        case GL_MAX_VIEWPORT_DIMS:
        case GL_DEPTH_RANGE: count = 2; break;
        case GL_MODELVIEW_MATRIX:
        case GL_PROJECTION_MATRIX:
        case GL_TEXTURE_MATRIX: count = 16; break;
        case GL_COMPRESSED_TEXTURE_FORMATS: {
            GLint n = 0;
            glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &n);
            if (n <= 0 || n > 4096) return 0;
            GLint *formats = calloc(n, sizeof(GLint));
            if (!formats) return 0;
            glGetIntegerv(args[0], formats);
            mom_process_write(process, args[1], formats, n * sizeof(GLint));
            free(formats);
            return 0;
        }
        }
        glGetIntegerv(args[0], values);
        if ((args[0] == GL_DRAW_FRAMEBUFFER_BINDING_EXT || args[0] == GL_READ_FRAMEBUFFER_BINDING_EXT) &&
            values[0] == carbon_default_fbo)
            values[0] = 0;
        mom_process_write(process, args[1], values, count * sizeof(GLint));
        return 0;
    }
    case GL_STRING: {
        const char *text = (const char *)glGetString(args[0]);
        if (!text) return 0;
        if (args[0] == GL_VERSION || args[0] == GL_RENDERER)
            MRC_LOGD("mom", "glGetString(%#x): %s", (unsigned)args[0], text);
        size_t bytes = strlen(text) + 1;
        return copy_out(process, bridge_malloc(process, bytes), text, bytes);
    }
    case C_CLOCK:
        return (uint32_t)clock();
    case C_SLEEP:
        return sleep(args[0]);
    case C_PATTERN16: {
        void *dst = bridge_pointer(process, args[0], args[2], 1);
        void *pattern = bridge_pointer(process, args[1], 16, 0);
        if (dst && pattern) memset_pattern16(dst, pattern, args[2]);
        return 0;
    }
    case C_FEOF:
    case C_REWIND:
    case C_FTELLO:
    case C_FSEEKO:
    case C_FPUTS: {
        FILE *file = guest_file(process, args[op == C_FPUTS ? 1 : 0]);
        if (!file) {
            set_guest_errno(process, EBADF);
            return op == C_FTELLO ? return_u64(process, UINT64_MAX) : EOF;
        }
        if (op == C_FEOF) return feof(file);
        if (op == C_REWIND) {
            rewind(file);
            return 0;
        }
        if (op == C_FTELLO) {
            off_t pos = ftello(file);
            if (pos < 0) set_guest_errno(process, errno);
            return return_u64(process, pos);
        }
        if (op == C_FSEEKO) {
            int rc = fseeko(file, (off_t)u64_from_words(args, 1), args[3]);
            if (rc) set_guest_errno(process, errno);
            return rc;
        }
        char *text = guest_string_copy(process, args[0], NULL);
        if (!text) return EOF;
        int rc = fputs(text, file);
        free(text);
        return rc;
    }
    case C_SIGPROCMASK:
    case THREAD_SIGMASK: {
        uint32_t *mask = &threads[current_thread].signal_mask;
        uint32_t set = 0;
        int error = 0;
        if (args[1] && args[0] != SIG_BLOCK && args[0] != SIG_UNBLOCK && args[0] != SIG_SETMASK)
            error = EINVAL;
        else if ((args[1] && mom_process_read(process, args[1], &set, 4) != MRC_OK) ||
                 (args[2] && mom_process_write(process, args[2], mask, 4) != MRC_OK))
            error = EFAULT;
        if (error) {
            if (op == THREAD_SIGMASK) return error;
            set_guest_errno(process, error);
            return -1;
        }
        if (!args[1]) return 0;
        set &= ~((1u << (SIGKILL - 1)) | (1u << (SIGSTOP - 1)));
        if (args[0] == SIG_BLOCK) *mask |= set;
        else if (args[0] == SIG_UNBLOCK) *mask &= ~set;
        else *mask = set;
        return 0;
    }
    case C_SIGACTION:
    case C_SIGNAL:
    case C_RAISE: {
        /* Guest dispositions must not replace FEX's host fault handlers. */
        uint32_t sig = args[0];
        if (!sig || sig >= NSIG || sig == SIGKILL || sig == SIGSTOP) {
            set_guest_errno(process, EINVAL);
            return -1;
        }
        uint32_t previous = dispositions[sig][0];
        if (op == C_RAISE) {
            if (previous == (uintptr_t)SIG_IGN) return 0;
            set_guest_errno(process, ENOTSUP);
            return -1;
        }
        uint32_t action[3] = {args[1], 0, 0};
        if (op == C_SIGACTION) {
            if ((args[1] && mom_process_read(process, args[1], action, 12) != MRC_OK) ||
                (args[2] && mom_process_write(process, args[2], dispositions[sig], 12) != MRC_OK)) {
                set_guest_errno(process, EFAULT);
                return -1;
            }
            if (!args[1]) return 0;
        }
        if (action[0] != (uintptr_t)SIG_IGN && action[0] != (uintptr_t)SIG_DFL) {
            set_guest_errno(process, ENOTSUP);
            return -1;
        }
        memcpy(dispositions[sig], action, 12);
        return op == C_SIGNAL ? previous : 0;
    }
    case WSTRING_INIT:
    case WSTRING_RESIZE:
    case WSTRING_BEGIN:
    case WSTRING_END:
    case WSTRING_SIZE:
    case WSTRING_FINI: {
        /* Darwin i386 libstdc++ stores a pointer just past the three-word
         * length/capacity/refcount header; wchar_t is four bytes. */
        uint32_t *str = bridge_pointer(process, args[0], 4, 1);
        if (!str || (args[0] & 3)) return 0;
        if (op == WSTRING_INIT) {
            *str = EMPTY_STRING_REP + 12;
            return args[0];
        }
        if (*str < 12 || (*str & 3)) return 0;
        uint32_t rep = *str - 12;
        uint32_t *old = bridge_pointer(process, rep, 12, 1);
        if (!old || old[0] > STRING_LIMIT) return 0;
        if (op == WSTRING_SIZE) return old[0];
        if (op == WSTRING_BEGIN) return *str;
        if (op == WSTRING_END) return *str + old[0] * 4;
        if (op == WSTRING_RESIZE) {
            if (args[1] > STRING_LIMIT) return 0;
            size_t bytes = 16 + args[1] * 4;
            size_t keep = MIN(old[0], args[1]) * 4;
            const void *src = bridge_pointer(process, *str, keep, 0);
            if (keep && !src) return 0;
            uint32_t next = bridge_malloc(process, bytes);
            uint32_t *data = bridge_pointer(process, next, bytes, 1);
            if (!data) return 0;
            memset(data, 0, bytes);
            data[0] = data[1] = args[1];
            if (keep) memcpy(data + 3, src, keep);
            *str = next + 12;
        }
        if (rep != EMPTY_STRING_REP) {
            if ((int32_t)old[2] > 0) --old[2];
            else bridge_free(process, rep);
        }
        return args[0];
    }
    case STRING_INIT:
    case STRING_COPY:
    case STRING_ASSIGN:
    case STRING_APPEND:
    case STRING_APPEND_BYTES:
    case STRING_APPEND_CHARS:
    case STRING_RESERVE:
        return legacy_string(process, op, args);
    case STRING_FINI:
    case STRING_FREE_REP:
        return 0; /* Bump allocations live until guest teardown. */
    case C_SCANDIR: {
        if (args[2] && args[2] != base + thunk_offsets[C_ALPHASORT]) {
            set_guest_errno(process, ENOTSUP);
            return -1;
        }
        char *path = guest_string_copy(process, args[0], NULL);
        if (!path || !bridge_pointer(process, args[1], 4, 1)) {
            free(path);
            set_guest_errno(process, EFAULT);
            return -1;
        }
        struct dirent **entries = NULL;
        int count = scandir(path, &entries, NULL, args[2] ? alphasort : NULL);
        int error = errno;
        free(path);
        if (count < 0) {
            set_guest_errno(process, error);
            return -1;
        }
        _Static_assert(offsetof(struct dirent, d_name) == 21, "Darwin dirent64");
        uint32_t list = bridge_malloc(process, (size_t)count * 4);
        uint32_t *slots = bridge_pointer(process, list, (size_t)count * 4, 1);
        int ok = slots || !count;
        for (int i = 0; i < count; i++) {
            if (ok) {
                size_t bytes = 22 + entries[i]->d_namlen;
                slots[i] = copy_out(process, bridge_malloc(process, bytes),
                                    (const char *)entries[i], bytes);
                ok = slots[i] != 0;
            }
            free(entries[i]);
        }
        free(entries);
        if (!ok) return -1;
        mom_process_write(process, args[1], &list, 4);
        return count;
    }
    case C_ALPHASORT: {
        uint32_t a, b;
        if (mom_process_read(process, args[0], &a, 4) != MRC_OK ||
            mom_process_read(process, args[1], &b, 4) != MRC_OK)
            return 0;
        /* Darwin dirent64.d_name follows ino, seekoff, reclen, namlen, type. */
        char *left = guest_string_copy(process, (uint64_t)a + 21, NULL);
        char *right = guest_string_copy(process, (uint64_t)b + 21, NULL);
        int result = left && right ? strcoll(left, right) : 0;
        free(left);
        free(right);
        return result;
    }
    case CPP_IO_INIT:
        io_users++;
        return 0;
    case CPP_IO_FINI:
        if (io_users && !--io_users) {
            fflush(stdout);
            fflush(stderr);
        }
        return 0;
    case OS_BARRIER:
        __sync_synchronize();
        return 0;
    case CPP_NEXT_PRIME: {
        uint32_t n = args[0];
        if (n <= 2) return n ? 2 : 0;
        for (n |= 1; n >= 3; n += 2) {
            uint32_t d = 3;
            while (d <= n / d && n % d) d += 2;
            if (d > n / d) return n;
        }
        return 0;
    }
    case CPP_STR_COMPARE: {
        uint32_t w[3];
        if (mom_process_read(process, args[0], w, sizeof(w))) return 0;
        size_t len = w[0] & 1 ? w[1] : (w[0] & 255) >> 1;
        if (args[1] > len) return 0;
        len = MIN(len - args[1], args[2]);
        size_t count = MIN(len, args[4]);
        uint64_t start = w[0] & 1 ? w[2] : args[0] + 1;
        void *x = bridge_pointer(process, start + args[1], count, 0);
        void *y = bridge_pointer(process, args[3], count, 0);
        int cmp = count && x && y ? memcmp(x, y, count) : 0;
        return cmp ? cmp : (len > args[4]) - (len < args[4]);
    }
    case TLV_BOOTSTRAP: {
        uint32_t desc[3];
        if (mom_process_read(process, args[0], desc, sizeof(desc)) || !desc[1]) return 0;
        guest_thread_t *thread = &threads[current_thread];
        for (size_t i = 0; i < 32; ++i) {
            if (thread->tlv[i].key == desc[1]) return thread->tlv[i].address + desc[2];
            if (!thread->tlv[i].key) {
                uint32_t addr = bridge_malloc(process, 65536);
                if (!addr || desc[2] >= 65536) return 0;
                memset(bridge_pointer(process, addr, 65536, 1), 0, 65536);
                thread->tlv[i].key = desc[1];
                thread->tlv[i].address = addr;
                return addr + desc[2];
            }
        }
        return 0;
    }
    case CPP_STR_AT: {
        uint32_t w[3];
        if (mom_process_read(process, args[0], w, sizeof(w))) return 0;
        size_t len = w[0] & 1 ? w[1] : (w[0] & 255) >> 1;
        if (args[1] >= len) return 0;
        /* basic_string::at returns a reference, not the character value. */
        uint64_t address = (w[0] & 1 ? w[2] : args[0] + 1) + args[1];
        return address <= UINT32_MAX && bridge_pointer(process, address, 1, 0) ? address : 0;
    }
    case CPP_STR_FIND:
    case CPP_STR_RFIND:
        return (int32_t)libcxx_find(process, args, op == CPP_STR_RFIND);
    case CPP_STR_COMPARE_CSTR:
        return libcxx_compare_cstr(process, args);
    case CPP_STRING_INIT: case CPP_STR_CAP: case CPP_STR_APPEND: case CPP_STR_APPEND_N:
    case CPP_STR_COPY: case CPP_STR_RESIZE: case CPP_STR_ASSIGN: case CPP_STR_RESERVE:
    case CPP_STR_PUSH: case CPP_STR_ASSIGN_N: case CPP_STR_SUBSTR:
    case CPP_STR_ASSIGN_CSTR: case CPP_STR_APPEND_FILL: case CPP_STR_ERASE:
        return libcxx_string(process, op, args);
    case CPP_STRING_DESTROY: {
        /* Darwin i386 libc++: short strings inline, long strings own word 2. */
        uint32_t words[3];
        if (!mom_process_read(process, args[0], words, sizeof(words)) && (words[0] & 1))
            bridge_free(process, words[2]);
        return 0;
    }
    case CPP_BAD_ALLOC_DESTROY:
    case CPP_BAD_ALLOC_DELETE:
        return 0; /* No owned fields; guest heap is bump-allocated. */
    case CPP_BAD_ALLOC_WHAT:
        return base + BAD_ALLOC_TYPEINFO + 32;
    case CPP_EXCHANGE_ADD: {
        int32_t *value = bridge_pointer(process, args[0], 4, 1);
        if (!value || (args[0] & 3)) return 0;
        return __atomic_fetch_add(value, (int32_t)args[1], __ATOMIC_SEQ_CST);
    }
    case CPP_DYNAMIC_CAST:
        return guest_dynamic_cast(process, args);
    case CPP_UNCAUGHT:
        /* A throw stops the guest before any unwind can be in progress. */
        return 0;
    case CPP_SET_NEW_HANDLER: {
        uint32_t previous = new_handler;
        new_handler = args[0];
        return previous;
    }
    case C_SWSCANF:
    case C_SSCANF: {
        char *strings[2] = {0};
        for (int i = 0; i < 2; i++) {
            if (op == C_SSCANF) {
                strings[i] = guest_string_copy(process, args[i], NULL);
                continue;
            }
            /* Both scanners support numeric conversions and ASCII literals. */
            const wchar_t *wide = wide_input(process, args[i], STRING_LIMIT);
            if (!wide) break;
            size_t length = wcslen(wide);
            strings[i] = malloc(length + 1);
            if (!strings[i]) break;
            for (size_t j = 0; j <= length; j++) {
                if ((uint32_t)wide[j] > 127) {
                    strings[i][j] = 0;
                    break;
                }
                strings[i][j] = (char)wide[j];
            }
        }
        char *input = strings[0], *format = strings[1];
        int matched = 0;
        char *s = input;
        for (char *f = format; s && f && *f; f++) {
            if (isspace((unsigned char)*f)) {
                while (isspace((unsigned char)*s)) s++;
            } else if (*f != '%' || f[1] == '%') {
                if (*f == '%') f++;
                if (*s++ != *f) break;
            } else {
                f++;
                size_t width = 0;
                while (isdigit((unsigned char)*f)) {
                    if (width < STRING_LIMIT) width = width * 10 + (*f - '0');
                    f++;
                }
                if (!*f || !strchr("diuxXfFeEgGs", *f)) break;
                while (isspace((unsigned char)*s)) s++;
                if (!*s) {
                    if (!matched) matched = EOF;
                    break;
                }
                uint32_t dest;
                if (mom_process_read(process, args[2] + matched * 4, &dest, 4) != MRC_OK) break;
                if (*f == 's') {
                    size_t n = 0;
                    while ((!width || n < width) && s[n] && !isspace((unsigned char)s[n])) n++;
                    char *out = bridge_pointer(process, dest, n + 1, 1);
                    if (!out) break;
                    memcpy(out, s, n);
                    out[n] = 0;
                    s += n;
                    matched++;
                    continue;
                }
                size_t span = width ? strnlen(s, width) : 0;
                char saved = s[span];
                if (width) s[span] = 0;
                char *end;
                uint32_t word;
                if (strchr("fFeEgG", *f)) {
                    float value = strtof(s, &end);
                    memcpy(&word, &value, 4);
                } else {
                    int radix = *f == 'i' ? 0 : (*f == 'x' || *f == 'X') ? 16 : 10;
                    word = strtoul(s, &end, radix);
                }
                if (width) s[span] = saved;
                if (end == s || mom_process_write(process, dest, &word, 4) != MRC_OK) break;
                matched++;
                s = end;
            }
        }
        free(input);
        free(format);
        return matched;
    }
    case C_SWPRINTF:
    case C_VSWPRINTF: {
        const wchar_t *format = wide_input(process, args[2], STRING_LIMIT);
        if (!format || !args[1] || args[1] > STRING_LIMIT) return -1;
        locale_t utf8 = newlocale(LC_CTYPE_MASK, "UTF-8", NULL);
        if (!utf8) return -1;
        locale_t previous = uselocale(utf8);
        size_t bytes = wcstombs(NULL, format, 0);
        char *fmt = bytes <= STRING_LIMIT ? malloc(bytes + 1) : NULL;
        size_t capacity = args[1] * 4;
        char *out = malloc(capacity);
        int result = -1;
        if (fmt && out && wcstombs(fmt, format, bytes + 1) == bytes) {
            int count = format_i386(process, out, capacity, fmt, args[3]);
            if (count >= 0 && (size_t)count < capacity) {
                size_t length = mbstowcs(NULL, out, 0);
                if (length < args[1] && !(args[0] & 3)) {
                    wchar_t *dst = bridge_pointer(process, args[0], (length + 1) * 4, 1);
                    if (dst) result = (int)mbstowcs(dst, out, length + 1);
                }
            }
        }
        free(fmt);
        free(out);
        uselocale(previous);
        freelocale(utf8);
        return result;
    }
    case C_LOCALTIME_R:
    case C_GMTIME_R: {
        int32_t seconds;
        if (mom_process_read(process, args[0], &seconds, 4)) return 0;
        time_t value = seconds;
        struct tm tm;
        struct tm *result = op == C_LOCALTIME_R ? localtime_r(&value, &tm) : gmtime_r(&value, &tm);
        return result && !write_guest_tm(process, args[1], result) ? (int32_t)args[1] : 0;
    }
    case C_LOCALTIME:
    case C_GMTIME: {
        time_t value = (int32_t)args[0];
        struct tm tm;
        struct tm *result = op == C_LOCALTIME ? localtime_r(&value, &tm) : gmtime_r(&value, &tm);
        if (!result) return 0;
        uint32_t addr = dummy_storage(process, op == C_LOCALTIME ? "localtime static" : "gmtime static", 48, NULL);
        return addr && !write_guest_tm(process, addr, result) ? (int32_t)addr : 0;
    }
    case C_MKTIME: {
        struct tm tm = {0};
        /* Darwin's first nine tm members are ints on both ABIs. */
        if (mom_process_read(process, args[0], &tm, 9 * 4)) return -1;
        time_t value = mktime(&tm);
        if (value < INT32_MIN || value > INT32_MAX) {
            set_guest_errno(process, EOVERFLOW);
            return -1;
        }
        int32_t offset = tm.tm_gmtoff;
        if (mom_process_write(process, args[0], &tm, 9 * 4) ||
            mom_process_write(process, args[0] + 36, &offset, 4)) return -1;
        return value;
    }
    case C_PUTS: {
        char *text = guest_string_copy(process, args[0], NULL);
        if (!text) return EOF;
        int result = puts(text);
        free(text);
        return result;
    }
    case C_ASPRINTF:
    case C_VASPRINTF:
    case C_VFPRINTF:
    case C_VPRINTF:
    case C_VSNPRINTF:
    case C_VSNPRINTF_CHK:
    case C_SNPRINTF:
    case C_SPRINTF:
    case C_PRINTF:
    case C_FPRINTF: {
        unsigned last = calls[op].words - 1;
        if (op == C_VSNPRINTF_CHK && args[1] > args[3]) return -1;
        int file_stream = op == C_FPRINTF || op == C_VFPRINTF;
        int stream = op == C_PRINTF || file_stream || op == C_VPRINTF;
        int allocate = op == C_ASPRINTF || op == C_VASPRINTF;
        size_t cap = allocate || stream || op == C_SPRINTF ? STRING_LIMIT + 1 : args[1];
        if (cap > STRING_LIMIT + 1) cap = STRING_LIMIT + 1;
        char *fmt = guest_string_copy(process, args[last - 1], NULL);
        char *out = malloc(cap ? cap : 1);
        int count = fmt && out ? format_i386(process, out, cap, fmt, args[last]) : -1;
        if (allocate) {
            uint32_t dst = 0;
            if (count >= 0 && (size_t)count < cap)
                dst = copy_out(process, bridge_malloc(process, count + 1), out, count + 1);
            if (mom_process_write(process, args[0], &dst, 4) || !dst) {
                bridge_free(process, dst);
                count = -1;
            }
        } else if (count >= 0 && stream) {
            FILE *file = file_stream ? guest_file(process, args[0]) : stdout;
            if (!file || (size_t)count >= cap || fwrite(out, 1, count, file) != (size_t)count)
                count = -1;
            else if (file == stdout && count && out[count - 1] == '\n')
                fflush(file);
        } else if (count >= 0 && cap) {
            size_t bytes = (size_t)count < cap ? (size_t)count + 1 : cap;
            if (!copy_out(process, args[0], out, bytes)) count = -1;
        }
        free(fmt);
        free(out);
        if (count < 0) set_guest_errno(process, EINVAL);
        return count;
    }
    case C_RAND:
        return rand_r(&random_seed);
    case C_SRAND:
        random_seed = args[0];
        return 0;
    case C_FIXUNSDFDI: {
        double value = double_from_words(args, 0);
        return return_u64(process, !(value > 0) ? 0 :
                                   value >= 0x1p64 ? UINT64_MAX : (uint64_t)value);
    }
    case C_ATOLL: {
        char *text = guest_string_copy(process, args[0], NULL);
        int64_t value = text ? atoll(text) : 0;
        free(text);
        return return_u64(process, value);
    }
    case C_ATOMIC_CAS64: {
        uint64_t *ptr = bridge_pointer(process, args[4], 8, 1);
        if (!ptr || (args[4] & 7)) return 0;
        uint64_t expected = u64_from_words(args, 0);
        uint64_t replacement = u64_from_words(args, 2);
        return __atomic_compare_exchange_n(ptr, &expected, replacement, 0,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    case C_FGETC: {
        FILE *file = guest_file(process, args[0]);
        if (!file) set_guest_errno(process, EBADF);
        return file ? fgetc(file) : EOF;
    }
    case C_USLEEP:
        threads[current_thread].state = WAIT_DELAY;
        threads[current_thread].deadline = wall_ns() + (uint32_t)args[0] * 1000ULL;
        return 0;
    case C_GETPID:
        return getpid();
    case C_MACH_THREAD_SELF:
        return 1;
    case C_FORK:
        /* Returning zero would run the child path in the main process. */
        set_guest_errno(process, ENOSYS);
        return -1;
    case C_PTHREAD_ATFORK:
        return 0;
    case C_ATEXIT:
        return 0;
    case C_IOCTL:
        set_guest_errno(process, ENOTTY);
        return (uint32_t)-1;
    case C_YIELD:
        return 0;
    case THREAD_SELF:
        return thread_token(current_thread);
    case ATTR_INIT:
    case ATTR_DESTROY:
    case ATTR_STACK_SIZE:
    case ATTR_DETACH: {
        uint32_t *attr = bridge_pointer(process, args[0], 8, 1);
        if (!attr || (args[0] & 3)) return EINVAL;
        if (op == ATTR_INIT || op == ATTR_DESTROY) {
            attr[0] = op == ATTR_INIT ? THREAD_STACK : 0;
            attr[1] = 0;
        } else if (op == ATTR_STACK_SIZE) {
            if (args[1] < 16384 || args[1] > MOM_I386_BRIDGE_HEAP_SIZE)
                return EINVAL;
            attr[0] = args[1];
        } else {
            if (args[1] != PTHREAD_CREATE_DETACHED && args[1] != PTHREAD_CREATE_JOINABLE)
                return EINVAL;
            attr[1] = args[1] == PTHREAD_CREATE_DETACHED;
        }
        return 0;
    }
    case THREAD_POLICY:
        return KERN_NOT_SUPPORTED;
    case THREAD_RESUME: {
        unsigned id = args[0] - 0x100;
        if (id >= THREAD_LIMIT || threads[id].state != SUSPENDED) return KERN_INVALID_ARGUMENT;
        threads[id].state = READY;
        return KERN_SUCCESS;
    }
    case THREAD_SUSPENDED:
    case MP_TASK:
    case THREAD_CREATE: {
        uint32_t attr[2] = {THREAD_STACK, 0};
        uint32_t task[8] = {0};
        uint64_t start[4];
        if (op == MP_TASK) {
            if (mom_process_read(process, args[0], task, sizeof(task))) return paramErr;
            start[0] = task[7];
            start[1] = 0;
            start[2] = task[0];
            start[3] = task[1];
            args = start;
            attr[0] = MAX(THREAD_STACK, task[2]);
            attr[1] = 1;
        }
        if (args[1] && mom_process_read(process, args[1], attr, 8) != MRC_OK)
            return EINVAL;
        if (attr[0] < 16384 || attr[0] > MOM_I386_BRIDGE_HEAP_SIZE) return EINVAL;
        uint32_t size = (attr[0] + 15) & ~15u;
        if (!args[2] || !bridge_pointer(process, args[0], 4, 1)) return EINVAL;
        for (unsigned i = 1; i < THREAD_LIMIT; i++) {
            guest_thread_t *t = &threads[i];
            if (t->state != UNUSED) continue;
            uint32_t stack = t->stack_size >= size ? t->stack : bridge_malloc(process, size);
            if (!stack) return EAGAIN;
            /* pop eax,ebx,esi,edi,ebp; ret -> start(arg), esp % 16 == 12 */
            uint32_t frame[] = {0, 0, 0, 0, 0, args[2], base + THREAD_EXIT_OFFSET, args[3]};
            uint32_t sp = stack + size - 44;
            uint32_t token = thread_token(i);
            if (mom_process_write(process, sp, frame, sizeof(frame)) != MRC_OK ||
                mom_process_write(process, args[0], &token, 4) != MRC_OK)
                return EINVAL;
            *t = (guest_thread_t){.state = op == THREAD_SUSPENDED ? SUSPENDED : READY,
                                   .stack = stack, .sp = sp,
                                  .completion_queue = task[3],
                                  .stack_size = size, .detached = !!attr[1],
                                  .signal_mask = threads[current_thread].signal_mask};
            for (size_t k = 0; k < sizeof(thread_keys) / sizeof(thread_keys[0]); k++)
                thread_keys[k].value[i] = 0;
            return 0;
        }
        return EAGAIN;
    }
    case THREAD_EXIT:
        if (threads[current_thread].completion_queue) {
            uint32_t *queue = bridge_allocation(process, threads[current_thread].completion_queue);
            if (queue && queue[0] == 16 && queue[4] == 0x4d500001) queue[6] = 1;
        }
        threads[current_thread].result = args[0];
        threads[current_thread].state = threads[current_thread].detached ? UNUSED : FINISHED;
        return 0;
    case THREAD_MACH:
    case THREAD_FROM_MACH:
    case THREAD_GET_SCHED:
    case THREAD_SET_SCHED:
    case THREAD_DETACH:
    case THREAD_JOIN: {
        if (op == THREAD_FROM_MACH) {
            unsigned id = (uint32_t)args[0] - 0x100;
            return id < THREAD_LIMIT && threads[id].state != UNUSED ? thread_token(id) : 0;
        }
        if (args[0] < thread_token(0) || args[0] >= thread_token(THREAD_LIMIT) ||
            (args[0] & 3)) return ESRCH;
        unsigned id = (args[0] - thread_token(0)) / 4;
        if (threads[id].state == UNUSED) return ESRCH;
        if (op == THREAD_MACH) return 0x100 + id;
        if (op == THREAD_GET_SCHED) {
            if (mom_process_write(process, args[1], &threads[id].policy, 4) != MRC_OK ||
                mom_process_write(process, args[2], &threads[id].priority, 4) != MRC_OK)
                return EINVAL;
            return 0;
        }
        if (op == THREAD_SET_SCHED) {
            if (mom_process_read(process, args[2], &threads[id].priority, 4) != MRC_OK)
                return EINVAL;
            threads[id].policy = args[1];
            return 0;
        }
        if (threads[id].detached) return EINVAL;
        if (op == THREAD_DETACH) {
            threads[id].detached = 1;
            if (threads[id].state == FINISHED) threads[id].state = UNUSED;
            return 0;
        }
        if (id == current_thread) return EDEADLK;
        if (args[1] && !bridge_pointer(process, args[1], 4, 1)) return EINVAL;
        threads[current_thread].join = id;
        threads[current_thread].result_ptr = args[1];
        threads[current_thread].state = WAIT_JOIN;
        return 0;
    }
    case THREAD_EQUAL: return args[0] == args[1];
    case CPP_STEADY: return return_u64(process, clock_gettime_nsec_np(CLOCK_MONOTONIC));
    case CPP_SYSTEM: return return_u64(process, wall_ns() / 1000);
    case CPP_RECURSIVE: {
        uint32_t lock[] = {0x4d4f4d58, PTHREAD_MUTEX_RECURSIVE, 0, 0};
        return mom_process_write(process, args[0], lock, sizeof(lock)) ? 0 : args[0];
    }
    case CPP_WAIT:
    case COND_WAIT:
    case COND_TIMEDWAIT: {
        uint32_t mutex = args[1];
        if (op == CPP_WAIT && mom_process_read(process, args[1], &mutex, 4)) return EINVAL;
        uint32_t *lock = bridge_pointer(process, mutex, 16, 1);
        if (!lock || (mutex & 3) || !bridge_pointer(process, args[0], 4, 1))
            return EINVAL;
        if (lock[2] != 1 || lock[3] != current_thread) return EPERM;
        guest_thread_t *t = &threads[current_thread];
        t->deadline = 0;
        if (op == CPP_WAIT) {
            t->deadline = (args[3] << 32) | (uint32_t)args[2];
            if (t->deadline <= wall_ns()) return ETIMEDOUT;
        } else if (op == COND_TIMEDWAIT) {
            int32_t ts[2];
            if (mom_process_read(process, args[2], ts, sizeof(ts)) != MRC_OK ||
                ts[1] < 0 || ts[1] >= 1000000000) return EINVAL;
            if (ts[0] <= 0) return ETIMEDOUT;
            t->deadline = (uint64_t)ts[0] * 1000000000 + ts[1];
        }
        lock[2] = 0;
        t->condition = args[0];
        t->mutex = mutex;
        t->state = WAIT_COND;
        return 0;
    }
    case COND_ATTR_INIT:
    case COND_ATTR_DESTROY: {
        uint32_t tag = op == COND_ATTR_INIT ? 0x4d434154 : 0;
        return mom_process_write(process, args[0], &tag, 4) ? EINVAL : 0;
    }
    case COND_INIT:
    case COND_DESTROY:
    case COND_SIGNAL:
    case COND_BROADCAST: {
        uint32_t *cond = bridge_pointer(process, args[0], 4, 1);
        if (!cond || (args[0] & 3)) return EINVAL;
        if (op == COND_INIT) {
            uint32_t tag;
            if (args[1] && (mom_process_read(process, args[1], &tag, 4) || tag != 0x4d434154))
                return ENOTSUP;
            *cond = 0x4d4f4d43;
        } else if (op == COND_DESTROY) {
            *cond = 0;
        } else {
            for (unsigned i = 0; i < THREAD_LIMIT; i++) {
                if (threads[i].state != WAIT_COND || threads[i].condition != args[0])
                    continue;
                threads[i].state = WAIT_LOCK;
                if (op == COND_SIGNAL) break;
            }
        }
        return 0;
    }
    case KEY_CREATE: {
        uint32_t *key = bridge_pointer(process, args[0], 4, 1);
        if (!key) return EINVAL;
        for (uint32_t i = 1; i < sizeof(thread_keys) / sizeof(thread_keys[0]); i++) {
            if (thread_keys[i].used) continue;
            thread_keys[i].used = 1;
            memset(thread_keys[i].value, 0, sizeof(thread_keys[i].value));
            memcpy(key, &i, 4);
            return 0;
        }
        return EAGAIN;
    }
    case KEY_DELETE:
    case KEY_SET:
    case KEY_GET:
        if (args[0] >= sizeof(thread_keys) / sizeof(thread_keys[0]) ||
            !thread_keys[args[0]].used)
            return op == KEY_GET ? 0 : EINVAL;
        if (op == KEY_GET) return thread_keys[args[0]].value[current_thread];
        if (op == KEY_SET) thread_keys[args[0]].value[current_thread] = args[1];
        else thread_keys[args[0]].used = 0;
        return 0;
    case MUTEX_ATTR_INIT:
    case MUTEX_ATTR_TYPE:
    case MUTEX_ATTR_DESTROY: {
        uint32_t *type = bridge_pointer(process, args[0], 4, 1);
        if (!type || (args[0] & 3)) return EINVAL;
        if (op == MUTEX_ATTR_TYPE && args[1] > PTHREAD_MUTEX_RECURSIVE)
            return EINVAL;
        *type = op == MUTEX_ATTR_TYPE ? args[1] : PTHREAD_MUTEX_DEFAULT;
        return 0;
    }
    case MUTEX_INIT:
    case MUTEX_LOCK:
    case MUTEX_TRY:
    case MUTEX_UNLOCK:
    case MUTEX_DESTROY: {
        /* Guest storage: signature, type, recursion depth, owner. */
        uint32_t *lock = bridge_pointer(process, args[0], 16, 1);
        if (!lock || (args[0] & 3)) return EINVAL;
        const uint32_t magic = 0x4d4f4d58;
        if (op == MUTEX_INIT || lock[0] != magic) {
            uint32_t type = PTHREAD_MUTEX_DEFAULT;
            if (op == MUTEX_INIT && args[1]) {
                void *attr = bridge_pointer(process, args[1], 4, 0);
                if (!attr) return EINVAL;
                memcpy(&type, attr, 4);
            } else if (op != MUTEX_INIT && lock[0] == 0x32aaaba2) {
                type = PTHREAD_MUTEX_RECURSIVE;
            }
            lock[0] = magic;
            lock[1] = type;
            lock[2] = 0;
        }
        if (op == MUTEX_INIT) return 0;
        if (op == MUTEX_DESTROY) {
            if (lock[2]) return EBUSY;
            lock[0] = 0;
            return 0;
        }
        if (op == MUTEX_UNLOCK) {
            if (!lock[2] || lock[3] != current_thread) return EPERM;
            lock[2]--;
            return 0;
        }
        if (lock[2] && lock[3] != current_thread) {
            if (op == MUTEX_TRY) return EBUSY;
            threads[current_thread].state = WAIT_LOCK;
            threads[current_thread].mutex = args[0];
            return 0;
        }
        if (lock[2] && lock[1] != PTHREAD_MUTEX_RECURSIVE)
            return op == MUTEX_TRY ? EBUSY : EDEADLK;
        if (lock[2] == UINT32_MAX) return EAGAIN;
        lock[2]++;
        lock[3] = current_thread;
        return 0;
    }
    case GXX_PERSONALITY:
        return 8; /* _URC_CONTINUE_UNWIND: no guest catch support yet. */
    case CXA_ATEXIT: {
        uint32_t *head = bridge_pointer(process, DTOR_HEAD, 4, 1);
        if (!head || !args[0]) return -1;
        uint32_t node = bridge_malloc(process, 16);
        uint32_t *record = bridge_pointer(process, node, 16, 1);
        if (!record) return -1;
        record[0] = *head;
        record[1] = args[0];
        record[2] = args[1];
        record[3] = args[2];
        *head = node;
        return 0;
    }
    case CXA_ALLOC_EXC:
        return bridge_malloc(process, args[0] ? args[0] : 1);
    case CXA_FREE_EXC:
        bridge_free(process, args[0]);
        return 0;
    case CXA_GUARD_ACQUIRE:
    case CXA_GUARD_RELEASE:
    case CXA_GUARD_ABORT: {
        /* Byte zero signals completed initialization. */
        uint8_t *guard = bridge_pointer(process, args[0], 8, 1);
        if (!guard) return 0;
        if (operation == MOM_I386_FRAMEWORK_FIRST_OP + CXA_GUARD_ACQUIRE)
            return !guard[0];
        guard[0] = operation == MOM_I386_FRAMEWORK_FIRST_OP + CXA_GUARD_RELEASE;
        return 0;
    }
    case LIBCXX_THREAD_STRUCT_CTOR:
        return args[0];
    case LIBCXX_THREAD_LOCAL_DATA: {
        static uint32_t tls_data;
        if (!tls_data) {
            tls_data = bridge_malloc(process, 256);
            if (tls_data) {
                void *p = bridge_pointer(process, tls_data, 256, 1);
                if (p) memset(p, 0, 256);
            }
        }
        return tls_data;
    }
    case C_MASKRUNE:
        return __maskrune((int32_t)args[0], (uint32_t)args[1]);
    case CF_GET_TYPE: {
        CFTypeRef object = guest_object(process, args[0]);
        return object ? (uint32_t)CFGetTypeID(object) : 0;
    }
    case CF_RELEASE: {
        size_t index = 0;
        if (find_handle(process, args[0], &index)) {
            if (handles[index].kind != HANDLE_CF) return -EINVAL;
            if (cf_extra_refs[index]) {
                --cf_extra_refs[index];
                return 0;
            }
            matching_dicts[index] = NULL;
            CFRelease((CFTypeRef)handles[index].object);
            handles[index].kind = HANDLE_FREE;
            handles[index].object = NULL;
            return 0;
        }
        /* Process-lifetime constants and borrowed Get-rule values. */
        if (args[0] >= borrowed_base && borrowed_base &&
            args[0] - borrowed_base < 4 * borrowed_count &&
            !((args[0] - borrowed_base) & 3))
            return 0;
        return guest_constant(base, args[0]) ? 0 : -EINVAL;
    }
    case CF_ARRAY_TYPE:
        return (uint32_t)CFArrayGetTypeID();
    case CF_DICTIONARY_TYPE:
        return (uint32_t)CFDictionaryGetTypeID();
    case CF_STRING_LENGTH: {
        CFStringRef string = guest_string(process, args[0]);
        return string ? CFStringGetLength(string) : -1;
    }
    case CF_STRING_GET_CSTR: {
        CFStringRef string = guest_string(process, args[0]);
        int32_t size = (int32_t)args[2];
        if (!string || size <= 0) return 0;
        CFStringEncoding enc = args[3];
        CFIndex capacity = CFStringGetMaximumSizeForEncoding(CFStringGetLength(string), enc);
        if (capacity < 0) return 0;
        size_t bytes = MIN((size_t)size, (size_t)capacity + 1);
        char *buffer = malloc(bytes);
        if (!buffer) return 0;
        int ok = CFStringGetCString(string, buffer, bytes, enc) &&
                 !mom_process_write(process, args[1], buffer, strlen(buffer) + 1);
        free(buffer);
        return ok;
    }
    case CF_STRING_COMPARE: {
        CFStringRef left = guest_string(process, args[0]);
        CFStringRef right = guest_string(process, args[1]);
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
    case CF_STRING_CREATE_WITH_CSTRING: {
        if (!args[1]) return 0;
        char *source = guest_string_copy(process, args[1], NULL);
        if (!source) return 0;
        CFStringRef string = CFStringCreateWithCString(
            NULL, source, (CFStringEncoding)args[2]);
        free(source);
        return string ? (int64_t)wrap_object(process, string, 0) : 0;
    }
    case CF_ARRAY_GET_COUNT: {
        CFArrayRef array = (CFArrayRef)guest_typed(
            process, args[0], CFArrayGetTypeID());
        return array ? CFArrayGetCount(array) : 0;
    }
    case CF_ARRAY_GET_VALUE_AT_INDEX: {
        CFArrayRef array = (CFArrayRef)guest_typed(
            process, args[0], CFArrayGetTypeID());
        CFIndex index = (int32_t)args[1];
        if (!array || index < 0 || index >= CFArrayGetCount(array)) return 0;
        return borrowed_object(process, CFArrayGetValueAtIndex(array, index));
    }
    case CF_DICTIONARY_GET_VALUE: {
        CFDictionaryRef dictionary = (CFDictionaryRef)guest_typed(
            process, args[0], CFDictionaryGetTypeID());
        CFTypeRef key = guest_object(process, args[1]);
        if (!dictionary) return 0;
        CFStringRef literal = NULL;
        if (!key) {
            uint32_t fields[4];
            if (mom_process_read(process, args[1], fields, sizeof(fields)) || fields[3] > 1024)
                return 0;
            const UInt8 *data = bridge_pointer(process, fields[2], fields[3], 0);
            if (!data) return 0;
            key = literal = CFStringCreateWithBytes(NULL, data, fields[3], kCFStringEncodingUTF8, false);
        }
        CFTypeRef value = key ? CFDictionaryGetValue(dictionary, key) : NULL;
        if (literal) CFRelease(literal);
        return borrowed_object(process, value);
    }
    case CF_DICTIONARY_GET_VALUE_IF_PRESENT: {
        CFDictionaryRef dictionary = (CFDictionaryRef)guest_typed(
            process, args[0], CFDictionaryGetTypeID());
        CFTypeRef key = guest_object(process, args[1]);
        if (!dictionary || !key || !args[2]) return 0;
        CFTypeRef found = NULL;
        Boolean present =
            CFDictionaryGetValueIfPresent(dictionary, key, &found);
        uint32_t token =
            present ? (uint32_t)wrap_object(process, found, 1) : 0;
        if (!copy_out(process, args[2], (const char *)&token, sizeof(token)))
            return 0;
        return present ? 1 : 0;
    }
    case CF_NUMBER_GET_VALUE: {
        CFNumberRef number = (CFNumberRef)guest_typed(
            process, args[0], CFNumberGetTypeID());
        CFNumberType host_type = 0;
        size_t size = 0;
        if (!number ||
            !number_layout((int32_t)args[1], &host_type, &size))
            return 0;
        union {
            int64_t sint;
            double fp;
        } value;
        memset(&value, 0, sizeof(value));
        if (!CFNumberGetValue(number, host_type, &value)) return 0;
        return copy_out(process, args[2], (const char *)&value, size) ? 1 : 0;
    }
    case CF_NUMBER_CREATE: {
        CFNumberType host_type = 0;
        size_t size = 0;
        if (!args[2] || !number_layout((int32_t)args[1], &host_type, &size))
            return 0;
        const void *value = bridge_pointer(process, args[2], size, 0);
        if (!value) return 0;
        CFNumberRef number = CFNumberCreate(NULL, host_type, value);
        return number ? (int64_t)wrap_object(process, number, 0) : 0;
    }
    case BUNDLE_EXEC_URL: {
        CFBundleRef bundle = (CFBundleRef)guest_typed(process, args[0], CFBundleGetTypeID());
        return bundle ? wrap_object(process, CFBundleCopyExecutableURL(bundle), 0) : 0;
    }
    case URL_FS_REP: {
        CFURLRef url = (CFURLRef)guest_typed(process, args[0], CFURLGetTypeID());
        UInt8 *dst = bridge_pointer(process, args[2], args[3], 1);
        return url && dst && CFURLGetFileSystemRepresentation(url, args[1], dst, args[3]);
    }
    case CF_BUNDLE_GET_MAIN_BUNDLE:
        if (!app_bundle) return wrap_object(process, CFBundleGetMainBundle(), 1);
        if (!app_token || guest_object(process, app_token) != app_bundle)
            app_token = wrap_object(process, app_bundle, 1);
        return app_token;
    case CF_CHARSET:
        if (!args[0] || args[0] > kCFCharacterSetNewline) return 0;
        return 0x43460000u | args[0];
    case CF_MEMBER: {
        unsigned id = args[0] ^ 0x43460000u;
        if (!id || id > kCFCharacterSetNewline) return 0;
        return CFCharacterSetIsCharacterMember(CFCharacterSetGetPredefined(id), args[1]);
    }
    case URL_FROM_PATH: {
        CFStringRef path = copy_file_string(process, args[1]);
        if (!path) return 0;
        CFURLRef url = CFURLCreateWithFileSystemPath(NULL, path, args[2], args[3]);
        CFRelease(path);
        return wrap_object(process, url, 0);
    }
    case CF_UUID_CREATE: return wrap_object(process, CFUUIDCreate(NULL), 0);
    case CF_BUNDLE_ID: {
        CFBundleRef bundle = (CFBundleRef)guest_typed(process, args[0], CFBundleGetTypeID());
        return bundle ? borrowed_object(process, CFBundleGetIdentifier(bundle)) : 0;
    }
    case CF_STRING_FS: {
        CFStringRef str = copy_file_string(process, args[0]);
        if (!str) return 0;
        char *dst = bridge_pointer(process, args[1], args[2], 1);
        int ok = dst && CFStringGetFileSystemRepresentation(str, dst, args[2]);
        CFRelease(str);
        return ok;
    }
    case CF_STRING_MUTABLE:
        return wrap_object(process, CFStringCreateMutable(NULL, args[1]), 0);
    case CF_ARRAY_MUTABLE:
        return wrap_object(process, CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks), 0);
    case URL_FROM_BYTES: {
        const UInt8 *bytes = bridge_pointer(process, args[1], args[2], 0);
        if (!bytes || args[2] > PATH_MAX) return 0;
        return wrap_object(process, CFURLCreateFromFileSystemRepresentation(
                                      NULL, bytes, args[2], args[3]), 0);
    }
    case URL_COPY_PATH: {
        CFURLRef url = guest_typed(process, args[0], CFURLGetTypeID());
        return url ? wrap_object(process, CFURLCopyFileSystemPath(url, args[1]), 0) : 0;
    }
    case URL_APPEND: {
        CFURLRef url = guest_typed(process, args[1], CFURLGetTypeID());
        CFStringRef component = copy_file_string(process, args[2]);
        if (!component) return 0;
        CFURLRef result = url ? CFURLCreateCopyAppendingPathComponent(NULL, url, component, args[3]) : NULL;
        CFRelease(component);
        return wrap_object(process, result, 0);
    }
    case URL_STRING:
    case URL_LAST:
    case URL_PARENT: {
        CFURLRef url = guest_typed(process, args[op == URL_PARENT], CFURLGetTypeID());
        if (!url) return 0;
        if (op == URL_STRING) return borrowed_object(process, CFURLGetString(url));
        if (op == URL_LAST) return wrap_object(process, CFURLCopyLastPathComponent(url), 0);
        return wrap_object(process, CFURLCreateCopyDeletingLastPathComponent(NULL, url), 0);
    }
    case BUNDLE_FUNCTION: {
        CFStringRef function = copy_file_string(process, args[1]);
        if (!function) return 0;
        char name[256] = "_";
        int ok = CFStringGetCString(function, name + 1, sizeof(name) - 1, kCFStringEncodingASCII);
        CFRelease(function);
        if (!ok) return 0;
        MRC_LOGD("mom", "bundle function: %s", name);
        for (size_t i = 0; i < CALL_COUNT; ++i)
            if (thunk_offsets[i] && symbol_name_matches(name, calls[i].name))
                return stub_base(process) + thunk_offsets[i];
        return 0;
    }
    case BUNDLE_URL: case BUNDLE_RESOURCE: case BUNDLE_KEY:
    case URL_REF: case REF_URL: case REF_PATH: case REF_CATALOG:
    case PB_CATALOG: case REF_FOLDER: case REF_COMPARE: case REF_CHILD:
    case PB_VOLUME: case CLASSIC_FOLDER: case SPEC_REF:
    case FORK_NAME: case FORK_OPEN: case FORK_CLOSE: case FORK_READ: case FORK_WRITE:
    case FORK_SEEK: case FORK_TELL: case FORK_SIZE: case FORK_TRUNCATE: case REF_CREATE:
    case ITER_OPEN: case ITER_CLOSE: case ITER_BULK: case VOL_INFO:
    case REF_RENAME: case REF_DELETE:
        return legacy_file_call(process, op, args);
    case GLU_CHECK: {
        char *ext = guest_string_copy(process, args[0], NULL);
        char *list = guest_string_copy(process, args[1], NULL);
        int found = 0;
        if (ext && *ext && list && !strchr(ext, ' ')) {
            size_t n = strlen(ext);
            for (char *s = list; (s = strstr(s, ext)); s += n)
                if ((s == list || s[-1] == ' ') && (!s[n] || s[n] == ' ')) {
                    found = 1;
                    break;
                }
        }
        free(ext);
        free(list);
        return found;
    }
    case CF_BUNDLE_GET_INFO_DICTIONARY: {
        CFBundleRef bundle = (CFBundleRef)guest_typed(
            process, args[0], CFBundleGetTypeID());
        if (!bundle) return 0;
        return wrap_object(process,
                           (CFTypeRef)CFBundleGetInfoDictionary(bundle), 1);
    }
    case CF_RUNLOOP_GET_CURRENT:
        return wrap_object(process, (CFTypeRef)CFRunLoopGetCurrent(), 1);
    case NS_SEARCH_PATH_FOR_DIRECTORIES: {
        NSArray *paths = NSSearchPathForDirectoriesInDomains(
            (NSSearchPathDirectory)(int32_t)args[0],
            (NSSearchPathDomainMask)(uint32_t)args[1],
            (BOOL)(int32_t)args[2]);
        return wrap_object(process, (CFTypeRef)paths, 1);
    }
    case C_STRLEN: {
        size_t length = 0;
        char *string = guest_string_copy(process, args[0], &length);
        if (!string) return -1;
        free(string);
        return (int32_t)length;
    }
    case C_STRCMP:
    case C_STRCASECMP:
    case C_STRNCMP:
    case C_STRNCASECMP: {
        /* A bounded comparison need not have a trailing NUL. Avoid copying
         * the entire remainder of a resource file for every prefix test. */
        size_t limit = calls[op].words == 3 ? (uint32_t)args[2] : STRING_LIMIT;
        int fold = op == C_STRCASECMP || op == C_STRNCASECMP;
        for (size_t pos = 0; pos < limit;) {
            size_t n = limit - pos;
            if (n > 256) n = 256;
            const char *left, *right;
            while (!(left = bridge_pointer(process, args[0] + pos, n, 0)) ||
                   !(right = bridge_pointer(process, args[1] + pos, n, 0))) {
                if (n == 1) return 0;
                n /= 2;
            }
            int result = fold ? strncasecmp(left, right, n) : strncmp(left, right, n);
            if (result || memchr(left, 0, n)) return result;
            pos += n;
        }
        return 0;
    }
    case C_STRCHR:
    case C_STRRCHR: {
        size_t length = 0;
        char *string = guest_string_copy(process, args[0], &length);
        if (!string) return 0;
        const char *found =
            operation - MOM_I386_FRAMEWORK_FIRST_OP == C_STRCHR
                ? strchr(string, (int)(unsigned char)args[1])
                : strrchr(string, (int)(unsigned char)args[1]);
        uint32_t result = found
                              ? (uint32_t)args[0] + (uint32_t)(found - string)
                              : 0;
        free(string);
        return result;
    }
    case C_STRTOK:
    case C_STRTOK_R: {
        uint32_t pos = args[0], next = 0;
        if (!pos) {
            if (op == C_STRTOK) pos = threads[current_thread].strtok_next;
            else if (mom_process_read(process, args[2], &pos, 4) != MRC_OK) return 0;
        }
        if (!pos) return 0;
        char *text = guest_string_copy(process, pos, NULL);
        char *delims = guest_string_copy(process, args[1], NULL);
        uint32_t token = 0;
        if (text && delims) {
            size_t start = strspn(text, delims);
            if (text[start]) {
                size_t end = start + strcspn(text + start, delims);
                token = pos + start;
                if (text[end]) {
                    if (mom_process_write(process, pos + end, "", 1) == MRC_OK)
                        next = pos + end + 1;
                    else token = 0;
                }
            }
        }
        free(text);
        free(delims);
        if (op == C_STRTOK) threads[current_thread].strtok_next = next;
        else if (mom_process_write(process, args[2], &next, 4) != MRC_OK) return 0;
        return token;
    }
    case C_STRSPN:
    case C_STRCSPN:
    case C_STRPBRK:
    case C_STRSTR: {
        char *haystack = guest_string_copy(process, args[0], NULL);
        char *needle = guest_string_copy(process, args[1], NULL);
        uint32_t result = 0;
        if (haystack && needle) {
            const char *found = NULL;
            if (op == C_STRSPN) result = strspn(haystack, needle);
            else if (op == C_STRCSPN) result = strcspn(haystack, needle);
            else if (op == C_STRPBRK) found = strpbrk(haystack, needle);
            else found = strstr(haystack, needle);
            if (found)
                result = (uint32_t)args[0] + (uint32_t)(found - haystack);
        }
        free(haystack);
        free(needle);
        return result;
    }
    case C_STRLCPY:
        return bridge_strlcpy(process, args[0], args[1], args[2]);
    case C_STRLCAT:
        return bridge_strlcat(process, args[0], args[1], args[2]);
    case C_MEMCPY:
    case C_MEMMOVE: {
        size_t size = (uint32_t)args[2];
        if (!size) return (uint32_t)args[0];
        void *destination = bridge_pointer(process, args[0], size, 1);
        const void *source = bridge_pointer(process, args[1], size, 0);
        if (!destination || !source) return 0;
        if (operation - MOM_I386_FRAMEWORK_FIRST_OP == C_MEMCPY)
            memcpy(destination, source, size);
        else
            memmove(destination, source, size);
        return (uint32_t)args[0];
    }
    case C_STPCPY:
    case C_STRCAT_CHK:
    case C_STRCPY:
    case C_STRNCPY:
    case C_STRCAT:
    case C_STRNCAT: {
        int bounded = op == C_STRNCPY || op == C_STRNCAT;
        size_t limit = bounded ? (uint32_t)args[2] : STRING_LIMIT;
        if (!limit) return args[0];
        size_t prefix = 0;
        if (op == C_STRCAT || op == C_STRNCAT || op == C_STRCAT_CHK) {
            char *old = guest_string_copy(process, args[0], &prefix);
            if (!old) return 0;
            free(old);
        }
        size_t n = 0;
        for (;;) {
            if (n >= limit) {
                if (!bounded) return 0;
                break;
            }
            size_t chunk = limit - n;
            if (chunk > 256) chunk = 256;
            const char *p;
            while (!(p = bridge_pointer(process, args[1] + n, chunk, 0))) {
                if (chunk == 1) return 0;
                chunk /= 2;
            }
            void *nul = memchr(p, 0, chunk);
            if (nul) { n += (size_t)((const char *)nul - p); break; }
            n += chunk;
        }
        if (!bounded && n == limit) return 0;
        size_t size = op == C_STRNCPY ? limit : n + 1;
        if (op == C_STRCAT_CHK && prefix + size > args[2]) return 0;
        char *dst = bridge_pointer(process, args[0] + prefix, size, 1);
        const char *src = bridge_pointer(process, args[1], n ? n : 1, 0);
        if (!dst || !src) return 0;
        memmove(dst, src, n);
        memset(dst + n, 0, size - n);
        return args[0] + (op == C_STPCPY ? n : 0);
    }
    case C_BZERO:
    case C_MEMSET: {
        size_t size = (uint32_t)args[op == C_BZERO ? 1 : 2];
        if (!size) return (uint32_t)args[0];
        void *destination = bridge_pointer(process, args[0], size, 1);
        if (!destination) return 0;
        memset(destination, op == C_BZERO ? 0 : (unsigned char)args[1], size);
        return (uint32_t)args[0];
    }
    case C_MEMCMP: {
        size_t size = (uint32_t)args[2];
        if (!size) return 0;
        const void *left = bridge_pointer(process, args[0], size, 0);
        const void *right = bridge_pointer(process, args[1], size, 0);
        if (!left || !right) return 0;
        return memcmp(left, right, size);
    }
    case C_MEMMOVE_CHK:
    case C_MEMSET_CHK: {
        size_t size = (uint32_t)args[2];
        if (size > (uint32_t)args[3]) return 0;
        if (!size) return (uint32_t)args[0];
        void *destination = bridge_pointer(process, args[0], size, 1);
        if (!destination) return 0;
        if (operation - MOM_I386_FRAMEWORK_FIRST_OP == C_MEMMOVE_CHK) {
            const void *source = bridge_pointer(process, args[1], size, 0);
            if (!source) return 0;
            memmove(destination, source, size);
        } else {
            memset(destination, (int)(unsigned char)args[1], size);
        }
        return (uint32_t)args[0];
    }
    case C_ATOI: {
        char *string = guest_string_copy(process, args[0], NULL);
        if (!string) return 0;
        int result = atoi(string);
        free(string);
        return result;
    }
    case C_STRTOL:
        return bridge_strtol(process, args, 0);
    case C_STRTOUL:
        return bridge_strtol(process, args, 1);
    case C_ABS: {
        int32_t value = (int32_t)args[0];
        return value < 0 ? -(int64_t)value : (int64_t)value;
    }
    case C_TOLOWER:
        return tolower((int32_t)args[0]);
    case C_TOUPPER:
        return toupper((int32_t)args[0]);
    case C_MACH_TIMEBASE_INFO: {
        mach_timebase_info_data_t info;
        if (mach_timebase_info(&info) != KERN_SUCCESS) return -1;
        uint32_t values[2] = {info.numer, info.denom};
        return copy_out(process, args[0], (const char *)values,
                        sizeof(values))
                   ? 0
                   : -1;
    }
    case C_MALLOC_SIZE: {
        uint32_t *header = bridge_allocation(process, args[0]);
        return header ? header[1] - HEAP_HEADER : 0;
    }
    case C_MALLOC:
        return bridge_malloc(process, (uint32_t)args[0]);
    case C_FREE:
        bridge_free(process, args[0]);
        return 0;
    case NEW_CLEAR:
    case C_CALLOC: {
        uint64_t count = (uint32_t)args[0];
        uint64_t size = op == NEW_CLEAR ? 1 : (uint32_t)args[1];
        if (size && count > UINT32_MAX / size) {
            set_guest_errno(process, ENOMEM);
            return 0;
        }
        size_t total = (size_t)(count * size);
        uint32_t result = bridge_malloc(process, total);
        if (result && total) {
            void *memory = bridge_pointer(process, result, total, 1);
            if (!memory) return 0;
            memset(memory, 0, total);
        }
        return result;
    }
    case C_REALLOC:
        return bridge_realloc(process, args[0], (uint32_t)args[1]);
    case C_STRDUP: {
        size_t length = 0;
        char *source = guest_string_copy(process, args[0], &length);
        if (!source) {
            set_guest_errno(process, EFAULT);
            return 0;
        }
        uint32_t result = bridge_malloc(process, length + 1);
        if (result) {
            char *destination = bridge_pointer(process, result, length + 1, 1);
            if (destination) memcpy(destination, source, length + 1);
        }
        free(source);
        return result;
    }
    case C_GETENV: {
        char *name = guest_string_copy(process, args[0], NULL);
        if (!name) return 0;
        const char *value = getenv(name);
        free(name);
        if (!value) return 0;
        size_t length = strlen(value);
        uint32_t result = bridge_malloc(process, length + 1);
        if (result) {
            char *destination = bridge_pointer(process, result, length + 1, 1);
            if (destination) memcpy(destination, value, length + 1);
        }
        return result;
    }
    case C_UNSETENV: {
        char *name = guest_string_copy(process, args[0], NULL);
        int result = name ? unsetenv(name) : -1;
        if (result) set_guest_errno(process, name ? errno : EFAULT);
        free(name);
        return result;
    }
    case C_SETENV: {
        char *name = guest_string_copy(process, args[0], NULL);
        char *value = guest_string_copy(process, args[1], NULL);
        int result = -1;
        if (name && value) {
            result = setenv(name, value, (int32_t)args[2]);
            if (result != 0) {
                int error = errno;
                set_guest_errno(process, error);
                result = -1;
            }
        } else {
            set_guest_errno(process, EFAULT);
        }
        free(name);
        free(value);
        return result;
    }
    case C_NANOSLEEP: {
        const int32_t *raw = bridge_pointer(process, args[0], 8, 0);
        if (!raw) {
            set_guest_errno(process, EFAULT);
            return -1;
        }
        struct timespec request = {.tv_sec = raw[0], .tv_nsec = raw[1]};
        struct timespec remainder = {0, 0};
        int result =
            nanosleep(&request, args[1] ? &remainder : NULL);
        if (result != 0) {
            int error = errno;
            if (args[1] && error == EINTR) {
                int32_t output[2] = {(int32_t)remainder.tv_sec,
                                     (int32_t)remainder.tv_nsec};
                copy_out(process, args[1], (const char *)output,
                         sizeof(output));
            }
            set_guest_errno(process, error);
            return -1;
        }
        return 0;
    }
    case C_ERROR:
        return guest_errno_slot();
    case C_GETTIMEOFDAY: {
        struct timeval tv;
        if (gettimeofday(&tv, NULL) != 0) {
            set_guest_errno(process, errno);
            return -1;
        }
        if (args[0]) {
            int32_t output[2] = {(int32_t)tv.tv_sec, (int32_t)tv.tv_usec};
            if (!copy_out(process, args[0], (const char *)output,
                          sizeof(output))) {
                set_guest_errno(process, EFAULT);
                return -1;
            }
        }
        if (args[1]) {
            int32_t zone[2] = {0, 0};
            if (!copy_out(process, args[1], (const char *)zone,
                          sizeof(zone))) {
                set_guest_errno(process, EFAULT);
                return -1;
            }
        }
        return 0;
    }
    case C_SYSCONF: {
        errno = 0;
        long result = sysconf((int32_t)args[0]);
        if (result == -1 && errno)
            set_guest_errno(process, errno);
        return (int32_t)result;
    }
    case CF_ABSOLUTE_TIME:
        return return_double(process, CFAbsoluteTimeGetCurrent());
    case MACH_ABSOLUTE_TIME:
        return return_u64(process, mach_absolute_time());
    case C_COSH: return return_double(process, cosh(double_from_words(args, 0)));
    case C_SINH: return return_double(process, sinh(double_from_words(args, 0)));
    case C_TANH: return return_double(process, tanh(double_from_words(args, 0)));
    case C_FABS: return return_double(process, fabs(double_from_words(args, 0)));
    case C_SIN:
        return return_double(process, sin(double_from_words(args, 0)));
    case C_COS:
        return return_double(process, cos(double_from_words(args, 0)));
    case C_SINF:
        return return_float(process, sinf(float_from_word(args[0])));
    case C_COSF:
        return return_float(process, cosf(float_from_word(args[0])));
    case C_ATAN:
        return return_double(process, atan(double_from_words(args, 0)));
    case C_ATAN2:
        return return_double(process, atan2(double_from_words(args, 0),
                                           double_from_words(args, 2)));
    case C_CEIL:
        return return_double(process, ceil(double_from_words(args, 0)));
    case C_FLOOR:
        return return_double(process, floor(double_from_words(args, 0)));
    case C_LOG:
        return return_double(process, log(double_from_words(args, 0)));
    case C_POW:
        return return_double(process, pow(double_from_words(args, 0),
                                          double_from_words(args, 2)));
    case C_POWF:
        return return_float(process, powf(float_from_word(args[0]), float_from_word(args[1])));
    case C_ACOS: return return_double(process, acos(double_from_words(args, 0)));
    case C_ACOSF: return return_float(process, acosf(float_from_word(args[0])));
    case C_ASIN: return return_double(process, asin(double_from_words(args, 0)));
    case C_ASINF: return return_float(process, asinf(float_from_word(args[0])));
    case C_ATANF: return return_float(process, atanf(float_from_word(args[0])));
    case C_ATAN2F:
        return return_float(process, atan2f(float_from_word(args[0]), float_from_word(args[1])));
    case C_TAN: return return_double(process, tan(double_from_words(args, 0)));
    case C_TANF: return return_float(process, tanf(float_from_word(args[0])));
    case C_CEILF: return return_float(process, ceilf(float_from_word(args[0])));
    case C_RINT: return return_double(process, rint(double_from_words(args, 0)));
    case C_LDEXP:
        return return_double(process, ldexp(double_from_words(args, 0), (int32_t)args[2]));
    case C_FLOORF: return return_float(process, floorf(float_from_word(args[0])));
    case C_EXP: return return_double(process, exp(double_from_words(args, 0)));
    case C_EXPF: return return_float(process, expf(float_from_word(args[0])));
    case C_LOGF: return return_float(process, logf(float_from_word(args[0])));
    case C_FMAXF:
        return return_float(process, fmaxf(float_from_word(args[0]), float_from_word(args[1])));
    case C_FMINF:
        return return_float(process, fminf(float_from_word(args[0]), float_from_word(args[1])));
    case C_ROUNDF:
        return return_float(process, roundf(float_from_word(args[0])));
    case C_LOG10:
        return return_double(process, log10(double_from_words(args, 0)));
    case C_FREXP: {
        int exponent = 0;
        double fraction = frexp(double_from_words(args, 0), &exponent);
        if (mom_process_write(process, args[2], &exponent, sizeof(exponent)) != MRC_OK)
            set_guest_errno(process, EFAULT);
        return return_double(process, fraction);
    }
    case C_MODF: {
        double integral;
        double fraction = modf(double_from_words(args, 0), &integral);
        if (mom_process_write(process, args[2], &integral, sizeof(integral)) != MRC_OK)
            set_guest_errno(process, EFAULT);
        return return_double(process, fraction);
    }
    case C_FMOD:
        return return_double(process, fmod(double_from_words(args, 0), double_from_words(args, 2)));
    case C_FMODF:
        return return_float(process, fmodf(float_from_word(args[0]), float_from_word(args[1])));
    case C_SCALBN:
        return return_double(
            process,
            scalbn(double_from_words(args, 0), (int32_t)args[2]));
    case C_ATOF:
        return bridge_strtod(process, args, 1);
    case C_STRTOD:
        return bridge_strtod(process, args, 0);
    case C_STRTOLL:
        return bridge_strtoll(process, args, 0);
    case C_STRTOULL:
        return bridge_strtoll(process, args, 1);
    case C_UDIVDI3:
    case C_UMODDI3: {
        uint64_t dividend = u64_from_words(args, 0);
        uint64_t divisor = u64_from_words(args, 2);
        if (!divisor) return return_u64(process, 0);
        uint64_t result = operation - MOM_I386_FRAMEWORK_FIRST_OP == C_UDIVDI3
                              ? dividend / divisor
                              : dividend % divisor;
        return return_u64(process, result);
    }
    case C_DIVDI3:
    case C_MODDI3: {
        int64_t dividend = (int64_t)u64_from_words(args, 0);
        int64_t divisor = (int64_t)u64_from_words(args, 2);
        if (!divisor) return return_u64(process, 0);
        int64_t result = 0;
        if (dividend == INT64_MIN && divisor == -1) {
            result = operation - MOM_I386_FRAMEWORK_FIRST_OP == C_DIVDI3
                         ? INT64_MIN
                         : 0;
        } else {
            result = operation - MOM_I386_FRAMEWORK_FIRST_OP == C_DIVDI3
                         ? dividend / divisor
                         : dividend % divisor;
        }
        return return_u64(process, (uint64_t)result);
    }
    case C_OSATOMIC_CAS32_BARRIER: {
        int32_t *slot = bridge_pointer(process, args[2], sizeof(int32_t), 1);
        if (!slot) return 0;
        int32_t expected = (int32_t)args[0];
        int32_t desired = (int32_t)args[1];
        return __atomic_compare_exchange_n(
                   slot, &expected, desired, 0, __ATOMIC_SEQ_CST,
                   __ATOMIC_SEQ_CST)
                   ? 1
                   : 0;
    }
    case C_SCHED_GET_PRIORITY_MAX:
    case C_SCHED_GET_PRIORITY_MIN: {
        errno = 0;
        int result = operation - MOM_I386_FRAMEWORK_FIRST_OP ==
                             C_SCHED_GET_PRIORITY_MAX
                         ? sched_get_priority_max((int32_t)args[0])
                         : sched_get_priority_min((int32_t)args[0]);
        if (result == -1 && errno) set_guest_errno(process, errno);
        return result;
    }
    case C_SYSCTL: {
        int32_t result = mom_fex_host_sysctl(
            process, personality, args[0], args[1], args[2], args[3],
            args[4], args[5]);
        if (result < 0) {
            set_guest_errno(process, -result);
            return -1;
        }
        return 0;
    }
    case C_SYSCTLBYNAME: {
        int32_t result = mom_fex_host_sysctlbyname(
            process, args[0], args[1], args[2], args[3], args[4]);
        if (result < 0) {
            set_guest_errno(process, -result);
            return -1;
        }
        return 0;
    }
    case C_LSEEK: {
        int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
        off_t pos = fd < 0 ? -1 : lseek(fd, (off_t)u64_from_words(args, 1), args[3]);
        if (pos < 0) set_guest_errno(process, fd < 0 ? EBADF : errno);
        return return_u64(process, pos);
    }
    case C_LSTAT_LEGACY:
    case C_FSTAT_LEGACY:
    case C_STAT_LEGACY: {
        struct stat st;
        int error;
        if (op == C_FSTAT_LEGACY) {
            int fd = mom_fd_table_get(mom_personality_fds(personality), args[0]);
            error = fd < 0 ? EBADF : fstat(fd, &st) ? errno : 0;
        } else {
            char *path = guest_string_copy(process, args[0], NULL);
            error = !path ? EFAULT : (op == C_LSTAT_LEGACY ? lstat(path, &st) : stat(path, &st))
                                         ? errno : 0;
            free(path);
        }
        if (!error) {
            /* Darwin i386 before $INODE64: 32-bit inode and timespec members. */
            uint32_t record[24] = {
                st.st_dev, st.st_ino, st.st_mode | ((uint32_t)st.st_nlink << 16),
                st.st_uid, st.st_gid, st.st_rdev,
                st.st_atimespec.tv_sec, st.st_atimespec.tv_nsec,
                st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec,
                st.st_ctimespec.tv_sec, st.st_ctimespec.tv_nsec,
                st.st_size, (uint64_t)st.st_size >> 32, st.st_blocks,
                (uint64_t)st.st_blocks >> 32, st.st_blksize, st.st_flags, st.st_gen
            };
            if (!mom_process_write(process, args[1], record, sizeof(record))) return 0;
            error = EFAULT;
        }
        set_guest_errno(process, error);
        return -1;
    }
    case C_REMOVE:
    case C_MKDIR: {
        char *path = guest_string_copy(process, args[0], NULL);
        if (!path) {
            set_guest_errno(process, EFAULT);
            return -1;
        }
        errno = 0;
        if ((op == C_REMOVE ? remove(path) : mkdir(path, (mode_t)(uint32_t)args[1])) != 0) {
            int error = errno ? errno : EIO;
            free(path);
            set_guest_errno(process, error);
            return -1;
        }
        free(path);
        return 0;
    }
    case C_POPEN:
        /* No guest shell or child-process runtime. */
        set_guest_errno(process, ENOSYS);
        return 0;
    case C_FOPEN: {
        char *path = guest_string_copy(process, args[0], NULL);
        char *mode = guest_string_copy(process, args[1], NULL);
        if (!path || !mode) {
            free(path);
            free(mode);
            set_guest_errno(process, EFAULT);
            return 0;
        }
        errno = 0;
        FILE *file = fopen(path, mode);
        int error = errno ? errno : EIO;
        if (getenv("MOM_FRAMEWORK_TRACE"))
            MRC_LOGD("mom", "fopen(%s): %d", path, file ? 0 : error);
        free(path);
        free(mode);
        if (!file) {
            set_guest_errno(process, error);
            return 0;
        }
        uint32_t token = (uint32_t)wrap_file(process, file);
        if (!token) {
            fclose(file);
            set_guest_errno(process, ENOMEM);
            return 0;
        }
        return (int32_t)token;
    }
    case C_FWRITE:
    case C_FREAD: {
        FILE *file = guest_file(process, args[3]);
        if (!file) {
            set_guest_errno(process, EBADF);
            return 0;
        }
        uint64_t size = (uint32_t)args[1];
        uint64_t count = (uint32_t)args[2];
        uint64_t total = size * count;
        if (total > UINT32_MAX) {
            set_guest_errno(process, EOVERFLOW);
            return 0;
        }
        if (!total) return 0;
        int writing = operation - MOM_I386_FRAMEWORK_FIRST_OP == C_FWRITE;
        void *buffer = bridge_pointer(process, args[0], (size_t)total,
                                      writing ? 0 : 1);
        if (!buffer) {
            set_guest_errno(process, EFAULT);
            return 0;
        }
        errno = 0;
        size_t items =
            writing ? fwrite(buffer, (size_t)size, (size_t)count, file)
                    : fread(buffer, (size_t)size, (size_t)count, file);
        return (int32_t)items;
    }
    case C_FGETS: {
        FILE *file = guest_file(process, args[2]);
        int32_t size = (int32_t)args[1];
        if (!file) {
            set_guest_errno(process, EBADF);
            return 0;
        }
        if (size <= 0 || !args[0]) return 0;
        char *buffer = bridge_pointer(process, args[0], (size_t)size, 1);
        if (!buffer) {
            set_guest_errno(process, EFAULT);
            return 0;
        }
        errno = 0;
        return fgets(buffer, size, file) ? (int32_t)args[0] : 0;
    }
    case C_FCLOSE: {
        size_t index = 0;
        if (!find_handle(process, args[0], &index) ||
            handles[index].kind != HANDLE_FILE) {
            set_guest_errno(process, EBADF);
            return EOF;
        }
        FILE *file = (FILE *)handles[index].object;
        handles[index].kind = HANDLE_FREE;
        handles[index].object = NULL;
        errno = 0;
        if (fclose(file) != 0) {
            int error = errno ? errno : EIO;
            set_guest_errno(process, error);
            return EOF;
        }
        return 0;
    }
    case C_FFLUSH: {
        FILE *file = NULL;
        if (args[0]) {
            file = guest_file(process, args[0]);
            if (!file) {
                set_guest_errno(process, EBADF);
                return EOF;
            }
        }
        errno = 0;
        if (fflush(file) != 0) {
            int error = errno ? errno : EIO;
            set_guest_errno(process, error);
            return EOF;
        }
        return 0;
    }
    case C_FERROR: {
        FILE *file = guest_file(process, args[0]);
        return file ? ferror(file) : 0;
    }
    case C_FSEEK: {
        FILE *file = guest_file(process, args[0]);
        if (!file) {
            set_guest_errno(process, EBADF);
            return -1;
        }
        errno = 0;
        if (fseek(file, (long)(int32_t)args[1], (int)(int32_t)args[2]) != 0) {
            int error = errno ? errno : EIO;
            set_guest_errno(process, error);
            return -1;
        }
        return 0;
    }
    case C_FTELL: {
        FILE *file = guest_file(process, args[0]);
        if (!file) {
            set_guest_errno(process, EBADF);
            return -1;
        }
        errno = 0;
        long offset = ftell(file);
        if (offset < 0) {
            set_guest_errno(process, errno ? errno : EIO);
            return -1;
        }
        return (int32_t)offset;
    }
    default:
        return -ENOSYS;
    }
}

int64_t mom_i386_framework_call(mom_process_t *process,
                                mom_personality_t *personality,
                                uint64_t operation, const uint64_t args[8]) {
    uint64_t index = operation - MOM_I386_FRAMEWORK_FIRST_OP;
    if (index >= CALL_COUNT || !stub_base(process)) return -ENOSYS;
    int64_t result = framework_dispatch(process, personality, operation, args);
    if (calls[index].kind != RET_CONTEXT) return result;
    uint32_t sp = schedule_thread(process, (uint32_t)args[5], (int)result);
    if (!sp) return MOM_I386_THREADS_DONE;
    return sp;
}

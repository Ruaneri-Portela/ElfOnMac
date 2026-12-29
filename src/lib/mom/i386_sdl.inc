/* Included by i386_frameworks.m to share validated guest memory and tokens. */
#if SDL_VERSION_ATLEAST(2, 0, 14)
/* Exercise the host driver, device enumeration and guest event queue together. */
static SDL_Joystick *test_pad;
static unsigned test_frame, test_start, test_duration;

static void sdl_test_pad_init(void) {
    const char *spec = getenv("MOM_TEST_PAD");
    if (!spec || test_pad || sscanf(spec, "%u:%u", &test_start, &test_duration) != 2 ||
        !test_start || !test_duration || !(SDL_WasInit(SDL_INIT_JOYSTICK)))
        return;
    int index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER,
                                          SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (index < 0) return;
    test_pad = SDL_JoystickOpen(index);
    if (!test_pad) {
        SDL_JoystickDetachVirtual(index);
        return;
    }
    SDL_JoystickSetVirtualAxis(test_pad, SDL_CONTROLLER_AXIS_LEFTY, 0);
    SDL_JoystickUpdate();
    test_frame = 0;
    MRC_LOGD("mom", "test pad index=%d controller=%d", index, SDL_IsGameController(index));
}

static void sdl_test_pad_frame(void) {
    if (!test_pad) return;
    if (!test_frame) {
        const char *trigger = getenv("MOM_TEST_PAD_TRIGGER");
        if (trigger && access(trigger, F_OK)) return;
    }
    if (++test_frame < test_start) return;
    unsigned delta = test_frame - test_start;
    if (delta && delta != test_duration) return;
    SDL_JoystickSetVirtualAxis(test_pad, SDL_CONTROLLER_AXIS_LEFTY, delta ? 0 : -28000);
    if (!getenv("MOM_TEST_PAD_TRIGGER")) {
        const char *name = getenv("MOM_TEST_PAD_BUTTON");
        SDL_GameControllerButton button = name ? SDL_GameControllerGetButtonFromString(name)
                                               : SDL_CONTROLLER_BUTTON_DPAD_DOWN;
        if (button != SDL_CONTROLLER_BUTTON_INVALID)
            SDL_JoystickSetVirtualButton(test_pad, button, !delta);
    }
    SDL_JoystickUpdate();
    MRC_LOGD("mom", "test pad instance=%d frame=%u requestedY=%d", SDL_JoystickInstanceID(test_pad),
             test_frame, delta ? 0 : -28000);
}
#else
static void sdl_test_pad_init(void) {}
static void sdl_test_pad_frame(void) {}
#endif

/* Sample the actual back buffer before presentation. A swap alone can be black. */
static void sdl_trace_frame(SDL_Window *window) {
    if (!getenv("MOM_GL_TRACE_FRAMES") || !SDL_GL_GetCurrentContext()) return;
    int width, height;
    SDL_GL_GetDrawableSize(window, &width, &height);
    GLint framebuffer = 0, pack = 0, source = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &framebuffer);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    if (framebuffer || pack || width < 16 || height < 16) return;
    glGetIntegerv(GL_READ_BUFFER, &source);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    uint32_t hash = 2166136261u, first = 0;
    unsigned different = 0;
    for (int i = 0; i < 16; i++) {
        uint32_t pixel = 0;
        glReadPixels((2 * i + 1) * width / 32, (2 * i + 1) * height / 32,
                     1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &pixel);
        pixel &= 0xffffff;
        if (!i) first = pixel;
        different += pixel != first;
        hash = (hash ^ pixel) * 16777619u;
    }
    const char *capture = getenv("MOM_GL_CAPTURE_BMP");
    static unsigned frame;
    if (capture && ++frame % 60 == 0) {
        SDL_Surface *image = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
        if (image) {
            for (int y = 0; y < height; ++y) {
                uint8_t *row = (uint8_t *)image->pixels + y * image->pitch;
                glReadPixels(0, height - y - 1, width, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                             row);
                for (int x = 0; x < width; ++x) row[x * 4 + 3] = 255;
            }
            SDL_SaveBMP(image, capture);
            SDL_FreeSurface(image);
        }
    }
    glReadBuffer(source);
    glPopClientAttrib();
    MRC_LOGD("mom", "GL back buffer %dx%d: different=%u/15 hash=%08x",
             width, height, different, hash);
}

static uint32_t sdl_watch, sdl_watch_data;

static void sdl_close_input(enum handle_kind kind, void *object) {
    if (kind == HANDLE_PAD) SDL_GameControllerClose(object);
    if (kind == HANDLE_JOY) SDL_JoystickClose(object);
    if (kind == HANDLE_HAPTIC) SDL_HapticClose(object);
}

static void sdl_clear_input(uint32_t flags) {
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (test_pad && (flags & SDL_INIT_JOYSTICK)) {
        SDL_JoystickID id = SDL_JoystickInstanceID(test_pad);
        SDL_JoystickClose(test_pad);
        test_pad = NULL;
        for (int i = 0; i < SDL_NumJoysticks(); ++i)
            if (SDL_JoystickGetDeviceInstanceID(i) == id) {
                SDL_JoystickDetachVirtual(i);
                break;
            }
    }
#endif
    if (flags & SDL_INIT_EVENTS) sdl_watch = sdl_watch_data = 0;
    for (int kind = HANDLE_HAPTIC; kind >= HANDLE_PAD; --kind) {
        if (!(flags & SDL_INIT_JOYSTICK) &&
            !(kind == HANDLE_PAD && (flags & SDL_INIT_GAMECONTROLLER)) &&
            !(kind == HANDLE_HAPTIC && (flags & SDL_INIT_HAPTIC))) continue;
        for (size_t i = 0; i < HANDLE_COUNT; ++i) {
            if (handles[i].kind != kind) continue;
            sdl_close_input(kind, handles[i].object);
            handles[i] = (bridge_handle_t){0};
        }
    }
}

static uint32_t sdl_wrap(mom_process_t *process, void *object, enum handle_kind kind) {
    if (!object) return 0;
    size_t slot = free_handle_slot();
    if (slot == HANDLE_COUNT) {
        if (kind == HANDLE_GL) SDL_GL_DeleteContext(object);
        else if (kind == HANDLE_CURSOR) SDL_FreeCursor(object);
        else if (kind == HANDLE_RW) SDL_RWclose((SDL_RWops *)object);
        else if (kind == HANDLE_SURFACE) SDL_FreeSurface(object);
        else if (kind == HANDLE_WINDOW) SDL_DestroyWindow(object);
        else sdl_close_input(kind, object);
        return 0;
    }
    handles[slot] = (bridge_handle_t){kind, object};
    return handle_token(process, slot);
}

static void sdl_clear_video(void) {
    for (size_t i = 0; i < HANDLE_COUNT; i++) {
        if (handles[i].kind == HANDLE_GL) {
            SDL_GL_DeleteContext(handles[i].object);
            handles[i] = (bridge_handle_t){0};
        } else if (handles[i].kind == HANDLE_CURSOR) {
            SDL_FreeCursor(handles[i].object);
            handles[i] = (bridge_handle_t){0};
        }
    }
    for (size_t i = 0; i < HANDLE_COUNT; i++) {
        if (handles[i].kind == HANDLE_WINDOW) {
            SDL_DestroyWindow(handles[i].object);
            handles[i] = (bridge_handle_t){0};
        }
    }
}

static int sdl_message(mom_process_t *process, int simple, const uint64_t a[8]) {
    /* i386 SDL_MessageBoxData has seven 32-bit fields. */
    uint32_t fields[7] = {a[0], a[3], a[1], a[2]};
    if (!simple && mom_process_read(process, a[0], fields, sizeof(fields)) != MRC_OK)
        return -1;
    SDL_MessageBoxButtonData buttons[32] = {0};
    if (fields[4] > 32) return -1;
    SDL_MessageBoxData box = {.flags = fields[0], .numbuttons = fields[4], .buttons = buttons};
    size_t slot;
    if (fields[1] && find_handle(process, fields[1], &slot) && handles[slot].kind == HANDLE_WINDOW)
        box.window = handles[slot].object;
    box.title = guest_string_copy(process, fields[2], NULL);
    box.message = guest_string_copy(process, fields[3], NULL);
    int rc = -1, selected = -1;
    if (!box.message) goto done;
    const char *console = getenv("MOM_SDL_CONSOLE");
    if (console && !strcmp(console, "1")) {
        fprintf(stderr, "mom: SDL message: %s: %s\n", box.title ?: "", box.message);
        goto done;
    }
    if (simple) {
        rc = SDL_ShowSimpleMessageBox(box.flags, box.title, box.message, box.window);
        goto done;
    }
    for (int i = 0; i < box.numbuttons; i++) {
        uint32_t button[3];
        if (mom_process_read(process, fields[5] + 12ULL * i, button, 12) != MRC_OK)
            goto done;
        buttons[i].flags = button[0];
        buttons[i].buttonid = button[1];
        buttons[i].text = guest_string_copy(process, button[2], NULL);
        if (!buttons[i].text) goto done;
    }
    SDL_MessageBoxColorScheme colors;
    if (fields[6]) {
        if (mom_process_read(process, fields[6], &colors, sizeof(colors)) != MRC_OK)
            goto done;
        box.colorScheme = &colors;
    }
    rc = SDL_ShowMessageBox(&box, &selected);
done:
    if (!simple && a[1] && mom_process_write(process, a[1], &selected, 4) != MRC_OK)
        rc = -1;
    for (int i = 0; i < box.numbuttons; i++) free((void *)buttons[i].text);
    free((void *)box.title);
    free((void *)box.message);
    return rc;
}

/* Pointer-free SDL2 event prefixes shared by Darwin i386 and 64-bit hosts. */
static size_t sdl_event_bytes(uint32_t type) {
    switch (type) {
    case SDL_QUIT: return 8;
    case SDL_WINDOWEVENT: return 24;
    case SDL_KEYDOWN:
    case SDL_KEYUP: return 32;
    case SDL_MOUSEMOTION: return 36;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL: return 28;
    case SDL_TEXTINPUT: return 44;
    case SDL_JOYAXISMOTION:
    case SDL_CONTROLLERAXISMOTION: return 20;
    case SDL_JOYBALLMOTION: return 20;
    case SDL_JOYHATMOTION:
    case SDL_JOYBUTTONDOWN:
    case SDL_JOYBUTTONUP:
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: return 16;
    case SDL_JOYDEVICEADDED:
    case SDL_JOYDEVICEREMOVED:
    case SDL_CONTROLLERDEVICEADDED:
    case SDL_CONTROLLERDEVICEREMOVED:
    case SDL_CONTROLLERDEVICEREMAPPED: return 12;
    default: return 0;
    }
}

static int64_t sdl_dispatch(mom_process_t *process, uint64_t op, const uint64_t a[8]) {
    size_t slot = 0;
    int valid = find_handle(process, a[0], &slot);
    SDL_Window *window = valid && handles[slot].kind == HANDLE_WINDOW
                             ? handles[slot].object : NULL;
    switch (op) {
    case HOST_SDL_ShowMessageBox:
    case HOST_SDL_ShowSimpleMessageBox:
        return sdl_message(process, op == HOST_SDL_ShowSimpleMessageBox, a);
    case HOST_SDL_RWFromFile: {
        char *path = guest_string_copy(process, a[0], NULL);
        char *mode = guest_string_copy(process, a[1], NULL);
        SDL_RWops *rw = path && mode ? SDL_RWFromFile(path, mode) : NULL;
        free(path);
        free(mode);
        return sdl_wrap(process, rw, HANDLE_RW);
    }
    case HOST_SDL_LoadBMP_RW: {
        if (!valid || handles[slot].kind != HANDLE_RW) return 0;
        SDL_Surface *surface = SDL_LoadBMP_RW(handles[slot].object, !!a[1]);
        if (a[1]) handles[slot] = (bridge_handle_t){0};
        return sdl_wrap(process, surface, HANDLE_SURFACE);
    }
    case HOST_SDL_FreeSurface:
        if (valid && handles[slot].kind == HANDLE_SURFACE) {
            SDL_FreeSurface(handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
        }
        return 0;
    case HOST_SDL_InitSubSystem: {
        int rc = SDL_InitSubSystem(a[0]);
        if (!rc) sdl_test_pad_init();
        return rc;
    }
    case HOST_SDL_NumJoysticks: return SDL_NumJoysticks();
    case HOST_SDL_IsGameController: return SDL_IsGameController(a[0]);
    case HOST_SDL_GameControllerOpen:
        return sdl_wrap(process, SDL_GameControllerOpen(a[0]), HANDLE_PAD);
    case HOST_SDL_JoystickOpen:
        return sdl_wrap(process, SDL_JoystickOpen(a[0]), HANDLE_JOY);
    case HOST_SDL_GameControllerGetJoystick:
        /* The joystick is borrowed and shares the controller lifetime. */
        return valid && handles[slot].kind == HANDLE_PAD ? a[0] : 0;
    case HOST_SDL_JoystickInstanceID:
    case HOST_SDL_HapticOpenFromJoystick: {
        SDL_Joystick *joy = NULL;
        if (valid && handles[slot].kind == HANDLE_PAD)
            joy = SDL_GameControllerGetJoystick(handles[slot].object);
        if (valid && handles[slot].kind == HANDLE_JOY) joy = handles[slot].object;
        if (op == HOST_SDL_JoystickInstanceID) return joy ? SDL_JoystickInstanceID(joy) : -1;
        return joy ? sdl_wrap(process, SDL_HapticOpenFromJoystick(joy), HANDLE_HAPTIC) : 0;
    }
    case HOST_SDL_GameControllerClose:
    case HOST_SDL_JoystickClose:
    case HOST_SDL_HapticClose: {
        int kind = op == HOST_SDL_GameControllerClose ? HANDLE_PAD :
                   op == HOST_SDL_JoystickClose ? HANDLE_JOY : HANDLE_HAPTIC;
        if (valid && handles[slot].kind == kind) {
            sdl_close_input(kind, handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
        }
        return 0;
    }
    case HOST_SDL_HapticRumbleInit:
    case HOST_SDL_HapticRumblePlay:
    case HOST_SDL_HapticRumbleStop:
        if (!valid || handles[slot].kind != HANDLE_HAPTIC) return -1;
        if (op == HOST_SDL_HapticRumbleInit) return SDL_HapticRumbleInit(handles[slot].object);
        if (op == HOST_SDL_HapticRumbleStop) return SDL_HapticRumbleStop(handles[slot].object);
        return SDL_HapticRumblePlay(handles[slot].object, float_from_word(a[1]), a[2]);
    case HOST_SDL_JoystickGetDeviceGUID: {
        SDL_JoystickGUID guid = SDL_JoystickGetDeviceGUID(a[1]);
        return copy_out(process, a[0], (const char *)&guid, sizeof(guid));
    }
    case HOST_SDL_JoystickGetGUIDString: {
        uint32_t words[] = {a[0], a[1], a[2], a[3]};
        SDL_JoystickGUID guid;
        memcpy(&guid, words, sizeof(guid));
        char *out = bridge_pointer(process, a[4], a[5], 1);
        if (out && a[5] <= INT_MAX) SDL_JoystickGetGUIDString(guid, out, a[5]);
        return 0;
    }
    case HOST_SDL_JoystickNameForIndex: {
        const char *name = SDL_JoystickNameForIndex(a[0]);
        if (!name) return 0;
        size_t size = strlen(name) + 1;
        return copy_out(process, bridge_malloc(process, size), name, size);
    }
    case HOST_SDL_AddEventWatch:
        sdl_watch = a[0];
        sdl_watch_data = a[1];
        return 0;
    case HOST_SDL_DelEventWatch:
        if (sdl_watch == a[0] && sdl_watch_data == a[1]) sdl_watch = sdl_watch_data = 0;
        return 0;
    case HOST_SDL_SetHint: {
        char *name = guest_string_copy(process, a[0], NULL);
        char *value = guest_string_copy(process, a[1], NULL);
        int ok = name && value && SDL_SetHint(name, value);
        free(name);
        free(value);
        return ok;
    }
    case HOST_SDL_Init: {
        SDL_SetMainReady();
        int rc = SDL_Init(a[0]);
        if (!rc) sdl_test_pad_init();
        MRC_LOGD("mom", "SDL_Init(%#x) = %d %s", (unsigned)a[0], rc,
                 rc ? SDL_GetError() : "");
        return rc;
    }
    case HOST_SDL_WasInit:
        return SDL_WasInit(a[0]);
    case HOST_SDL_Quit:
        sdl_clear_input(SDL_INIT_EVERYTHING);
        sdl_clear_video();
        SDL_Quit();
        return 0;
    case HOST_SDL_QuitSubSystem:
        sdl_clear_input(a[0]);
        if (a[0] & SDL_INIT_VIDEO) sdl_clear_video();
        SDL_QuitSubSystem(a[0]);
        return 0;
    case HOST_SDL_GetError:
    case HOST_SDL_GetCurrentVideoDriver: {
        const char *s = op == HOST_SDL_GetError ? SDL_GetError() : SDL_GetCurrentVideoDriver();
        if (!s) return 0;
        size_t bytes = strlen(s) + 1;
        return copy_out(process, bridge_malloc(process, bytes), s, bytes);
    }
    case HOST_SDL_GetNumVideoDisplays:
        return SDL_GetNumVideoDisplays();
    case HOST_SDL_GetCurrentDisplayMode:
    case HOST_SDL_GetDesktopDisplayMode: {
        SDL_DisplayMode mode;
        if (op == HOST_SDL_GetCurrentDisplayMode ? SDL_GetCurrentDisplayMode(a[0], &mode)
                                                 : SDL_GetDesktopDisplayMode(a[0], &mode))
            return -1;
        uint32_t guest[] = {mode.format, mode.w, mode.h, mode.refresh_rate, 0};
        return mom_process_write(process, a[1], guest, sizeof(guest)) == MRC_OK ? 0 : -1;
    }
    case HOST_SDL_GetDisplayBounds: {
        SDL_Rect rect;
        if (SDL_GetDisplayBounds(a[0], &rect)) return -1;
        return mom_process_write(process, a[1], &rect, sizeof(rect)) == MRC_OK ? 0 : -1;
    }
    case HOST_SDL_CreateWindow: {
        char *title = guest_string_copy(process, a[0], NULL);
        SDL_Window *created = SDL_CreateWindow(title ? title : "", a[1], a[2],
                                               a[3], a[4], a[5]);
        free(title);
        MRC_LOGD("mom", "SDL_CreateWindow %ux%u: %s", (unsigned)a[3], (unsigned)a[4],
                 created ? "created" : SDL_GetError());
        return sdl_wrap(process, created, HANDLE_WINDOW);
    }
    case HOST_SDL_CreateSystemCursor:
        return sdl_wrap(process, SDL_CreateSystemCursor(a[0]), HANDLE_CURSOR);
    case HOST_SDL_SetCursor:
        if (!a[0]) SDL_SetCursor(NULL);
        else if (valid && handles[slot].kind == HANDLE_CURSOR)
            SDL_SetCursor(handles[slot].object);
        return 0;
    case HOST_SDL_FreeCursor:
        if (valid && handles[slot].kind == HANDLE_CURSOR) {
            SDL_FreeCursor(handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
        }
        return 0;
    case HOST_SDL_ShowCursor:
        return SDL_ShowCursor((int32_t)a[0]);
    case HOST_SDL_SetRelativeMouseMode:
        return SDL_SetRelativeMouseMode(a[0] ? SDL_TRUE : SDL_FALSE);
    case HOST_SDL_GetMouseState:
    case HOST_SDL_GetRelativeMouseState: {
        int x, y;
        uint32_t buttons = op == HOST_SDL_GetMouseState ? SDL_GetMouseState(&x, &y)
                                                        : SDL_GetRelativeMouseState(&x, &y);
        if ((a[0] && mom_process_write(process, a[0], &x, 4) != MRC_OK) ||
            (a[1] && mom_process_write(process, a[1], &y, 4) != MRC_OK)) return 0;
        return buttons;
    }
    case HOST_SDL_PushEvent: {
        SDL_Event event = {0};
        if (mom_process_read(process, a[0], &event.type, 4) != MRC_OK) return -1;
        size_t bytes = sdl_event_bytes(event.type);
        if (!bytes || mom_process_read(process, a[0], &event, bytes) != MRC_OK) return -1;
        if (event.type == SDL_TEXTINPUT) event.text.text[sizeof(event.text.text) - 1] = 0;
        int pushed = SDL_PushEvent(&event);
        if (getenv("MOM_INPUT_TRACE"))
            MRC_LOGD("mom", "SDL push type=%#x result=%d", event.type, pushed);
        return pushed;
    }
    case HOST_SDL_PollEvent:
    case HOST_SDL_WaitEventTimeout: {
        SDL_Event event = {0};
        SDL_Event *ptr = a[0] ? &event : NULL;
        int rc = op == HOST_SDL_PollEvent ? SDL_PollEvent(ptr)
                                         : SDL_WaitEventTimeout(ptr, (int32_t)a[1]);
        if (!rc || !ptr) return rc;
        /* Only copy pointer-free payloads. Never expose host event padding. */
        uint8_t guest[56] = {0};
        size_t bytes = sdl_event_bytes(event.type);
        if (getenv("MOM_INPUT_TRACE") && (event.type == SDL_JOYAXISMOTION ||
                                         event.type == SDL_CONTROLLERAXISMOTION))
            MRC_LOGD("mom", "SDL input type=%#x instance=%d control=%u value=%d",
                     event.type, event.jaxis.which, event.jaxis.axis, event.jaxis.value);
        if (event.type == SDL_DROPFILE || event.type == SDL_DROPTEXT)
            SDL_free(event.drop.file);
        memcpy(guest, &event, bytes ? bytes : 8);
        if (mom_process_write(process, a[0], guest, sizeof(guest))) return 0;
        if (sdl_watch && event.type >= SDL_JOYAXISMOTION && event.type <= SDL_CONTROLLERDEVICEREMAPPED) {
            uint32_t callback[] = {sdl_watch, sdl_watch_data};
            uint32_t addr = dummy_storage(process, "SDL event watch", sizeof(callback), NULL);
            if (addr && !mom_process_write(process, addr, callback, sizeof(callback))) return addr;
        }
        return 1;
    }
    case HOST_SDL_GL_LoadLibrary: {
        char *path = guest_string_copy(process, a[0], NULL);
        int rc = SDL_GL_LoadLibrary(path);
        free(path);
        return rc;
    }
    case HOST_SDL_GL_UnloadLibrary:
        SDL_GL_UnloadLibrary();
        return 0;
    case HOST_SDL_GL_SetAttribute:
        return SDL_GL_SetAttribute(a[0], a[1]);
    case HOST_SDL_GL_SetSwapInterval:
        return SDL_GL_SetSwapInterval((int32_t)a[0]);
    case HOST_SDL_GL_DeleteContext:
        if (valid && handles[slot].kind == HANDLE_GL) {
            SDL_GL_DeleteContext(handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
        }
        return 0;
    case HOST_SDL_GL_GetProcAddress: {
        char *name = guest_string_copy(process, a[0], NULL);
        if (!name) return 0;
        char symbol[256];
        int n = snprintf(symbol, sizeof(symbol), "_%s", name);
        uint64_t thunk = n > 0 && n < (int)sizeof(symbol) && !strncmp(name, "gl", 2)
                             ? mom_i386_framework_symbol(process, symbol) : 0;
        if (!thunk && n > 0 && n + 3 < (int)sizeof(symbol) && !strncmp(name, "gl", 2)) {
            memcpy(symbol + n, "EXT", 4);
            thunk = mom_i386_framework_symbol(process, symbol);
            if (!thunk && strcmp(name, "glGetProgramiv")) {
                memcpy(symbol + n, "ARB", 4);
                thunk = mom_i386_framework_symbol(process, symbol);
            }
        }
        if (!thunk) MRC_LOGD("mom", "no guest GL thunk for %s", name);
        free(name);
        return thunk;
    }
    }
    if (!window) return op == HOST_SDL_GL_CreateContext ? 0 : -1;
    switch (op) {
    case HOST_SDL_DestroyWindow:
        SDL_DestroyWindow(window);
        handles[slot] = (bridge_handle_t){0};
        break;
    case HOST_SDL_ShowWindow: SDL_ShowWindow(window); break;
    case HOST_SDL_SetWindowIcon:
        if (find_handle(process, a[1], &slot) && handles[slot].kind == HANDLE_SURFACE)
            SDL_SetWindowIcon(window, handles[slot].object);
        break;
    case HOST_SDL_SetWindowGammaRamp: {
        const Uint16 *ramps[3] = {0};
        for (unsigned i = 0; i < 3; i++) {
            if (!a[i + 1]) continue;
            ramps[i] = bridge_pointer(process, a[i + 1], 512, 0);
            if (!ramps[i]) return -1;
        }
        return SDL_SetWindowGammaRamp(window, ramps[0], ramps[1], ramps[2]);
    }
    case HOST_SDL_GetWindowID: return SDL_GetWindowID(window);
    case HOST_SDL_SetWindowBordered: SDL_SetWindowBordered(window, !!a[1]); break;
    case HOST_SDL_HideWindow: SDL_HideWindow(window); break;
    case HOST_SDL_RaiseWindow: SDL_RaiseWindow(window); break;
    case HOST_SDL_SetWindowTitle: {
        char *title = guest_string_copy(process, a[1], NULL);
        if (title) SDL_SetWindowTitle(window, title);
        free(title);
        break;
    }
    case HOST_SDL_SetWindowPosition: SDL_SetWindowPosition(window, a[1], a[2]); break;
    case HOST_SDL_SetWindowSize: SDL_SetWindowSize(window, a[1], a[2]); break;
    case HOST_SDL_GetWindowSize: {
        int w, h;
        SDL_GetWindowSize(window, &w, &h);
        if (a[1]) mom_process_write(process, a[1], &w, 4);
        if (a[2]) mom_process_write(process, a[2], &h, 4);
        break;
    }
    case HOST_SDL_SetWindowFullscreen: return SDL_SetWindowFullscreen(window, a[1]);
    case HOST_SDL_SetWindowDisplayMode: {
        if (!a[1]) return SDL_SetWindowDisplayMode(window, NULL);
        SDL_DisplayMode mode = {0};
        if (mom_process_read(process, a[1], &mode, 16) != MRC_OK) return -1;
        return SDL_SetWindowDisplayMode(window, &mode);
    }
    case HOST_SDL_SetWindowGrab: SDL_SetWindowGrab(window, !!a[1]); break;
    case HOST_SDL_GetWindowGrab: return SDL_GetWindowGrab(window);
    case HOST_SDL_WarpMouseInWindow: SDL_WarpMouseInWindow(window, a[1], a[2]); break;
    case HOST_SDL_GL_CreateContext: {
        SDL_GLContext ctx = SDL_GL_CreateContext(window);
        MRC_LOGD("mom", "SDL_GL_CreateContext: %s", ctx ? "created" : SDL_GetError());
        return sdl_wrap(process, ctx, HANDLE_GL);
    }
    case HOST_SDL_GL_MakeCurrent:
        if (!a[1]) return SDL_GL_MakeCurrent(window, NULL);
        if (!find_handle(process, a[1], &slot) || handles[slot].kind != HANDLE_GL)
            return -1;
        return SDL_GL_MakeCurrent(window, handles[slot].object);
    case HOST_SDL_GL_SwapWindow:
        sdl_test_pad_frame();
        sdl_trace_frame(window);
        SDL_GL_SwapWindow(window);
        MRC_LOGD("mom", "SDL_GL_SwapWindow id=%u", SDL_GetWindowID(window));
        break;
    default: return -1;
    }
    return 0;
}

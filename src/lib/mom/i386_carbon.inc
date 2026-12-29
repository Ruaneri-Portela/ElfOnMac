/* Minimal Carbon/HIToolbox/AGL bridge for classic Mac OS X games (Halo).
 * Windows and GL contexts are real SDL objects; events are translated from
 * SDL into Carbon EventRefs and classic EventRecords. Only guest tokens
 * cross the bridge. */
#include "i386_resources.inc"
static uint32_t carbon_current_window, carbon_handler;
static uint32_t graphics_window;
static uint32_t carbon_handler_refcon, carbon_app_target, carbon_port_token;
static struct carbon_binding {
    uint32_t target, cls, kind, handler, data;
} carbon_bindings[128];
static size_t carbon_binding_count;
static uint32_t carbon_refcons[HANDLE_COUNT];
static int carbon_quit_loop, carbon_sdl_ready;
static uint32_t screen_device;
static uint32_t carbon_frame, replay_frame;
static int replay_scancode;
static int mouse_origin[2], mouse_relative;
static uint32_t agl_contexts[HANDLE_COUNT];
static uint32_t agl_drawables[HANDLE_COUNT], carbon_shown_window;
static struct carbon_surface {
    int width, height, allocated_w, allocated_h;
    GLuint fbo, color, depth;
    int offscreen;
    int presented;
    uint64_t last_swap;
} carbon_surfaces[HANDLE_COUNT];
static const int video_modes[][2] = {
    {640,480}, {800,600}, {960,540}, {1024,768}, {1152,720}, {1280,720},
    {1280,800}, {1280,960}, {1280,1024}, {1366,768}, {1440,900}, {1600,900},
    {1680,1050}, {1920,1080}, {1920,1200}, {2560,1440}
};
static uint32_t carbon_mode;
static int carbon_fps;

/* The guest mode is in pixels. Render independently of Cocoa's point size
 * so even a mode larger than the physical screen can be presented in full. */
static void carbon_target(mom_process_t *p, size_t slot) {
    size_t window_slot;
    carbon_default_fbo = 0;
    if (!find_handle(p, agl_drawables[slot], &window_slot)) return;
    struct carbon_surface *surface = &carbon_surfaces[slot];
    int w = carbon_surfaces[window_slot].width, h = carbon_surfaces[window_slot].height;
    if (!w || !h) return;
    int dw, dh;
    SDL_GL_GetDrawableSize(handles[window_slot].object, &dw, &dh);
    int offscreen = dw < w || dh < h;
    if (surface->allocated_w == w && surface->allocated_h == h && surface->offscreen == offscreen) {
        carbon_default_fbo = offscreen ? surface->fbo : 0;
        return;
    }
    GLint read, draw, rb;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &draw);
    glGetIntegerv(GL_RENDERBUFFER_BINDING_EXT, &rb);
    if (!surface->fbo) {
        glGenFramebuffersEXT(1, &surface->fbo);
        glGenRenderbuffersEXT(1, &surface->color);
        glGenRenderbuffersEXT(1, &surface->depth);
    }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, surface->fbo);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, surface->color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, w, h);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                 GL_RENDERBUFFER_EXT, surface->color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, surface->depth);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, w, h);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT,
                                 GL_RENDERBUFFER_EXT, surface->depth);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT,
                                 GL_RENDERBUFFER_EXT, surface->depth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb);
    if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT) {
        surface->offscreen = offscreen;
        carbon_default_fbo = offscreen ? surface->fbo : 0;
        surface->allocated_w = w;
        surface->allocated_h = h;
        MRC_LOGD("mom", "AGL render target %dx%d", w, h);
    } else {
        surface->allocated_w = surface->allocated_h = 0;
    }
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, read && read != surface->fbo ? read : carbon_default_fbo);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, draw && draw != surface->fbo ? draw : carbon_default_fbo);
}

static void carbon_present(SDL_Window *win, size_t slot) {
    struct carbon_surface *surface = &carbon_surfaces[slot];
    int dw, dh, w = surface->allocated_w, h = surface->allocated_h;
    SDL_GL_GetDrawableSize(win, &dw, &dh);
    GLint read, draw;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &draw);
    if (w && h && dw && dh) {
        if (getenv("MOM_AGL_TRACE")) {
            GLint buf, viewport[4];
            glGetIntegerv(GL_DRAW_BUFFER, &buf);
            glGetIntegerv(GL_VIEWPORT, viewport);
            MRC_LOGD("mom", "present %dx%d -> %dx%d read=%d draw=%d target=%d buf=%#x viewport=%dx%d error=%x",
                     w, h, dw, dh, read, draw, surface->fbo, buf, viewport[2], viewport[3], glGetError());
        }
        glPushAttrib(GL_COLOR_BUFFER_BIT | GL_SCISSOR_BIT);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        if (!surface->offscreen) {
            glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, 0);
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, surface->fbo);
            glBlitFramebufferEXT(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
        glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, surface->fbo);
        glDrawBuffer(GL_BACK);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        double scale = MIN((double)dw / w, (double)dh / h);
        int x = (dw - (int)round(w * scale)) / 2, y = (dh - (int)round(h * scale)) / 2;
        if (getenv("MOM_AGL_TRACE"))
            MRC_LOGD("mom", "fullscreen=%d source=%dx%d drawable=%dx%d content=%d,%d %dx%d",
                     !!(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN),
                     w, h, dw, dh, x, y, dw - 2 * x, dh - 2 * y);
        glBlitFramebufferEXT(0, 0, w, h, x, y, dw - x, dh - y, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        if (getenv("MOM_AGL_TRACE")) MRC_LOGD("mom", "blit error=%x", glGetError());
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    }
    sdl_trace_frame(win);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, read);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, draw);
    if (w && h && dw && dh) glPopAttrib();
}

/* Legacy AGL exposes a GLI context word followed by the inline dispatch table. */
static uint32_t agl_guest_context(mom_process_t *p, uint32_t token) {
    size_t slot;
    if (!find_handle(p, token, &slot)) return 0;
    uint32_t base = stub_base(p);
    uint32_t table[1 + sizeof(GLIFunctionDispatch) / sizeof(void *)];
    table[0] = token;
    for (size_t i = 1; i < sizeof(table) / 4; ++i)
        table[i] = base + thunk_offsets[GLI_MISSING];
#define GLI(field, op) \
    table[1 + offsetof(GLIFunctionDispatch, field) / sizeof(void *)] = \
        base + (gli_offsets[op] ? gli_offsets[op] : thunk_offsets[STUB_FALLBACK_OP])
    GLI(get_string, GL_STRING);
    GLI(get_error, GL_ERROR);
    GLI(get_integerv, GL_INTEGERS);
#define ENTRY(field, name) GLI(field, HOST_gl##name)
    ENTRY(viewport, Viewport);
    ENTRY(hint, Hint);
    ENTRY(stencil_mask, StencilMask);
    ENTRY(stencil_op, StencilOp);
    ENTRY(stencil_func, StencilFunc);
    ENTRY(light_modelfv, LightModelfv);
    ENTRY(light_modeli, LightModeli);
    ENTRY(materialf, Materialf);
    ENTRY(materialfv, Materialfv);
    ENTRY(fogfv, Fogfv);
    ENTRY(fogf, Fogf);
    ENTRY(fogi, Fogi);
    ENTRY(polygon_mode, PolygonMode);
    ENTRY(polygon_offset, PolygonOffset);
    ENTRY(get_floatv, GetFloatv);
    ENTRY(point_parameterf, PointParameterf);
    ENTRY(point_parameterfv, PointParameterfv);
    ENTRY(use_program_object_ARB, UseProgram);
    ENTRY(color4ubv, Color4ubv);
    ENTRY(tex_coord4f, TexCoord4f);
    ENTRY(bind_vertex_array_EXT, BindVertexArrayAPPLE);
    ENTRY(gen_vertex_arrays_EXT, GenVertexArraysAPPLE);
    ENTRY(delete_vertex_arrays_EXT, DeleteVertexArraysAPPLE);
    ENTRY(matrix_mode, MatrixMode);
    ENTRY(load_identity, LoadIdentity);
    ENTRY(load_matrixf, LoadMatrixf);
    ENTRY(mult_matrixf, MultMatrixf);
    ENTRY(push_matrix, PushMatrix);
    ENTRY(pop_matrix, PopMatrix);
    ENTRY(ortho, Ortho);
    ENTRY(clear, Clear);
    ENTRY(clear_depth, ClearDepth);
    ENTRY(clear_color, ClearColor);
    ENTRY(clear_stencil, ClearStencil);
    ENTRY(enable, Enable);
    ENTRY(disable, Disable);
    ENTRY(is_enabled, IsEnabled);
    ENTRY(begin, Begin);
    ENTRY(end, End);
    ENTRY(color4f, Color4f);
    ENTRY(color4ub, Color4ub);
    ENTRY(vertex2i, Vertex2i);
    ENTRY(vertex2f, Vertex2f);
    ENTRY(vertex3f, Vertex3f);
    ENTRY(tex_coord2f, TexCoord2f);
    ENTRY(bind_texture, BindTexture);
    ENTRY(gen_textures, GenTextures);
    ENTRY(delete_textures, DeleteTextures);
    ENTRY(tex_image2D, TexImage2D);
    ENTRY(tex_sub_image2D, TexSubImage2D);
    ENTRY(compressed_tex_image2D, CompressedTexImage2D);
    ENTRY(tex_parameteri, TexParameteri);
    ENTRY(tex_parameterf, TexParameterf);
    ENTRY(tex_parameterfv, TexParameterfv);
    ENTRY(tex_envi, TexEnvi);
    ENTRY(active_texture, ActiveTexture);
    ENTRY(client_active_texture, ClientActiveTexture);
    ENTRY(enable_client_state, EnableClientState);
    ENTRY(disable_client_state, DisableClientState);
    ENTRY(vertex_pointer, VertexPointer);
    ENTRY(normal_pointer, NormalPointer);
    ENTRY(color_pointer, ColorPointer);
    ENTRY(tex_envfv, TexEnvfv);
    ENTRY(tex_envf, TexEnvf);
    ENTRY(tex_image3D, TexImage3D);
    ENTRY(tex_image1D, TexImage1D);
    ENTRY(compressed_tex_image1D, CompressedTexImage1D);
    ENTRY(compressed_tex_sub_image1D, CompressedTexSubImage1D);
    ENTRY(compressed_tex_sub_image2D, CompressedTexSubImage2D);
    ENTRY(compressed_tex_sub_image3D, CompressedTexSubImage3D);
    ENTRY(copy_tex_image1D, CopyTexImage1D);
    ENTRY(copy_tex_image2D, CopyTexImage2D);
    ENTRY(copy_tex_sub_image1D, CopyTexSubImage1D);
    ENTRY(copy_tex_sub_image2D, CopyTexSubImage2D);
    ENTRY(copy_tex_sub_image3D, CopyTexSubImage3D);
    ENTRY(tex_sub_image1D, TexSubImage1D);
    ENTRY(tex_sub_image3D, TexSubImage3D);
    ENTRY(get_tex_image, GetTexImage);
    ENTRY(draw_elements, DrawElements);
    ENTRY(read_pixels, ReadPixels);
    ENTRY(blend_equation, BlendEquation);
    ENTRY(translatef, Translatef);
    ENTRY(scalef, Scalef);
    ENTRY(bind_program_ARB, BindProgramARB);
    ENTRY(gen_programs_ARB, GenProgramsARB);
    ENTRY(delete_programs_ARB, DeleteProgramsARB);
    ENTRY(program_string_ARB, ProgramStringARB);
    ENTRY(get_programiv_ARB, GetProgramivARB);
    ENTRY(program_env_parameter4fv_ARB, ProgramEnvParameter4fvARB);
    ENTRY(program_local_parameter4fv_ARB, ProgramLocalParameter4fvARB);
    ENTRY(program_env_parameters4fv_EXT, ProgramEnvParameters4fvEXT);
    ENTRY(vertex_attrib_pointer_ARB, VertexAttribPointer);
    ENTRY(enable_vertex_attrib_array_ARB, EnableVertexAttribArray);
    ENTRY(disable_vertex_attrib_array_ARB, DisableVertexAttribArray);
    ENTRY(bind_buffer, BindBufferARB);
    ENTRY(gen_buffers, GenBuffersARB);
    ENTRY(delete_buffers, DeleteBuffersARB);
    ENTRY(buffer_data, BufferDataARB);
    ENTRY(map_buffer, MapBufferARB);
    ENTRY(unmap_buffer, UnmapBuffer);
    ENTRY(push_client_attrib, PushClientAttrib);
    ENTRY(pop_client_attrib, PopClientAttrib);
    ENTRY(tex_coord_pointer, TexCoordPointer);
    ENTRY(draw_arrays, DrawArrays);
    ENTRY(draw_range_elements, DrawRangeElements);
    ENTRY(pixel_storei, PixelStorei);
    ENTRY(draw_buffer, DrawBuffer);
    ENTRY(read_buffer, ReadBuffer);
    ENTRY(cull_face, CullFace);
    ENTRY(front_face, FrontFace);
    ENTRY(shade_model, ShadeModel);
    ENTRY(depth_mask, DepthMask);
    ENTRY(depth_func, DepthFunc);
    ENTRY(depth_range, DepthRange);
    ENTRY(alpha_func, AlphaFunc);
    ENTRY(blend_func, BlendFunc);
    ENTRY(color_mask, ColorMask);
    ENTRY(scissor, Scissor);
    ENTRY(push_attrib, PushAttrib);
    ENTRY(pop_attrib, PopAttrib);
    ENTRY(flush, Flush);
    ENTRY(finish, Finish);
#undef ENTRY
#undef GLI
    uint32_t addr = bridge_malloc(p, sizeof(table));
    if (!addr || mom_process_write(p, addr, table, sizeof(table))) return 0;
    agl_contexts[slot] = addr;
    return addr;
}

static int agl_slot(uint32_t context, size_t *slot) {
    for (size_t i = 0; context && i < HANDLE_COUNT; ++i) {
        if (agl_contexts[i] == context && handles[i].kind == HANDLE_GL) {
            *slot = i;
            return 1;
        }
    }
    return 0;
}

#include "i386_sound.inc"

static SDL_GameController *carbon_pad;
static uint8_t pad_keys[SDL_NUM_SCANCODES];

static void carbon_pad_open(int index) {
    if (!carbon_pad && SDL_IsGameController(index))
        carbon_pad = SDL_GameControllerOpen(index);
}

/* Carbon games poll GetKeys as well as consuming key events. */
static void carbon_pad_key(SDL_Scancode code, int pressed) {
    if (pad_keys[code] == pressed) return;
    pad_keys[code] = pressed;
    SDL_Event event = {0};
    event.type = pressed ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.state = pressed ? SDL_PRESSED : SDL_RELEASED;
    event.key.keysym.scancode = code;
    event.key.keysym.sym = SDL_GetKeyFromScancode(code);
    SDL_PushEvent(&event);
    if (getenv("MOM_INPUT_TRACE"))
        MRC_LOGD("mom", "Carbon pad scancode=%d pressed=%d", code, pressed);
}

static void carbon_pad_update(void) {
    if (!carbon_pad) return;
    SDL_GameControllerUpdate();
    int focused = SDL_GetKeyboardFocus() != NULL;
#if SDL_VERSION_ATLEAST(2, 0, 14)
    /* A replay targets this guest even if a second test window has focus. */
    if (test_pad && SDL_GameControllerGetJoystick(carbon_pad) == test_pad) focused = 1;
#endif
    int active = SDL_GameControllerGetAttached(carbon_pad) && focused;
    int x = active ? SDL_GameControllerGetAxis(carbon_pad, SDL_CONTROLLER_AXIS_LEFTX) : 0;
    int y = active ? SDL_GameControllerGetAxis(carbon_pad, SDL_CONTROLLER_AXIS_LEFTY) : 0;
    carbon_pad_key(SDL_SCANCODE_W, y < -12000);
    carbon_pad_key(SDL_SCANCODE_S, y > 12000);
    carbon_pad_key(SDL_SCANCODE_A, x < -12000);
    carbon_pad_key(SDL_SCANCODE_D, x > 12000);
    static const struct { SDL_GameControllerButton button; SDL_Scancode code; } buttons[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_SCANCODE_UP},
        {SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_SCANCODE_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_SCANCODE_LEFT},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_SCANCODE_RIGHT},
        {SDL_CONTROLLER_BUTTON_A, SDL_SCANCODE_RETURN},
        {SDL_CONTROLLER_BUTTON_B, SDL_SCANCODE_ESCAPE},
        {SDL_CONTROLLER_BUTTON_X, SDL_SCANCODE_E},
        {SDL_CONTROLLER_BUTTON_Y, SDL_SCANCODE_SPACE},
    };
    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i)
        carbon_pad_key(buttons[i].code, active && SDL_GameControllerGetButton(carbon_pad, buttons[i].button));
    if (!SDL_GameControllerGetAttached(carbon_pad)) {
        SDL_GameControllerClose(carbon_pad);
        carbon_pad = NULL;
        for (int i = 0; i < SDL_NumJoysticks(); ++i) carbon_pad_open(i);
    }
}

static void carbon_reset(void) {
    if (carbon_pad) SDL_GameControllerClose(carbon_pad);
    carbon_pad = NULL;
    memset(pad_keys, 0, sizeof(pad_keys));
    sound_reset();
    if (mouse_relative) SDL_SetRelativeMouseMode(SDL_FALSE);
    carbon_binding_count = 0;
    carbon_frame = replay_frame = replay_scancode = mouse_relative = 0;
    mouse_origin[0] = mouse_origin[1] = 0;
    memset(agl_contexts, 0, sizeof(agl_contexts));
    memset(agl_drawables, 0, sizeof(agl_drawables));
    memset(carbon_surfaces, 0, sizeof(carbon_surfaces));
    carbon_shown_window = 0;
    carbon_mode = 0;
    carbon_default_fbo = 0;
    carbon_fps = getenv("MOM_FPS") ? atoi(getenv("MOM_FPS")) : 0;
    graphics_window = 0;
    key_dialog = 0;
    memset(key_fields, 0, sizeof(key_fields));
    [resource_file release];
    resource_file = nil;
    [license_text release];
    license_text = nil;
    license_window = 0;
    carbon_current_window = carbon_current_gl = carbon_handler = 0;
    agl_pass.context = 0;
    carbon_handler_refcon = carbon_app_target = carbon_port_token = 0;
    memset(carbon_refcons, 0, sizeof(carbon_refcons));
    carbon_quit_loop = screen_device = 0;
}

static int carbon_init_sdl(void) {
    if (!carbon_sdl_ready) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) return 0;
        carbon_sdl_ready = 1;
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
            sdl_test_pad_init();
            for (int i = 0; i < SDL_NumJoysticks(); ++i) carbon_pad_open(i);
        }
    }
    return 1;
}

static SDL_Window *carbon_window(const mom_process_t *p, uint64_t token) {
    size_t slot;
    if (find_handle(p, token, &slot) && handles[slot].kind == HANDLE_WINDOW)
        return handles[slot].object;
    return NULL;
}

static void carbon_fit_window(SDL_Window *win, int width, int height) {
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) return;
    SDL_Rect area;
    int display = SDL_GetWindowDisplayIndex(win);
    if (SDL_GetDisplayUsableBounds(display, &area)) return;
    int top = 0, left = 0, bottom = 0, right = 0;
    SDL_GetWindowBordersSize(win, &top, &left, &bottom, &right);
    int avail_w = MAX(1, area.w - left - right);
    int avail_h = MAX(1, area.h - MAX(36, top) - bottom);
    double scale = MIN(1., MIN((double)avail_w / width, (double)avail_h / height));
    int w = round(width * scale), h = round(height * scale);
    SDL_SetWindowSize(win, w, h);
    SDL_SetWindowPosition(win, area.x + left + (avail_w - w) / 2,
                          area.y + MAX(36, top) + (avail_h - h) / 2);
}

static void carbon_mouse_point(mom_process_t *p, int *x, int *y) {
    size_t slot;
    SDL_Window *win = carbon_window(p, carbon_shown_window);
    if (!win || !find_handle(p, carbon_shown_window, &slot)) return;
    int w = carbon_surfaces[slot].width, h = carbon_surfaces[slot].height, ww, wh;
    SDL_GetWindowSize(win, &ww, &wh);
    if (!w || !h || !ww || !wh) return;
    double scale = MIN((double)ww / w, (double)wh / h);
    *x = MAX(0, MIN(w - 1, (int)((*x - (ww - w * scale) / 2) / scale)));
    *y = MAX(0, MIN(h - 1, (int)((*y - (wh - h * scale) / 2) / scale)));
}

static uint32_t carbon_create_window(mom_process_t *p, int width, int height, int hidden) {
    if (!carbon_init_sdl()) return 0;
    if (width < 64) width = 800;
    if (height < 64) height = 600;
    if (width > 4096) width = 4096;
    if (height > 4096) height = 4096;
    SDL_Window *win = SDL_CreateWindow("Halo", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 640, 480,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                       (hidden ? SDL_WINDOW_HIDDEN : 0));
    if (!win) return 0;
    carbon_fit_window(win, width, height);
    uint32_t token = sdl_wrap(p, win, HANDLE_WINDOW);
    if (token) {
        size_t slot;
        if (find_handle(p, token, &slot))
            carbon_surfaces[slot] = (struct carbon_surface){width, height};
        carbon_current_window = token;
        carbon_port_token = token;
    }
    return token;
}

static SDL_Window *carbon_gl_window(mom_process_t *p) {
    SDL_Window *win = carbon_window(p, carbon_current_window);
    if (!win && carbon_current_window)
        win = carbon_window(p, carbon_port_token);
    if (!win) {
        carbon_create_window(p, 960, 540, 1);
        win = carbon_window(p, carbon_current_window);
    }
    return win;
}

static int16_t carbon_rd16(mom_process_t *p, uint64_t address) {
    int16_t value = 0;
    mom_process_read(p, address, &value, 2);
    return value;
}

static void carbon_wr16(mom_process_t *p, uint64_t address, int16_t value) {
    mom_process_write(p, address, &value, 2);
}

static void carbon_write_rect(mom_process_t *p, uint64_t address, int top,
                              int left, int bottom, int right) {
    int16_t rect[4] = {(int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right};
    mom_process_write(p, address, rect, sizeof(rect));
}

static uint32_t carbon_ticks(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)(now.tv_sec * 60 + now.tv_nsec * 60 / 1000000000);
}

static uint16_t carbon_mac_keycode(int scancode) {
    switch (scancode) {
    case SDL_SCANCODE_A: return 0;
    case SDL_SCANCODE_S: return 1;
    case SDL_SCANCODE_D: return 2;
    case SDL_SCANCODE_F: return 3;
    case SDL_SCANCODE_H: return 4;
    case SDL_SCANCODE_G: return 5;
    case SDL_SCANCODE_Z: return 6;
    case SDL_SCANCODE_X: return 7;
    case SDL_SCANCODE_C: return 8;
    case SDL_SCANCODE_V: return 9;
    case SDL_SCANCODE_B: return 11;
    case SDL_SCANCODE_Q: return 12;
    case SDL_SCANCODE_W: return 13;
    case SDL_SCANCODE_E: return 14;
    case SDL_SCANCODE_R: return 15;
    case SDL_SCANCODE_Y: return 16;
    case SDL_SCANCODE_T: return 17;
    case SDL_SCANCODE_1: return 18;
    case SDL_SCANCODE_2: return 19;
    case SDL_SCANCODE_3: return 20;
    case SDL_SCANCODE_4: return 21;
    case SDL_SCANCODE_6: return 22;
    case SDL_SCANCODE_5: return 23;
    case SDL_SCANCODE_EQUALS: return 24;
    case SDL_SCANCODE_9: return 25;
    case SDL_SCANCODE_7: return 26;
    case SDL_SCANCODE_MINUS: return 27;
    case SDL_SCANCODE_8: return 28;
    case SDL_SCANCODE_0: return 29;
    case SDL_SCANCODE_RIGHTBRACKET: return 30;
    case SDL_SCANCODE_O: return 31;
    case SDL_SCANCODE_U: return 32;
    case SDL_SCANCODE_LEFTBRACKET: return 33;
    case SDL_SCANCODE_I: return 34;
    case SDL_SCANCODE_P: return 35;
    case SDL_SCANCODE_RETURN: return 36;
    case SDL_SCANCODE_KP_ENTER: return 76;
    case SDL_SCANCODE_L: return 37;
    case SDL_SCANCODE_J: return 38;
    case SDL_SCANCODE_APOSTROPHE: return 39;
    case SDL_SCANCODE_K: return 40;
    case SDL_SCANCODE_SEMICOLON: return 41;
    case SDL_SCANCODE_BACKSLASH: return 42;
    case SDL_SCANCODE_COMMA: return 43;
    case SDL_SCANCODE_SLASH: return 44;
    case SDL_SCANCODE_N: return 45;
    case SDL_SCANCODE_M: return 46;
    case SDL_SCANCODE_PERIOD: return 47;
    case SDL_SCANCODE_TAB: return 48;
    case SDL_SCANCODE_SPACE: return 49;
    case SDL_SCANCODE_GRAVE: return 50;
    case SDL_SCANCODE_BACKSPACE: return 51;
    case SDL_SCANCODE_ESCAPE: return 53;
    case SDL_SCANCODE_LEFT: return 123;
    case SDL_SCANCODE_RIGHT: return 124;
    case SDL_SCANCODE_DOWN: return 125;
    case SDL_SCANCODE_UP: return 126;
    case SDL_SCANCODE_F1: return 122;
    case SDL_SCANCODE_F2: return 120;
    case SDL_SCANCODE_F3: return 99;
    case SDL_SCANCODE_F4: return 118;
    case SDL_SCANCODE_F5: return 96;
    case SDL_SCANCODE_F6: return 97;
    case SDL_SCANCODE_LSHIFT: return 56;
    case SDL_SCANCODE_RSHIFT: return 60;
    case SDL_SCANCODE_LCTRL: return 59;
    case SDL_SCANCODE_RCTRL: return 62;
    case SDL_SCANCODE_LALT: return 58;
    case SDL_SCANCODE_RALT: return 61;
    case SDL_SCANCODE_LGUI: return 55;
    case SDL_SCANCODE_RGUI: return 54;
    default: return 0xffff;
    }
}

static uint16_t carbon_modifiers(void) {
    SDL_Keymod mod = SDL_GetModState();
    uint16_t flags = 0;
    if (mod & KMOD_GUI) flags |= 256;
    if (mod & KMOD_SHIFT) flags |= 512;
    if (mod & KMOD_CAPS) flags |= 1024;
    if (mod & KMOD_ALT) flags |= 2048;
    if (mod & KMOD_CTRL) flags |= 4096;
    return flags;
}

/* EventRef guest layout: class, kind, ticks, Point(v,h), keycode,
 * modifiers, button, flags(quit). */
enum {
    CEVENT_CLASS = 0, CEVENT_KIND = 4, CEVENT_TICKS = 8, CEVENT_POINT = 12,
    CEVENT_KEY = 16, CEVENT_MODS = 20, CEVENT_BUTTON = 24, CEVENT_QUIT = 28,
    CEVENT_SIZE = 32,
    CEVENT_CLASS_KEYBOARD = 0x6b657962, /* 'keyb' */
    CEVENT_CLASS_MOUSE = 0x6d6f7573,    /* 'mous' */
    CEVENT_CLASS_APP = 0x61657674,      /* 'aevt' */
    CEVENT_QUIT_KIND = 0x71756974,      /* 'quit' */
};

static uint32_t carbon_translate_event(mom_process_t *p, const SDL_Event *event) {
    uint32_t words[8] = {0};
    int x = 0, y = 0;
    switch (event->type) {
    case SDL_CONTROLLERDEVICEADDED:
        carbon_pad_open(event->cdevice.which);
        return 0;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        if (event->key.keysym.sym == SDLK_F11) {
            SDL_Window *win = carbon_window(p, carbon_shown_window);
            if (win && event->type == SDL_KEYDOWN && !event->key.repeat)
                SDL_SetWindowFullscreen(win, SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN
                                                 ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
            return 0;
        }
        words[0] = CEVENT_CLASS_KEYBOARD;
        words[1] = event->type == SDL_KEYUP ? 3 : event->key.repeat ? 2 : 1;
        words[4] = carbon_mac_keycode(event->key.keysym.scancode);
        if (event->key.keysym.sym >= 0 && event->key.keysym.sym < 128)
            words[7] = event->key.keysym.sym;
        if ((event->key.keysym.mod & KMOD_SHIFT) && words[7] >= 'a' && words[7] <= 'z')
            words[7] -= 32;
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        words[0] = CEVENT_CLASS_MOUSE;
        words[1] = event->type == SDL_MOUSEBUTTONDOWN ? 1 : 2;
        words[6] = event->button.button == SDL_BUTTON_LEFT ? 1 :
                   event->button.button == SDL_BUTTON_RIGHT ? 2 : 3;
        x = event->button.x;
        y = event->button.y;
        break;
    case SDL_MOUSEMOTION:
        words[0] = CEVENT_CLASS_MOUSE;
        words[1] = 5;
        x = event->motion.x;
        y = event->motion.y;
        break;
    case SDL_WINDOWEVENT:
        if (event->window.event != SDL_WINDOWEVENT_CLOSE ||
            SDL_GetWindowFromID(event->window.windowID) != carbon_window(p, carbon_current_window))
            return 0;
        /* fall through */
    case SDL_QUIT:
        words[0] = CEVENT_CLASS_APP;
        words[1] = CEVENT_QUIT_KIND;
        words[7] = 1;
        break;
    default:
        return 0;
    }
    uint32_t token = bridge_malloc(p, CEVENT_SIZE + 16);
    if (!token) return 0;
    if (words[0] == CEVENT_CLASS_MOUSE) carbon_mouse_point(p, &x, &y);
    words[2] = carbon_ticks();
    words[3] = (uint32_t)(uint16_t)x << 16 | (uint16_t)y;
    uint16_t mods = carbon_modifiers();
    memcpy((uint8_t *)words + CEVENT_MODS, &mods, 2);
    if (mom_process_write(p, token, words, sizeof(words)) != MRC_OK) return 0;
    uint32_t refs = 1;
    mom_process_write(p, token + CEVENT_SIZE, &refs, 4);
    return token;
}

static int64_t carbon_call(mom_process_t *p, unsigned op, const uint64_t a[8]) {
    static int carbon_trace = -1;
    if (carbon_trace < 0) carbon_trace = getenv("MOM_CARBON_TRACE") != NULL;
    if (carbon_trace)
        fprintf(stderr, "[carbon] %s (%#llx %#llx %#llx %#llx)\n", calls[op].name,
                (unsigned long long)a[0], (unsigned long long)a[1],
                (unsigned long long)a[2], (unsigned long long)a[3]);
    switch (op) {
    case GLI_MISSING: {
        if (getenv("MOM_GL_TRACE_FRAMES")) {
            uint32_t pc;
            static uint32_t seen[256];
            if (!mom_process_read(p, a[0] - 4, &pc, 4)) {
                for (size_t i = 0; i < 256; ++i) {
                    if (seen[i] == pc) break;
                    if (seen[i]) continue;
                    seen[i] = pc;
                    MRC_LOGD("mom", "missing GLI call before %#x", pc);
                    break;
                }
            }
        }
        return 0;
    }
    case QD_ADD_PT:
    case QD_SUB_PT: {
        int16_t dst[2] = {carbon_rd16(p, a[1]), carbon_rd16(p, a[1] + 2)};
        int16_t src_v = (int16_t)a[0], src_h = (int16_t)(a[0] >> 16);
        int sign = op == QD_ADD_PT ? 1 : -1;
        carbon_wr16(p, a[1], dst[0] + sign * src_v);
        carbon_wr16(p, a[1] + 2, dst[1] + sign * src_h);
        return 0;
    }
    case QD_EQUAL_PT: return a[0] == a[1];
    case QD_PT_IN_RECT: {
        int16_t r[4];
        if (mom_process_read(p, a[1], r, sizeof(r)) != MRC_OK) return 0;
        int v = (int16_t)a[0], h = (int16_t)(a[0] >> 16);
        return v >= r[0] && v < r[2] && h >= r[1] && h < r[3];
    }
    case QD_OFFSET_RECT: {
        int16_t r[4];
        if (mom_process_read(p, a[0], r, sizeof(r)) != MRC_OK) return paramErr;
        r[0] += (int16_t)a[2];
        r[2] += (int16_t)a[2];
        r[1] += (int16_t)a[1];
        r[3] += (int16_t)a[1];
        mom_process_write(p, a[0], r, sizeof(r));
        return 0;
    }
    case QD_EMPTY_RECT: {
        int16_t r[4];
        if (mom_process_read(p, a[0], r, sizeof(r)) != MRC_OK) return 1;
        return r[0] >= r[2] || r[1] >= r[3];
    }
    case QD_EQUAL_RECT: {
        int16_t r1[4], r2[4];
        if (mom_process_read(p, a[0], r1, sizeof(r1)) != MRC_OK ||
            mom_process_read(p, a[1], r2, sizeof(r2)) != MRC_OK)
            return 0;
        return !memcmp(r1, r2, sizeof(r1));
    }
    case QD_SET_RECT: {
        int16_t r[4] = {(int16_t)a[2], (int16_t)a[1], (int16_t)a[4], (int16_t)a[3]};
        mom_process_write(p, a[0], r, sizeof(r));
        return 0;
    }
    case QD_PIN_RECT: {
        int16_t r[4];
        if (mom_process_read(p, a[1], r, sizeof(r)) != MRC_OK) return a[0];
        int v = (int16_t)a[0], h = (int16_t)(a[0] >> 16);
        v = v < r[0] ? r[0] : v > r[2] - 1 ? r[2] - 1 : v;
        h = h < r[1] ? r[1] : h > r[3] - 1 ? r[3] - 1 : h;
        return (int64_t)((uint32_t)(uint16_t)v | (uint32_t)(uint16_t)h << 16);
    }
    case QD_BACK_COLOR:
    case QD_FORE_COLOR:
    case QD_RGB_BACK:
    case QD_RGB_FORE:
    case QD_PEN_NORMAL:
    case QD_INIT_CURSOR:
    case QD_HIDE_CURSOR:
    case QD_SHOW_CURSOR:
    case QD_SET_CURSOR:
    case QD_BEGIN_UPDATE:
    case QD_END_UPDATE:
    case QD_FILL_RECT:
    case QD_ERASE_RECT:
    case QD_PAINT_RECT:
    case QD_FRAME_RECT:
    case QD_INVERT_RECT:
    case QD_CLIP_RECT:
    case QD_SYS_BEEP:
    case QD_HIDE_MENUBAR:
    case QD_SHOW_MENUBAR:
        return 0;
    case QD_GET_PORT_BOUNDS: {
        SDL_Window *win = carbon_window(p, a[0]);
        int w = 800, h = 600;
        size_t slot;
        if (win && find_handle(p, a[0], &slot)) {
            w = carbon_surfaces[slot].width;
            h = carbon_surfaces[slot].height;
        }
        carbon_write_rect(p, a[1], 0, 0, h, w);
        return 0;
    }
    case WIN_CLASSIC: {
        int16_t r[4];
        if (mom_process_read(p, a[1], r, sizeof(r))) return 0;
        return carbon_create_window(p, r[3] - r[1], r[2] - r[0], !a[3]);
    }
    case WIN_CREATE:
    case WIN_CREATE_NIB: {
        if (op == WIN_CREATE_NIB) {
            CFStringRef name = copy_file_string(p, a[1]);
            int license = name && CFEqual(name, CFSTR("EULA"));
            int graphics = name && CFEqual(name, CFSTR("Graphics")) && app_bundle &&
                           CFBundleGetIdentifier(app_bundle) &&
                           CFEqual(CFBundleGetIdentifier(app_bundle), CFSTR("com.macsoft.halo"));
            if (name) CFRelease(name);
            if (license || graphics) {
                uint32_t *window = license ? &license_window : &graphics_window;
                *window = bridge_malloc(p, 16);
                if (*window && !mom_process_write(p, a[2], window, 4)) return noErr;
                if (*window) bridge_free(p, *window);
                *window = 0;
                return paramErr;
            }
        }
        int width = 960, height = 540;
        if (op == WIN_CREATE && a[2]) {
            int16_t r[4];
            if (mom_process_read(p, a[2], r, sizeof(r)) == MRC_OK) {
                width = r[3] - r[1];
                height = r[2] - r[0];
            }
        }
        /* CreateNewWindow is initially hidden, including the fullscreen backdrop. */
        uint32_t token = carbon_create_window(p, width, height, 1);
        if (!token) return paramErr;
        uint64_t out = op == WIN_CREATE ? a[3] : a[2];
        if (mom_process_write(p, out, &token, 4) != MRC_OK) return paramErr;
        return 0;
    }
    case WIN_DISPOSE: {
        for (size_t i = carbon_binding_count; i > 0; --i) {
            if (carbon_bindings[i - 1].target == a[0])
                carbon_bindings[i - 1] = carbon_bindings[--carbon_binding_count];
        }
        if (graphics_window && a[0] == graphics_window) {
            bridge_free(p, graphics_window);
            graphics_window = 0;
            return noErr;
        }
        if (license_window && a[0] == license_window) {
            bridge_free(p, license_window);
            license_window = 0;
            [license_text release];
            license_text = nil;
            return noErr;
        }
        size_t slot;
        SDL_Window *win = carbon_window(p, a[0]);
        if (win && find_handle(p, a[0], &slot)) {
            SDL_DestroyWindow(win);
            handles[slot] = (bridge_handle_t){0};
            if (carbon_shown_window == a[0]) carbon_shown_window = 0;
            if (carbon_current_window == a[0]) carbon_current_window = carbon_shown_window;
            if (carbon_port_token == a[0]) carbon_port_token = carbon_shown_window;
            for (size_t i = 0; i < HANDLE_COUNT; ++i)
                if (agl_drawables[i] == a[0]) agl_drawables[i] = 0;
        }
        return 0;
    }
    case WIN_SHOW: {
        SDL_Window *win = carbon_window(p, a[0]);
        if (win) {
            carbon_shown_window = carbon_current_window = a[0];
            SDL_ShowWindow(win);
            SDL_RaiseWindow(win);
        }
        return 0;
    }
    case WIN_HIDE: {
        SDL_Window *win = carbon_window(p, a[0]);
        if (win) SDL_HideWindow(win);
        return 0;
    }
    case WIN_ACTIVATE:
    case WIN_SELECT:
    case WIN_BRING_FRONT: {
        SDL_Window *win = carbon_window(p, a[0]);
        if (win) SDL_RaiseWindow(win);
        return 0;
    }
    case WIN_FRONT_WINDOW: return carbon_current_window;
    case WIN_NEXT: return 0;
    case WIN_BOUNDS: {
        SDL_Window *win = carbon_window(p, a[0]);
        int x = 0, y = 0, w = 800, h = 600;
        if (win) {
            SDL_GetWindowPosition(win, &x, &y);
            size_t slot;
            if (find_handle(p, a[0], &slot)) {
                w = carbon_surfaces[slot].width;
                h = carbon_surfaces[slot].height;
            }
        }
        carbon_write_rect(p, a[2], y, x, y + h, x + w);
        return 0;
    }
    case WIN_SET_BOUNDS: {
        SDL_Window *win = carbon_window(p, a[0]);
        int16_t r[4];
        size_t slot;
        if (win && find_handle(p, a[0], &slot) && !mom_process_read(p, a[2], r, sizeof(r))) {
            int w = MAX(64, r[3] - r[1]), h = MAX(64, r[2] - r[0]);
            carbon_surfaces[slot].width = w;
            carbon_surfaces[slot].height = h;
            carbon_fit_window(win, w, h);
            size_t context;
            if (agl_slot(carbon_current_gl, &context) && agl_drawables[context] == a[0])
                carbon_target(p, context);
        }
        return 0;
    }
    case WIN_SET_TITLE: {
        SDL_Window *win = carbon_window(p, a[0]);
        CFTypeRef text = guest_object(p, a[1]);
        if (win && text && CFGetTypeID(text) == CFStringGetTypeID()) {
            char title[256];
            if (CFStringGetCString((CFStringRef)text, title, sizeof(title),
                                   kCFStringEncodingUTF8))
                SDL_SetWindowTitle(win, title);
        }
        return 0;
    }
    case WIN_VISIBLE: {
        SDL_Window *win = carbon_window(p, a[0]);
        return win && (SDL_GetWindowFlags(win) & SDL_WINDOW_SHOWN);
    }
    case WIN_KIND: return 1;
    case WIN_GET_PORT: return a[0];
    case WIN_FROM_PORT: return a[0];
    case PORT_GET: return carbon_port_token ? carbon_port_token : carbon_current_window;
    case PORT_SET:
        carbon_port_token = a[0];
        return 0;
    case WIN_GET_REFCON: {
        size_t slot;
        return find_handle(p, a[0], &slot) ? carbon_refcons[slot] : 0;
    }
    case WIN_SET_REFCON: {
        size_t slot;
        if (find_handle(p, a[0], &slot)) carbon_refcons[slot] = a[1];
        return 0;
    }
    case WIN_EVENT_TARGET: return a[0];
    case EVT_APP_TARGET:
    case EVT_GET_LOOP:
        if (!carbon_app_target) carbon_app_target = bridge_malloc(p, 4);
        return carbon_app_target;
    case EVT_RECEIVE: {
        if (!carbon_init_sdl()) return -9875;
        double timeout = double_from_words(a, 2);
        int poll = a[4] != 0 || timeout == 0;
        for (;;) {
            SDL_Event event;
            int got;
            if (poll) got = SDL_PollEvent(&event);
            else if (timeout < 0) got = SDL_WaitEvent(&event);
            else got = SDL_WaitEventTimeout(&event, (int)(timeout * 1000));
            if (!got) return -9875; /* eventLoopTimedOutErr */
            uint32_t token = carbon_translate_event(p, &event);
            if (!token) continue;
            if (mom_process_write(p, a[5], &token, 4) != MRC_OK) return paramErr;
            return 0;
        }
    }
    case EVT_WAIT_NEXT: {
        if (!carbon_init_sdl()) return 0;
        SDL_Event event;
        int got = a[2] ? SDL_WaitEventTimeout(&event, (int)((uint32_t)a[2] * 1000 / 60))
                       : SDL_PollEvent(&event);
        uint32_t record = a[1];
        uint16_t what = 0;
        uint32_t words[5] = {0};
        if (got) {
            uint32_t token = carbon_translate_event(p, &event);
            if (token) {
                uint32_t fields[8];
                if (mom_process_read(p, token, fields, sizeof(fields)) == MRC_OK) {
                    if (fields[0] == CEVENT_CLASS_KEYBOARD)
                        what = fields[1] == 1 ? 3 : fields[1] == 2 ? 5 : 4;
                    else if (fields[0] == CEVENT_CLASS_MOUSE)
                        what = fields[1] == 1 ? 1 : fields[1] == 2 ? 2 : 0;
                    else if (fields[7])
                        what = 23;
                    words[1] = (fields[7] & 255) | (fields[4] & 255) << 8;
                    words[2] = fields[2];
                    words[3] = fields[3];
                    memcpy((uint8_t *)words + 16, (uint8_t *)fields + CEVENT_MODS, 2);
                }
                bridge_free(p, token);
            }
        }
        memcpy((uint8_t *)words, &what, 2);
        if (record) mom_process_write(p, record, words, sizeof(words));
        return what != 0;
    }
    case EVT_CLASS:
    case EVT_KIND: {
        uint32_t value = 0;
        mom_process_read(p, a[0] + (op == EVT_CLASS ? CEVENT_CLASS : CEVENT_KIND),
                         &value, 4);
        return value;
    }
    case EVT_CONVERT: {
        uint32_t fields[8] = {0};
        if (mom_process_read(p, a[0], fields, sizeof(fields)) != MRC_OK) return paramErr;
        uint16_t what = 0;
        if (fields[0] == CEVENT_CLASS_KEYBOARD) what = fields[1] == 1 ? 3 : fields[1] == 2 ? 5 : 4;
        else if (fields[0] == CEVENT_CLASS_MOUSE) what = fields[1] == 1 ? 1 : fields[1] == 2 ? 2 : 0;
        else if (fields[7]) what = 23;
        uint32_t words[5] = {0};
        memcpy(words, &what, 2);
        words[1] = (fields[7] & 255) | (fields[4] & 255) << 8;
        words[2] = fields[2];
        words[3] = fields[3];
        memcpy((uint8_t *)words + 16, (uint8_t *)fields + CEVENT_MODS, 2);
        mom_process_write(p, a[1], words, sizeof(words));
        return 0;
    }
    case EVT_PARAM:
    case EVT_SET_PARAM: {
        uint32_t fields[8] = {0};
        if (mom_process_read(p, a[0], fields, sizeof(fields)) != MRC_OK) return paramErr;
        uint32_t name = a[1];
        uint32_t actual_size_addr = 0, data_addr = a[6];
        if (op == EVT_PARAM) {
            /* Variadic-style thunk: a[5] points at the stack slot holding
             * actualSize, followed by the data pointer slot. */
            uint32_t pair[2];
            if (mom_process_read(p, a[5], pair, sizeof(pair)) != MRC_OK) return paramErr;
            actual_size_addr = pair[0];
            data_addr = pair[1];
        }
        const void *source = NULL;
        uint32_t size = 0;
        union {
            uint16_t u16;
            uint32_t u32;
            double dbl;
            uint32_t point;
        } value = {0};
        switch (name) {
        case 0x2d2d2d2d: /* direct object: packed HICommand */
            if (op != EVT_PARAM || fields[0] != 0x636d6473 || a[2] != 0x68636d64)
                return paramErr;
            source = fields + 2;
            size = 14;
            break;
        case 'kchr':
            source = &fields[7];
            size = 1;
            break;
        case 'kcod':
            source = &fields[4];
            size = 4;
            break;
        case 'wind':
            value.u32 = carbon_current_window;
            source = &value.u32;
            size = 4;
            break;
        case 0x636f6465: /* 'code' */
            value.u16 = (uint16_t)fields[4];
            source = &value.u16;
            size = 2;
            break;
        case 0x6b6d6f64: /* 'kmod' */
            value.u32 = fields[5] & 0xffff;
            source = &value.u32;
            size = 4;
            break;
        case 0x6d62746e: /* 'mbtn' */
            value.u16 = fields[6];
            source = &value.u16;
            size = 2;
            break;
        case 'mloc':
        case 0x6d706c63: /* 'mplc' */
            value.point = fields[3];
            source = &value.point;
            size = 4;
            break;
        case 'ccnt':
            value.u32 = 1;
            source = &value.u32;
            size = 4;
            break;
        case 0x6576746d: /* 'evtm' */
            value.dbl = CFAbsoluteTimeGetCurrent();
            source = &value.dbl;
            size = 8;
            break;
        default:
            return paramErr;
        }
        if (op == EVT_SET_PARAM) {
            uint32_t count = MIN(a[3], size);
            uint8_t buffer[8] = {0};
            if (count && mom_process_read(p, a[4], buffer, count) != MRC_OK)
                return paramErr;
            if (name == 0x636f6465 && count >= 2) memcpy(&fields[4], buffer, 2);
            if (name == 0x6d706c63 && count >= 4) fields[3] = *(uint32_t *)buffer;
            if (name == 0x6d62746e && count >= 4) fields[6] = *(uint32_t *)buffer;
            if (name == 0x6b6d6f64 && count >= 4) fields[5] = *(uint32_t *)buffer;
            mom_process_write(p, a[0], fields, sizeof(fields));
            return 0;
        }
        if (a[3]) mom_process_write(p, a[3], &a[2], 4);
        if (actual_size_addr) mom_process_write(p, actual_size_addr, &size, 4);
        uint32_t count = MIN((uint32_t)a[4], size);
        if (count && data_addr)
            mom_process_write(p, data_addr, source, count);
        return count < size ? -28 : 0; /* bufferTooSmallErr */
    }
    case EVT_RELEASE:
    case EVT_RETAIN: {
        uint32_t *header = bridge_allocation(p, a[0]);
        if (!header || header[0] != CEVENT_SIZE + 16) return 0;
        uint32_t *refs = header + 4 + CEVENT_SIZE / 4;
        if (op == EVT_RETAIN) {
            ++*refs;
            return a[0];
        }
        if (!--*refs) bridge_free(p, a[0]);
        return 0;
    }
    case HANDLER_UPP:
        return a[0];
    case EVT_INSTALL:
        if (a[2] > 128 - carbon_binding_count) return memFullErr;
        for (unsigned i = 0; i < a[2]; ++i) {
            uint32_t spec[2];
            if (mom_process_read(p, a[3] + 8 * i, spec, 8)) return paramErr;
            carbon_bindings[carbon_binding_count++] =
                (struct carbon_binding){a[0], spec[0], spec[1], a[1], a[4]};
        }
        carbon_handler = a[1];
        carbon_handler_refcon = a[4];
        if (a[5]) {
            uint32_t token = bridge_malloc(p, 4);
            mom_process_write(p, a[5], &token, 4);
        }
        return 0;
    case EVT_ADD_TYPES:
    case EVT_REMOVE_TYPES:
        return 0;
    case EVT_IS_CONTEXT:
        return 0;
    case EVT_CALL_NEXT:
        return -9878; /* eventNotHandledErr */
    case EVT_SEND: {
        uint32_t *header = bridge_allocation(p, a[0]);
        if (!header || header[0] != CEVENT_SIZE + 16) return -9878;
        uint32_t *event = header + 4;
        for (size_t i = carbon_binding_count; i; --i) {
            struct carbon_binding *binding = &carbon_bindings[i - 1];
            if (binding->cls != event[0] || binding->kind != event[1] ||
                (binding->target != a[1] && binding->target != carbon_current_window)) continue;
            uint32_t call[] = {binding->handler, a[0], binding->data};
            uint32_t frame = a[0] + CEVENT_SIZE + 4;
            return mom_process_write(p, frame, call, sizeof(call)) ? -9878 : (int64_t)frame;
        }
        if (event[0] == CEVENT_CLASS_APP && event[1] == CEVENT_QUIT_KIND) {
            uint32_t call[] = {stub_base(p) + SHELL_EXIT_OFFSET, 0, 0};
            uint32_t frame = a[0] + CEVENT_SIZE + 4;
            return mom_process_write(p, frame, call, sizeof(call)) ? -9878 : (int64_t)frame;
        }
        return -9878;
    }
    case EVT_QUIT_LOOP:
        carbon_quit_loop = 1;
        return 0;
    case EVT_RUN_LOOP:
        if (carbon_handler && ((license_window && carbon_handler_refcon == license_window) ||
                               (graphics_window && carbon_handler_refcon == graphics_window))) {
            /* Start with the game's default settings until the Graphics nib is supported. */
            uint32_t command = graphics_window ? 'ok  ' : license_command();
            uint32_t call = bridge_malloc(p, 44);
            if (!call) return 0;
            uint32_t frame[11] = {carbon_handler, call + 12, carbon_handler_refcon,
                                  0x636d6473, 1, 0, command};
            return mom_process_write(p, call, frame, sizeof(frame)) ? 0 : call;
        }
        if (!carbon_init_sdl()) return 0;
        carbon_quit_loop = 0;
        while (!carbon_quit_loop) {
            SDL_Event event;
            if (SDL_WaitEventTimeout(&event, 50) && event.type == SDL_QUIT)
                carbon_quit_loop = 1;
        }
        return 0;
    case KEY_TICKCOUNT:
        return carbon_ticks();
    case KEY_MODIFIERS:
        return carbon_modifiers();
    case KEY_BUTTON:
        return (SDL_GetMouseState(NULL, NULL) & SDL_BUTTON_LMASK) != 0;
    case KEY_TRANSLATE:
        for (int i = 1; i < SDL_NUM_SCANCODES; ++i) {
            if (carbon_mac_keycode(i) != (a[1] & 127)) continue;
            SDL_Keycode k = SDL_GetKeyFromScancode(i);
            if ((a[1] & 512) && k >= 'a' && k <= 'z') k -= 32;
            return k > 0 && k < 128 ? k : 0;
        }
        return 0;
    case MOUSE_WARP: {
        float x, y;
        memcpy(&x, &a[0], 4);
        memcpy(&y, &a[1], 4);
        if (!(fabsf(x) < 32768 && fabsf(y) < 32768)) return paramErr;
        mouse_origin[0] = x;
        mouse_origin[1] = y;
        if (!mouse_relative) {
            SDL_Window *win = carbon_window(p, carbon_current_window);
            if (win && !SDL_GetKeyboardFocus()) SDL_RaiseWindow(win);
            mouse_relative = SDL_SetRelativeMouseMode(SDL_TRUE) == 0;
            MRC_LOGD("mom", "Carbon relative mouse=%d focused=%d", mouse_relative,
                     SDL_GetKeyboardFocus() != NULL);
        }
        return noErr;
    }
    case KEY_GET_MOUSE:
    case KEY_GLOBAL_MOUSE: {
        int x = 0, y = 0;
        if (mouse_relative && op == KEY_GLOBAL_MOUSE) {
            SDL_GetRelativeMouseState(&x, &y);
            mouse_origin[0] = (int16_t)(mouse_origin[0] + (int16_t)x);
            mouse_origin[1] = (int16_t)(mouse_origin[1] + (int16_t)y);
            x = mouse_origin[0];
            y = mouse_origin[1];
        } else if (carbon_init_sdl()) {
            SDL_GetMouseState(&x, &y);
            carbon_mouse_point(p, &x, &y);
        }
        if (op == KEY_GLOBAL_MOUSE && carbon_frame && replay_frame != carbon_frame) {
            replay_frame = carbon_frame;
            const char *moves = getenv("MOM_CARBON_MOUSE");
            while (moves && *moves) {
                unsigned start, length;
                int dx, dy, used;
                if (sscanf(moves, "%u:%d:%d:%u%n", &start, &dx, &dy, &length, &used) != 4) break;
                if (carbon_frame >= start && carbon_frame - start < length) {
                    x = (mouse_origin[0] += (int16_t)dx);
                    y = (mouse_origin[1] += (int16_t)dy);
                }
                moves += used;
                if (*moves++ != ',') break;
            }
        }
        int16_t point[2] = {(int16_t)y, (int16_t)x};
        mom_process_write(p, a[0], point, sizeof(point));
        return 0;
    }
    case KEY_GET_KEYS: {
        uint8_t keys[16] = {0};
        if (carbon_init_sdl()) {
            int count = 0;
            const uint8_t *state = SDL_GetKeyboardState(&count);
            for (int i = 0; state && i < count; i++) {
                if (!state[i] && i != replay_scancode &&
                    (i >= SDL_NUM_SCANCODES || !pad_keys[i])) continue;
                uint16_t code = carbon_mac_keycode(i);
                if (code != 0xffff) keys[code >> 3] |= 1 << (code & 7);
                /* Compact keyboards lack the keypad Enter used by Halo's menus. */
                if (i == SDL_SCANCODE_RETURN && app_bundle &&
                    CFBundleGetIdentifier(app_bundle) &&
                    CFEqual(CFBundleGetIdentifier(app_bundle), CFSTR("com.macsoft.halo")))
                    keys[76 >> 3] |= 1 << (76 & 7);
            }
        }
        mom_process_write(p, a[0], keys, sizeof(keys));
        return 0;
    }
    case KEY_DBL_TIME:
        return 30;
    case MENU_COUNT:
        return 0;
    case MENU_ENABLE:
    case MENU_DISABLE:
    case MENU_CHECK:
    case MENU_APPEND:
    case MENU_DELETE:
        return 0;
    case MENU_GET_HANDLE:
        return 0;
    case DLG_CREATE_ALERT: {
        uint32_t token = bridge_malloc(p, 16);
        if (a[4]) mom_process_write(p, a[4], &token, 4);
        return token ? 0 : memFullErr;
    }
    case DLG_RUN_ALERT: {
        uint32_t hit = 1;
        if (a[2]) mom_process_write(p, a[2], &hit, 4);
        return 0;
    }
    case DLG_ALERT_PARAMS: {
        uint8_t zeros[64] = {0};
        if (a[2]) mom_process_write(p, a[2], zeros, sizeof(zeros));
        return 0;
    }
    case DLG_NEW:
        if (a[0] < 10001 || a[0] > 10003 || key_dialog) return 0;
        key_resource = a[0];
        key_dialog = bridge_malloc(p, 20);
        return key_dialog;
    case DLG_STOP: {
        if (getenv("MOM_SDL_CONSOLE")) return 1;
        @autoreleasepool {
            NSData *items = resource_item(resource_file, 'DITL', a[0]);
            NSAlert *alert = [[[NSAlert alloc] init] autorelease];
            alert.messageText = dialog_string(items, 2) ?: @"Halo";
            [alert addButtonWithTitle:dialog_string(items, 1) ?: @"OK"];
            [alert runModal];
            return 1;
        }
    }
    case DLG_MODAL: {
        uint16_t hit = key_dialog ? key_dialog_run() : 1;
        if (a[1]) mom_process_write(p, a[1], &hit, 2);
        return 0;
    }
    case DLG_DISPOSE:
        if (key_dialog && a[0] == key_dialog) {
            bridge_free(p, key_dialog);
            key_dialog = 0;
            memset(key_fields, 0, sizeof(key_fields));
        }
        return 0;
    case DLG_GET_WINDOW:
        return a[0];
    case DLG_ITEM: {
        uint32_t item = 0;
        if (key_dialog && a[0] == key_dialog && a[1] >= 3 && a[1] <= 6)
            item = key_dialog + (a[1] - 2) * 4;
        uint16_t type = item ? 16 : 0;
        if (a[2]) mom_process_write(p, a[2], &type, 2);
        if (a[3]) mom_process_write(p, a[3], &item, 4);
        if (a[4]) carbon_write_rect(p, a[4], 0, 0, 0, 0);
        return 0;
    }
    case DLG_GET_ITEM_TEXT:
    case DLG_SET_ITEM_TEXT: {
        if (!key_dialog || a[0] < key_dialog + 4 || a[0] > key_dialog + 16 ||
            (a[0] - key_dialog) % 4) return paramErr;
        uint8_t *field = key_fields[(a[0] - key_dialog) / 4 - 1];
        if (op == DLG_GET_ITEM_TEXT)
            return mom_process_write(p, a[1], field, field[0] + 1);
        uint8_t length;
        if (mom_process_read(p, a[1], &length, 1) || length > 4 ||
            mom_process_read(p, a[1] + 1, field + 1, length)) return paramErr;
        field[0] = length;
        return 0;
    }
    case AGL_CHOOSE: {
        CGLPixelFormatAttribute attrs[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, 24,
                                           kCGLPFAAlphaSize, 8, kCGLPFADepthSize, 24, 0};
        CGLPixelFormatObj format = NULL;
        GLint count = 0;
        int32_t rc = (int32_t)CGLChoosePixelFormat(attrs, &format, &count);
        if (rc || !format) return 0;
        uint32_t token = sdl_wrap(p, format, HANDLE_FORMAT);
        if (!token) CGLReleasePixelFormat(format);
        return token;
    }
    case AGL_CREATE: {
        SDL_Window *win = carbon_gl_window(p);
        if (!win) return 0;
        SDL_GLContext ctx = SDL_GL_CreateContext(win);
        if (!ctx) return 0;
        uint32_t context = agl_guest_context(p, sdl_wrap(p, ctx, HANDLE_GL));
        size_t slot;
        if (agl_slot(context, &slot)) agl_drawables[slot] = carbon_current_window;
        return context;
    }
    case AGL_DESTROY: {
        size_t slot;
        if (agl_slot(a[0], &slot)) {
            bridge_free(p, agl_contexts[slot]);
            agl_contexts[slot] = 0;
            agl_drawables[slot] = 0;
            carbon_surfaces[slot] = (struct carbon_surface){0};
            SDL_GL_DeleteContext(handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
            if (carbon_current_gl == a[0]) carbon_current_gl = 0;
            return 1;
        }
        return 0;
    }
    case AGL_SET_CURRENT: {
        if (!a[0]) {
            SDL_GL_MakeCurrent(NULL, NULL);
            carbon_default_fbo = 0;
            carbon_current_gl = 0;
            return 1;
        }
        size_t slot;
        if (!agl_slot(a[0], &slot)) return 0;
        SDL_Window *win = carbon_window(p, agl_drawables[slot]);
        if (!win || SDL_GL_MakeCurrent(win, handles[slot].object) != 0) return 0;
        if (carbon_current_gl != a[0]) agl_pass.context = 0;
        carbon_current_gl = a[0];
        carbon_target(p, slot);
        return 1;
    }
    case AGL_GET_CURRENT:
        return carbon_current_gl;
    case AGL_SET_DRAWABLE: {
        size_t slot;
        if (!agl_slot(a[0], &slot)) return 0;
        SDL_Window *win = carbon_window(p, a[1]);
        if (a[1] && !win) return 0;
        if (win && carbon_current_gl == a[0] &&
            SDL_GL_MakeCurrent(win, handles[slot].object) != 0) return 0;
        agl_drawables[slot] = a[1];
        if (win && carbon_current_gl == a[0]) carbon_target(p, slot);
        return 1;
    }
    case AGL_GET_DRAWABLE: {
        size_t slot;
        return agl_slot(a[0], &slot) ? agl_drawables[slot] : 0;
    }
    case AGL_SWAP: {
        sdl_test_pad_frame();
        carbon_pad_update();
        /* Optional frame-indexed SDL scancode replay for guest smoke tests. */
        const char *keys = getenv("MOM_CARBON_KEYS");
        if (keys || getenv("MOM_CARBON_MOUSE")) {
            int next = 0;
            ++carbon_frame;
            while (keys && *keys) {
                unsigned start, code, length;
                int used;
                if (sscanf(keys, "%u:%u:%u%n", &start, &code, &length, &used) != 3) break;
                if (code < SDL_NUM_SCANCODES && carbon_frame >= start && carbon_frame - start < length)
                    next = code;
                keys += used;
                if (*keys != ',') break;
                ++keys;
            }
            if (next != replay_scancode) {
                SDL_Event event = {0};
                event.type = next ? SDL_KEYDOWN : SDL_KEYUP;
                event.key.state = next ? SDL_PRESSED : SDL_RELEASED;
                event.key.keysym.scancode = next ? next : replay_scancode;
                event.key.keysym.sym = SDL_GetKeyFromScancode(event.key.keysym.scancode);
                SDL_PushEvent(&event);
                replay_scancode = next;
            }
        }
        size_t slot;
        if (!agl_slot(a[0], &slot)) return 0;
        SDL_Window *win = carbon_window(p, agl_drawables[slot]);
        if (win) {
            if (!carbon_surfaces[slot].presented) {
                carbon_surfaces[slot].presented = 1;
                const char *full = getenv("MOM_FULLSCREEN");
                if (full && !strcmp(full, "1"))
                    SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);
            }
            carbon_present(win, slot);
            if (carbon_fps > 0 && carbon_fps <= 1000) {
                uint64_t now = SDL_GetPerformanceCounter(), freq = SDL_GetPerformanceFrequency();
                uint64_t next = carbon_surfaces[slot].last_swap + freq / carbon_fps;
                if (next > now) usleep((next - now) * 1000000 / freq);
                carbon_surfaces[slot].last_swap = SDL_GetPerformanceCounter();
            }
            SDL_GL_SwapWindow(win);
        }
        return win != NULL;
    }
    case AGL_SET_INT:
        if (a[1] == 222) {
            int interval;
            if (mom_process_read(p, a[2], &interval, 4)) return 0;
            return SDL_GL_SetSwapInterval(interval) == 0;
        }
        return 1;
    case AGL_GET_INT: {
        uint32_t value = a[1] == 222 ? SDL_GL_GetSwapInterval() : 1;
        return !mom_process_write(p, a[2], &value, 4);
    }
    case AGL_ERROR:
        return 0;
    case AGL_VERSION: {
        uint32_t major = 1, minor = 5;
        if (a[0]) mom_process_write(p, a[0], &major, 4);
        if (a[1]) mom_process_write(p, a[1], &minor, 4);
        return 0;
    }
    case SOUND_NEW: {
        size_t slot = 0;
        while (slot < SDL_arraysize(voices) && voices[slot].token) ++slot;
        if (slot == SDL_arraysize(voices) || !sound_open()) return memFullErr;
        uint32_t channel;
        if (mom_process_read(p, a[0], &channel, 4) || channel) return paramErr;
        channel = bridge_malloc(p, 1060);
        uint8_t *record = bridge_pointer(p, channel, 1060, 1);
        if (!record) return memFullErr;
        memset(record, 0, 1060);
        uint32_t callback = a[3];
        memcpy(record + 8, &callback, 4);
        record[30] = 128;
        if (mom_process_write(p, a[0], &channel, 4)) {
            bridge_free(p, channel);
            return paramErr;
        }
        SDL_LockAudioDevice(sound_device);
        voices[slot] = (sound_voice_t){.token = channel, .callback = callback,
                                       .volume = 0x01000100, .pitch = 65536};
        SDL_UnlockAudioDevice(sound_device);
        return noErr;
    }
    case SOUND_DISPOSE:
    case SOUND_STATUS:
    case SOUND_QUEUE:
    case SOUND_NOW:
        return sound_command(p, op, a);
    case DM_UPP: return a[0];
    case DM_UPP_FREE: return 0;
    case DM_LIST: {
        uint32_t list = bridge_malloc(p, 192), count = SDL_arraysize(video_modes);
        if (!list) return memFullErr;
        MRC_LOGD("mom", "Carbon display modes: %u", count);
        if (mom_process_write(p, a[3], &count, 4) || mom_process_write(p, a[4], &list, 4)) {
            bridge_free(p, list);
            return paramErr;
        }
        return noErr;
    }
    case DM_INDEX: {
        if (!a[3] || a[1] >= SDL_arraysize(video_modes)) return 0;
        uint32_t list = a[0], i = a[1];
        /* DMDisplayModeListEntryRec, VDSwitchInfo, depth block and VPBlock. */
        uint32_t data[48] = {0};
        data[2] = list + 32;
        data[4] = list + 64;
        data[9] = i + 1;
        data[10] = video_modes[i][0];
        data[11] = video_modes[i][1];
        data[12] = 60 << 16;
        data[16] = 1;
        data[17] = list + 80;
        data[21] = list + 112;
        data[36] = 32;
        return mom_process_write(p, list, data, sizeof(data)) ? 0 : list;
    }
    case DM_FREE: bridge_free(p, a[0]); return noErr;
    case MODE_CURRENT:
        return carbon_mode ? carbon_mode : borrowed_object(p, CGDisplayCurrentMode(a[0]));
    case MODE_SET:
        carbon_mode = a[1];
        return noErr;
    case MODE_RATE:
    case MODE_BEST: {
        uint32_t exact = a[4];
        if (op == MODE_RATE && mom_process_read(p, a[5] + 4, &exact, 4)) return 0;
        for (unsigned i = 0; i < SDL_arraysize(video_modes); ++i) {
            if (a[2] != video_modes[i][0] || a[3] != video_modes[i][1]) continue;
            uint8_t match = 1;
            if (exact) mom_process_write(p, exact, &match, 1);
            MRC_LOGD("mom", "Carbon mode %dx%d", video_modes[i][0], video_modes[i][1]);
            return i + 2;
        }
        return 0;
    }
    case SCREEN_DEVICE:
    case SCREEN_FIRST:
        if (!screen_device) {
            screen_device = bridge_malloc(p, 128);
            if (!screen_device) return 0;
            uint32_t record = screen_device + 4;
            mom_process_write(p, screen_device, &record, 4);
            carbon_write_rect(p, record + 34, 0, 0, CGDisplayPixelsHigh(CGMainDisplayID()),
                              CGDisplayPixelsWide(CGMainDisplayID()));
        }
        if (op == SCREEN_FIRST) return screen_device;
        return mom_process_write(p, a[1], &screen_device, 4) ? paramErr : noErr;
    case SCREEN_ID: {
        uint32_t display = CGMainDisplayID();
        /* Classic Display Manager reserves 1 for the invalid display. */
        if (display == 1) display = 2;
        return mom_process_write(p, a[1], &display, 4) ? paramErr : noErr;
    }
    case SCREEN_NEXT:
    case AGL_NEXT_RENDERER:
        return 0;
    case RENDERER_FREE:
        return 1;
    case AGL_QUERY_RENDERER:
        return 1;
    case AGL_DESCRIBE: {
        CGLRendererInfoObj info = NULL;
        GLint count = 0, value = 0;
        if (CGLQueryRendererInfo(CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID()), &info, &count))
            return 0;
        int ok = count && !CGLDescribeRenderer(info, 0, (CGLRendererProperty)a[1], &value);
        CGLDestroyRendererInfo(info);
        MRC_LOGD("mom", "aglDescribeRenderer(%u) = %#x", (unsigned)a[1], value);
        return ok && !mom_process_write(p, a[2], &value, 4);
    }
    case AGL_SET_FULLSCREEN: {
        SDL_Window *win = carbon_gl_window(p);
        if (win) SDL_SetWindowFullscreen(win, a[1] ? SDL_WINDOW_FULLSCREEN : 0);
        return 0;
    }
    case AGL_GET_VSCREEN: {
        uint32_t value = 0;
        if (a[0]) mom_process_write(p, a[0], &value, 4);
        return 0;
    }
    case AGL_CREATE_PBUFFER:
        return bridge_malloc(p, 16);
    case AGL_SET_PBUFFER:
    case AGL_TEX_IMAGE:
    case AGL_UPDATE:
        return 0;
    case AGL_DESTROY_PBUFFER:
        bridge_free(p, a[0]);
        return 0;
    case CARBON_CF_RETAIN: {
        size_t slot;
        if (find_handle(p, a[0], &slot) && handles[slot].kind == HANDLE_CF &&
            cf_extra_refs[slot] < UINT32_MAX)
            ++cf_extra_refs[slot];
        return a[0];
    }
    case CF_BOOLEAN_GET: {
        if (guest_object(p, a[0]) == kCFBooleanTrue) return 1;
        uint64_t base = stub_base(p);
        for (size_t i = 0; i < GLOBAL_COUNT; i++)
            if (host_constant(i) == kCFBooleanTrue)
                return a[0] == base + GLOBAL_OFFSET + 4 * i;
        return 0;
    }
    case CF_SHOW_X:
        return 0;
    case CF_STRING_BYTES: {
        uint32_t tail[4];
        if (mom_process_read(p, a[5], tail, sizeof(tail)) || tail[2] > INT32_MAX) return 0;
        UInt8 *buffer = tail[1] ? bridge_pointer(p, tail[1], tail[2], 1) : NULL;
        if (tail[1] && tail[2] && !buffer) return 0;
        CFStringRef text = copy_file_string(p, a[0]);
        if (!text) return 0;
        CFIndex used = 0, count = 0;
        if (a[1] + a[2] <= (uint64_t)CFStringGetLength(text))
            count = CFStringGetBytes(text, CFRangeMake(a[1], a[2]), a[3], a[4], tail[0],
                                     buffer, tail[2], &used);
        CFRelease(text);
        uint32_t bytes = used;
        if (tail[3] && mom_process_write(p, tail[3], &bytes, 4)) return 0;
        return count;
    }
    case CF_STRING_CHARS: {
        CFStringRef text = (CFStringRef)guest_object(p, a[0]);
        if (!text || CFGetTypeID(text) != CFStringGetTypeID()) return paramErr;
        if (a[1] + a[2] > (uint64_t)CFStringGetLength(text)) return paramErr;
        if (!a[2]) return 0;
        UniChar *buffer = bridge_pointer(p, a[3], sizeof(UniChar) * a[2], 1);
        if (!buffer) return paramErr;
        CFStringGetCharacters(text, CFRangeMake(a[1], a[2]), buffer);
        return 0;
    }
    case CF_STRING_CHAR_AT: {
        CFStringRef text = (CFStringRef)guest_object(p, a[0]);
        if (!text || CFGetTypeID(text) != CFStringGetTypeID()) return 0;
        return CFStringGetCharacterAtIndex(text, a[1]);
    }
    case CF_STRING_CREATE_CHARS: {
        const UniChar *chars = bridge_pointer(p, a[1], a[2] * 2, 0);
        if (!chars) return 0;
        CFStringRef text = CFStringCreateWithCharacters(NULL, chars, a[2]);
        return wrap_object(p, text, 0);
    }
    case CF_STRING_LOWER: {
        CFStringRef text = (CFStringRef)guest_object(p, a[0]);
        if (!text || CFGetTypeID(text) != CFStringGetTypeID()) return a[0];
        CFMutableStringRef lower = CFStringCreateMutableCopy(NULL, 0, text);
        CFStringLowercase(lower, NULL);
        uint32_t token = wrap_object(p, lower, 0);
        size_t slot;
        if (find_handle(p, a[0], &slot) && handles[slot].kind == HANDLE_CF) {
            CFRelease(handles[slot].object);
            handles[slot] = (bridge_handle_t){0};
        }
        return token;
    }
    case CF_DATA_TYPEID_X:
        return (int64_t)CFDataGetTypeID();
    case CF_DATA_BYTES: {
        CFDataRef data = (CFDataRef)guest_object(p, a[0]);
        uint8_t *buffer = bridge_pointer(p, a[3], a[2], 1);
        if (!data || CFGetTypeID(data) != CFDataGetTypeID() || !buffer) return paramErr;
        CFDataGetBytes(data, CFRangeMake((CFIndex)a[1], (CFIndex)a[2]), buffer);
        return 0;
    }
    case RES_OPEN: {
        FSRef ref;
        if (mom_process_read(p, a[0], &ref, sizeof(ref))) return -1;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        CFURLRef url = CFURLCreateFromFSRef(NULL, &ref);
#pragma clang diagnostic pop
        if (!url) return -1;
        @autoreleasepool {
            NSData *fork = resource_fork([(NSURL *)url path]);
            CFRelease(url);
            if (!fork.length) return -1;
            [resource_file release];
            resource_file = [fork retain];
            MRC_LOGD("mom", "Resource fork: %zu bytes", (size_t)fork.length);
            return 100;
        }
    }
    case RES_CLOSE:
        if ((uint16_t)a[0] != 100) return rfNumErr;
        [resource_file release];
        resource_file = nil;
        return noErr;
    case TEXT_CONTROL: {
        uint32_t out;
        if (!license_window || a[0] != license_window ||
            mom_process_read(p, a[5] + 8, &out, 4)) return paramErr;
        NSData *text = resource_item(resource_file, 0x54455854, a[2]);
        MRC_LOGD("mom", "TEXT resource %d: %zu bytes", (int)a[2], (size_t)text.length);
        if (!text.length) return resNotFound;
        [license_text release];
        license_text = [[NSString alloc] initWithData:text encoding:NSMacOSRomanStringEncoding];
        return mom_process_write(p, out, &license_window, 4) ? paramErr : noErr;
    }
    case CF_PREFS_COPY:
    case CF_PREFS_SET:
    case CF_PREFS_SYNC: {
        CFStringRef identifier = app_bundle ? CFBundleGetIdentifier(app_bundle) : NULL;
        if (!identifier) return 0;
        CFStringRef domain = CFStringCreateWithFormat(NULL, NULL, CFSTR("org.mom.guest.%@"), identifier);
        CFStringRef key = guest_string(p, a[0]);
        uint32_t result = 0;
        if (op == CF_PREFS_SYNC) result = CFPreferencesAppSynchronize(domain);
        else if (key && op == CF_PREFS_COPY)
            result = wrap_object(p, CFPreferencesCopyAppValue(key, domain), 0);
        else if (key) {
            CFTypeRef data = guest_object(p, a[1]);
            if (!a[1] || (data && CFPropertyListIsValid(data, kCFPropertyListBinaryFormat_v1_0)))
                CFPreferencesSetAppValue(key, data, domain);
        }
        CFRelease(domain);
        return result;
    }
    case C_BCOPY_X: {
        const void *src = bridge_pointer(p, a[0], a[2], 0);
        void *dst = bridge_pointer(p, a[1], a[2], 1);
        if (!src || !dst) return paramErr;
        memmove(dst, src, a[2]);
        return 0;
    }
    case PSTRING_COMPARE: {
        uint8_t left, right;
        if (mom_process_read(p, a[0], &left, 1) || mom_process_read(p, a[1], &right, 1))
            return paramErr;
        if (left != right) return 1;
        if (!left) return 0;
        const void *first = bridge_pointer(p, a[0] + 1, left, 0);
        const void *second = bridge_pointer(p, a[1] + 1, right, 0);
        return !first || !second || memcmp(first, second, left) != 0;
    }
    case C_PSTRCPY: {
        uint8_t length = 0;
        if (mom_process_read(p, a[1], &length, 1) != MRC_OK) return paramErr;
        char *dst = bridge_pointer(p, a[0], length + 1, 1);
        if (!dst) return paramErr;
        if (!length) { *dst = 0; return 0; }
        const char *src = bridge_pointer(p, a[1] + 1, length, 0);
        if (!src) return paramErr;
        memmove(dst, src, length);
        dst[length] = 0;
        return 0;
    }
    case C_CSTRCPY: {
        char *src = guest_string_copy(p, a[1], NULL);
        size_t length = src ? strnlen(src, 255) : 0;
        uint8_t *dst = bridge_pointer(p, a[0], length + 1, 1);
        if (!dst || !src) {
            free(src);
            return paramErr;
        }
        dst[0] = (uint8_t)length;
        memcpy(dst + 1, src, length);
        free(src);
        return 0;
    }
    case C_MEMCHR_X: {
        const void *buffer = bridge_pointer(p, a[0], a[2], 0);
        const void *found = buffer ? memchr(buffer, (int)(uint8_t)a[1], a[2]) : NULL;
        return found ? (int64_t)a[0] + (const uint8_t *)found - (const uint8_t *)buffer : 0;
    }
    case C_TOUPPER_PLAIN:
        return toupper((int)a[0]);
    case C_ABORT_X:
        abort();
        return 0;
    case STUB_FALLBACK_OP:
        /* Deterministic noErr/NULL for unmodeled symbols. */
        return 0;
    case QD_DATE_SECONDS:
    case QD_SECONDS_DATE:
    case QD_GET_TIME: {
        time_t now = time(NULL);
        struct tm local;
        localtime_r(&now, &local);
        if (op == QD_DATE_SECONDS) {
            uint32_t seconds = now + local.tm_gmtoff + 2082844800LL;
            return mom_process_write(p, a[0], &seconds, 4) ? paramErr : noErr;
        }
        if (op == QD_SECONDS_DATE) {
            now = (uint32_t)a[0] - 2082844800LL;
            gmtime_r(&now, &local);
        }
        uint16_t fields[7] = {(uint16_t)(local.tm_year + 1900),
                              (uint16_t)(local.tm_mon + 1), (uint16_t)local.tm_mday,
                              (uint16_t)local.tm_hour, (uint16_t)local.tm_min,
                              (uint16_t)local.tm_sec, (uint16_t)(local.tm_wday + 1)};
        mom_process_write(p, a[op == QD_SECONDS_DATE], fields, sizeof(fields));
        return 0;
    }
    /* DYLD_FUNC_LOOKUP/MOD_NEXT are handled in framework_dispatch before
     * the Carbon range, so they also work without SDL2. */
    default:
        return -ENOSYS;
    }
}

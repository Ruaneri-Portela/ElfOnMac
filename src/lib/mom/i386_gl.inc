/* Typed i386 OpenGL entry points. Guest pointers are window offsets.
 * A bound GL buffer instead takes byte offsets, including offset zero. */
static int gl_tex_trace(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("MOM_GL_TRACE_TEX") != NULL;
    return enabled;
}

static void gl_trace_binding(GLenum target, GLuint expected) {
    GLenum binding;
    switch (target) {
    case GL_TEXTURE_1D: binding = GL_TEXTURE_BINDING_1D; break;
    case GL_TEXTURE_2D: binding = GL_TEXTURE_BINDING_2D; break;
    case GL_TEXTURE_3D: binding = GL_TEXTURE_BINDING_3D; break;
    case GL_TEXTURE_RECTANGLE_ARB: binding = GL_TEXTURE_BINDING_RECTANGLE_ARB; break;
    case GL_TEXTURE_CUBE_MAP: binding = GL_TEXTURE_BINDING_CUBE_MAP; break;
    default: return;
    }
    GLint current = 0;
    glGetIntegerv(binding, &current);
    if ((GLuint)current != expected)
        MRC_LOGD("mom", "BindTexture mismatch target=%x req=%u cur=%d", target, expected, current);
}

/* Log enabled texture units whose level-0 image has no internal format
 * (incomplete textures render as the driver's zero texture). */
static void gl_check_textures(void) {
    GLint active = GL_TEXTURE0, units = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units);
    for (GLint unit = 0; unit < units; ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        if (!glIsEnabled(GL_TEXTURE_2D)) continue;
        GLint binding = 0, format = 0, compressed = 0, w = 0, h = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED, &compressed);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
        if (binding && (!format || !w || !h)) {
            GLint rect = 0, program = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &rect);
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            MRC_LOGD("mom", "texture state rect=%d enabled=%d program=%d",
                     rect, glIsEnabled(GL_TEXTURE_RECTANGLE_ARB), program);
            MRC_LOGD("mom", "incomplete tex unit=%d id=%d fmt=%x %dx%d compressed=%d err=%x",
                     (int)unit, (int)binding, (unsigned)format, (int)w, (int)h,
                     (int)compressed, glGetError());
        }
    }
    glActiveTexture(active);
}
/* Halo creates a post-processing FBO between selecting the source texture
 * and sampling it. Its attachment setup unbinds the source on unit zero. */
static struct {
    uint32_t context;
    GLuint fbo, destination;
    GLint source;
    GLenum target, binding;
} agl_pass;

static void gl_guest_bind_framebuffer(GLenum target, GLuint name) {
    if (carbon_current_gl && target == GL_FRAMEBUFFER_EXT && name && !glIsFramebufferEXT(name)) {
        agl_pass.context = carbon_current_gl;
        agl_pass.fbo = name;
        agl_pass.destination = 0;
    }
    glBindFramebufferEXT(target, name ? name : carbon_default_fbo);
}

static void gl_guest_bind_texture(GLenum target, GLuint name) {
    if (agl_pass.context && name && (target == GL_TEXTURE_RECTANGLE_ARB || target == GL_TEXTURE_2D)) {
        GLint unit, fbo;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &fbo);
        if (unit == GL_TEXTURE0 && (GLuint)fbo == agl_pass.fbo && !glIsTexture(name)) {
            agl_pass.target = target;
            agl_pass.binding = target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D
                                                       : GL_TEXTURE_BINDING_RECTANGLE_ARB;
            glGetIntegerv(agl_pass.binding, &agl_pass.source);
            agl_pass.destination = name;
        }
    }
    glBindTexture(target, name);
    if (gl_tex_trace()) gl_trace_binding(target, name);
}

static GLenum gl_restore_pass_source(void) {
    uint32_t context = agl_pass.context;
    agl_pass.context = 0;
    if (context != carbon_current_gl || !agl_pass.destination || !agl_pass.source ||
        !glIsEnabled(GL_FRAGMENT_PROGRAM_ARB))
        return 0;
    GLint unit, fbo, bound, attachment, program;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &fbo);
    if (program || (GLuint)fbo != agl_pass.fbo || !glIsTexture(agl_pass.source)) return 0;
    glGetFramebufferAttachmentParameterivEXT(GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT, &attachment);
    if (attachment != GL_TEXTURE) return 0;
    glGetFramebufferAttachmentParameterivEXT(GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT, &attachment);
    if ((GLuint)attachment != agl_pass.destination || attachment == agl_pass.source) return 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    if (unit != GL_TEXTURE0) glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(agl_pass.binding, &bound);
    if (!bound) glBindTexture(agl_pass.target, agl_pass.source);
    if (unit != GL_TEXTURE0) glActiveTexture(unit);
    if (bound) return 0;
    if (gl_tex_trace())
        MRC_LOGD("mom", "AGL first pass target=%x source=%d destination=%d", agl_pass.target,
                 agl_pass.source, attachment);
    return agl_pass.binding;
}

/* Legacy fixed-function texturing treats an incomplete unit as disabled. */
static GLenum gl_begin_array_draw(void) {
    GLenum restore = agl_pass.context ? gl_restore_pass_source() : 0;
    if (carbon_current_gl && !glIsEnabled(GL_FRAGMENT_PROGRAM_ARB)) {
        GLint program = 0, active = GL_TEXTURE0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        if (!program) {
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
            if (active != GL_TEXTURE0) glActiveTexture(GL_TEXTURE0);
            GLenum target = glIsEnabled(GL_TEXTURE_RECTANGLE_ARB) ? GL_TEXTURE_RECTANGLE_ARB
                                                                 : GL_TEXTURE_2D;
            if (glIsEnabled(target)) {
                GLint level = 0, width = 0;
                if (target == GL_TEXTURE_2D)
                    glGetTexParameteriv(target, GL_TEXTURE_BASE_LEVEL, &level);
                glGetTexLevelParameteriv(target, level, GL_TEXTURE_WIDTH, &width);
                if (!width) {
                    glDisable(target);
                    restore = target;
                    if (gl_tex_trace()) MRC_LOGD("mom", "AGL untextured draw: empty target=%x", target);
                }
            }
            if (active != GL_TEXTURE0) glActiveTexture(active);
        }
    }
    if (gl_tex_trace()) gl_check_textures();
    return restore;
}

static void gl_end_array_draw(GLenum restore) {
    if (!restore) return;
    GLint active = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    if (active != GL_TEXTURE0) glActiveTexture(GL_TEXTURE0);
    if (restore == GL_TEXTURE_BINDING_RECTANGLE_ARB || restore == GL_TEXTURE_BINDING_2D)
        glBindTexture(restore == GL_TEXTURE_BINDING_2D ? GL_TEXTURE_2D : GL_TEXTURE_RECTANGLE_ARB, 0);
    else
        glEnable(restore);
    if (active != GL_TEXTURE0) glActiveTexture(active);
}

static double gl_double(const uint32_t *words) {
    double value;
    memcpy(&value, words, 8);
    return value;
}

static int gl_array_span(mom_process_t *process, const void *ptr, GLint components,
                         GLint type, GLint stride, uint32_t last) {
    if (components < 1 || components > 4 || stride < 0) return 0;
    size_t scalar = type == GL_BYTE || type == GL_UNSIGNED_BYTE ? 1 :
                    type == GL_SHORT || type == GL_UNSIGNED_SHORT ? 2 :
                    type == GL_DOUBLE ? 8 : 4;
    size_t width = scalar * components;
    uint64_t address = (uintptr_t)ptr - mom_process_window_base(process);
    size_t size = (stride ? (size_t)stride : width) * last + width;
    return address <= UINT32_MAX && bridge_pointer(process, address, size, 0) == ptr;
}

/* Client arrays remain live across calls. Validate the actual GL state at
 * draw time, including state restored by glPopClientAttrib. */
static int gl_arrays_valid(mom_process_t *process, uint32_t last) {
    GLint buffer, components, type, stride, enabled, limit = 0;
    void *ptr = NULL;
    if (glIsEnabled(GL_NORMAL_ARRAY)) {
        glGetIntegerv(GL_NORMAL_ARRAY_BUFFER_BINDING, &buffer);
        if (!buffer) {
            glGetPointerv(GL_NORMAL_ARRAY_POINTER, &ptr);
            glGetIntegerv(GL_NORMAL_ARRAY_TYPE, &type);
            glGetIntegerv(GL_NORMAL_ARRAY_STRIDE, &stride);
            if (!gl_array_span(process, ptr, 3, type, stride, last)) return 0;
        }
    }
    if (glIsEnabled(GL_COLOR_ARRAY)) {
        glGetIntegerv(GL_COLOR_ARRAY_BUFFER_BINDING, &buffer);
        if (!buffer) {
            glGetPointerv(GL_COLOR_ARRAY_POINTER, &ptr);
            glGetIntegerv(GL_COLOR_ARRAY_SIZE, &components);
            glGetIntegerv(GL_COLOR_ARRAY_TYPE, &type);
            glGetIntegerv(GL_COLOR_ARRAY_STRIDE, &stride);
            if (!gl_array_span(process, ptr, components, type, stride, last)) return 0;
        }
    }
    if (glIsEnabled(GL_VERTEX_ARRAY)) {
        glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING, &buffer);
        if (!buffer) {
            glGetPointerv(GL_VERTEX_ARRAY_POINTER, &ptr);
            glGetIntegerv(GL_VERTEX_ARRAY_SIZE, &components);
            glGetIntegerv(GL_VERTEX_ARRAY_TYPE, &type);
            glGetIntegerv(GL_VERTEX_ARRAY_STRIDE, &stride);
            if (!gl_array_span(process, ptr, components, type, stride, last)) return 0;
        }
    }
    GLint active = GL_TEXTURE0;
    glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_MAX_TEXTURE_COORDS, &limit);
    for (int i = 0; i < limit; ++i) {
        glClientActiveTexture(GL_TEXTURE0 + i);
        if (!glIsEnabled(GL_TEXTURE_COORD_ARRAY)) continue;
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, &buffer);
        if (buffer) continue;
        glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER, &ptr);
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_SIZE, &components);
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_TYPE, &type);
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_STRIDE, &stride);
        if (!gl_array_span(process, ptr, components, type, stride, last)) {
            glClientActiveTexture(active);
            return 0;
        }
    }
    glClientActiveTexture(active);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &limit);
    for (int i = 0; i < limit; ++i) {
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
        if (!enabled) continue;
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
        if (buffer) continue;
        glGetVertexAttribPointerv(i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &components);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        if (!gl_array_span(process, ptr, components, type, stride, last)) return 0;
    }
    return 1;
}

static void gl_draw_range(mom_process_t *process, const uint32_t *w) {
    GLint buffer = 0;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &buffer);
    size_t stride = w[4] == GL_UNSIGNED_BYTE ? 1 : w[4] == GL_UNSIGNED_SHORT ? 2 :
                    w[4] == GL_UNSIGNED_INT ? 4 : 0;
    if (!stride || !w[3] || w[3] > INT_MAX || w[1] > w[2]) return;
    void *indices = (void *)(uintptr_t)w[5];
    if (!buffer) {
        indices = bridge_pointer(process, w[5], stride * w[3], 0);
        if (!indices) return;
        for (unsigned i = 0; i < w[3]; i++) {
            uint32_t index = 0;
            memcpy(&index, (uint8_t *)indices + i * stride, stride);
            if (index < w[1] || index > w[2]) return;
        }
    }
    if (gl_arrays_valid(process, w[2])) {
        GLenum restore = gl_begin_array_draw();
        glDrawRangeElements(w[0], w[1], w[2], w[3], w[4], indices);
        gl_end_array_draw(restore);
    }
}

static void *gl_pixels(mom_process_t *process, uint32_t address, uint32_t width,
                       uint32_t height, uint32_t depth, GLenum format, GLenum type,
                       int write) {
    GLint buffer = 0;
    glGetIntegerv(write ? GL_PIXEL_PACK_BUFFER_BINDING : GL_PIXEL_UNPACK_BUFFER_BINDING,
                  &buffer);
    if (buffer) return (void *)(uintptr_t)address;
    if (!address || !width || !height || !depth || width > 32768 ||
        height > 32768 || depth > 32768) return NULL;
    GLint align = 0, row = 0, image = 0, x = 0, y = 0, z = 0;
    glGetIntegerv(write ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(write ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, &row);
    glGetIntegerv(write ? GL_PACK_IMAGE_HEIGHT : GL_UNPACK_IMAGE_HEIGHT, &image);
    glGetIntegerv(write ? GL_PACK_SKIP_PIXELS : GL_UNPACK_SKIP_PIXELS, &x);
    glGetIntegerv(write ? GL_PACK_SKIP_ROWS : GL_UNPACK_SKIP_ROWS, &y);
    glGetIntegerv(write ? GL_PACK_SKIP_IMAGES : GL_UNPACK_SKIP_IMAGES, &z);
    if (align <= 0 || row > 32768 || image > 32768 || x > 32768 || y > 32768 ||
        z > 32768) return NULL;
    size_t channels = format == GL_RGB || format == GL_BGR ? 3 : 4;
    size_t pixel = channels * 4;
    if (type == GL_UNSIGNED_BYTE || type == GL_BYTE) pixel = channels;
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV || type == GL_UNSIGNED_INT_8_8_8_8)
        pixel = 4;
    size_t stride = ((row ? (unsigned)row : width) * pixel + align - 1) & ~(size_t)(align - 1);
    size_t rows = (size_t)(z + depth - 1) * (image ? (unsigned)image : height) +
                  y + height - 1;
    return bridge_pointer(process, address, rows * stride + (width + x) * pixel, write);
}

static void gl_read_texture(mom_process_t *process, const uint32_t *w) {
    GLint width = 0, height = 0, depth = 1;
    glGetTexLevelParameteriv(w[0], w[1], GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(w[0], w[1], GL_TEXTURE_HEIGHT, &height);
    if (w[0] == GL_TEXTURE_3D)
        glGetTexLevelParameteriv(w[0], w[1], GL_TEXTURE_DEPTH, &depth);
    void *dst = gl_pixels(process, w[4], width, height, depth, w[2], w[3], 1);
    if (dst) glGetTexImage(w[0], w[1], w[2], w[3], dst);
}

static void gl_read_compressed(mom_process_t *process, GLenum target, GLint level,
                                uint32_t address) {
    GLint size = 0;
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, &size);
    void *dst = size > 0 ? bridge_pointer(process, address, size, 1) : NULL;
    if (dst) glGetCompressedTexImage(target, level, dst);
}

static void gl_guest_shader(mom_process_t *process, GLuint shader, uint32_t count,
                            uint32_t strings, uint32_t lengths) {
    if (!count || count > 256) return;
    char *source[256] = {0};
    GLint sizes[256];
    if (lengths && mom_process_read(process, lengths, sizes, count * 4) != MRC_OK)
        return;
    for (unsigned i = 0; i < count; i++) {
        uint32_t address;
        if (mom_process_read(process, strings + 4ULL * i, &address, 4) != MRC_OK)
            goto done;
        if (lengths && sizes[i] >= 0) {
            if (sizes[i] > STRING_LIMIT) goto done;
            source[i] = calloc(1, sizes[i] + 1);
            if (!source[i] || (sizes[i] && mom_process_read(process, address, source[i],
                                                             sizes[i]) != MRC_OK))
                goto done;
        } else {
            source[i] = guest_string_copy(process, address, NULL);
            if (!source[i]) goto done;
        }
    }
    glShaderSource(shader, count, (const GLchar **)source, lengths ? sizes : NULL);
done:
    for (unsigned i = 0; i < count; i++) free(source[i]);
}

/* Staging buffers avoid returning a 64-bit driver address to i386. */
static struct {
    uint32_t address, capacity;
    GLenum access;
    GLint size;
} gl_maps[2];

static uint32_t gl_guest_map(mom_process_t *process, GLenum target, GLenum access) {
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) return 0;
    unsigned i = target == GL_ELEMENT_ARRAY_BUFFER;
    GLint size = 0;
    glGetBufferParameteriv(target, GL_BUFFER_SIZE, &size);
    if (size <= 0 || gl_maps[i].size) return 0;
    if ((uint32_t)size > gl_maps[i].capacity) {
        uint32_t address = bridge_malloc(process, size);
        if (!address) return 0;
        gl_maps[i].address = address;
        gl_maps[i].capacity = size;
    }
    void *ptr = bridge_pointer(process, gl_maps[i].address, size, 1);
    if (!ptr) return 0;
    if (access != GL_WRITE_ONLY) glGetBufferSubData(target, 0, size, ptr);
    gl_maps[i].size = size;
    gl_maps[i].access = access;
    return gl_maps[i].address;
}

static int gl_guest_unmap(mom_process_t *process, GLenum target) {
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) return 0;
    unsigned i = target == GL_ELEMENT_ARRAY_BUFFER;
    GLint size = gl_maps[i].size;
    if (!size) return 0;
    void *ptr = bridge_pointer(process, gl_maps[i].address, size, 0);
    if (!ptr) return 0;
    if (gl_maps[i].access != GL_READ_ONLY) glBufferSubData(target, 0, size, ptr);
    gl_maps[i].size = 0;
    return 1;
}

static void gl_guest_flush(mom_process_t *process, GLenum target, uint32_t offset,
                           uint32_t length) {
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) return;
    unsigned i = target == GL_ELEMENT_ARRAY_BUFFER;
    if ((uint64_t)offset + length > gl_maps[i].size || gl_maps[i].access == GL_READ_ONLY)
        return;
    void *ptr = bridge_pointer(process, gl_maps[i].address + offset, length, 0);
    if (ptr) glBufferSubData(target, offset, length, ptr);
}

static void gl_guest_texture_pointer(mom_process_t *process, GLenum target,
                                     GLenum name, uint32_t out) {
    void *ptr = NULL;
    glGetTexParameterPointervAPPLE(target, name, &ptr);
    uint64_t address = (uintptr_t)ptr - mom_process_window_base(process);
    uint32_t guest = address <= UINT32_MAX && bridge_pointer(process, address, 1, 0)
                         ? (uint32_t)address : 0;
    mom_process_write(process, out, &guest, 4);
}

static int64_t gl_dispatch(mom_process_t *process, uint64_t op, uint64_t stack) {
    uint32_t w[12] = {0};
    int64_t result = 0;
#define A w[0]
#define B w[1]
#define C w[2]
#define D w[3]
#define F(i) ((GLfloat)cgfloat_from_word(w[i]))
#define RANGE(address, size, write) ({ \
    void *ptr = bridge_pointer(process, address, size, write); \
    if (!ptr) return 0; \
    ptr; \
})
#define INPUT(address, size) RANGE(address, size, 0)
#define OUTPUT(address, size) RANGE(address, size, 1)
#define WITH_STRING(address, expr) do { \
    char *text = guest_string_copy(process, address, NULL); \
    if (!text) return 0; \
    expr; \
    free(text); \
} while (0)
#define gl_vertex_offset(address) ({ \
    GLint buffer = 0; \
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer); \
    buffer ? (void *)(uintptr_t)(address) : INPUT(address, 1); \
})
#define GL_CALL(name, words, ...) \
    case HOST_##name: { \
        _Static_assert(words <= 12, "GL argument overflow"); \
        if (words && mom_process_read(process, stack, w, 4 * words) != MRC_OK) return 0; \
        __VA_ARGS__; \
        return result; \
    }
    switch (op) {
#include "i386_gl.def"
    default: return 0;
    }
#undef GL_CALL
#undef gl_vertex_offset
#undef WITH_STRING
#undef OUTPUT
#undef INPUT
#undef RANGE
#undef F
#undef D
#undef C
#undef B
#undef A
}

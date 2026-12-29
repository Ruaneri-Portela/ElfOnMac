/* Source i386 IVGuiFontImpl. Only guest addresses cross the virtual calls. */
typedef struct {
    CTFontRef face;
    uint32_t object, height, weight, flags;
    int ascent;
    bool osx;
    char name[128];
} source_font_t;

static source_font_t source_fonts[512];
static unsigned source_font_count, source_glyphs;

static void source_fonts_reset(void) {
    for (unsigned i = 0; i < source_font_count; ++i) CFRelease(source_fonts[i].face);
    source_font_count = source_glyphs = 0;
}

/* The Steam games share a scheme, but only HL2 Complete ships GorDIN. */
static CTFontRef source_gordin(unsigned weight, unsigned height) {
    const char *style = weight >= 800 ? "black" : weight >= 700 ? "bold" :
                        weight >= 600 ? "semibold" : weight <= 300 ? "light" : "regular";
    const char *roots[] = {"hl2_complete", "../Half-Life 2/hl2_complete"};
    for (unsigned i = 0; i < 2; ++i) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/resource/gordin-%s.ttf", roots[i], style);
        if (access(path, R_OK)) continue;
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(
            NULL, (const UInt8 *)path, strlen(path), false);
        if (!url) continue;
        CFArrayRef fonts = CTFontManagerCreateFontDescriptorsFromURL(url);
        CFRelease(url);
        if (!fonts) continue;
        CTFontRef face = CFArrayGetCount(fonts) ?
            CTFontCreateWithFontDescriptor(CFArrayGetValueAtIndex(fonts, 0), height, NULL) : NULL;
        CFRelease(fonts);
        if (face) {
            MRC_LOGD("mom", "CoreText loaded %s", path);
            return face;
        }
    }
    return NULL;
}

static uint32_t source_font_create(mom_process_t *p, const uint32_t a[7], bool osx) {
    char *name = guest_string_copy(p, a[1], NULL);
    if (!name || strlen(name) >= sizeof(source_fonts[0].name)) {
        free(name);
        return 0;
    }
    unsigned height = MIN(MAX(a[2], 4u), 256u);
    for (unsigned i = 0; i < source_font_count; i++) {
        source_font_t *f = &source_fonts[i];
        if (osx == f->osx && height == f->height && a[3] == f->weight && a[6] == f->flags &&
            !strcasecmp(name, f->name)) {
            free(name);
            return f->object;
        }
    }
    if (source_font_count == sizeof(source_fonts) / sizeof(source_fonts[0])) {
        free(name);
        return 0;
    }
    source_font_t *f = &source_fonts[source_font_count];
    strlcpy(f->name, name, sizeof(f->name));
    free(name);
    f->height = height;
    f->osx = osx;
    f->weight = a[3];
    f->flags = a[6];
    CTFontRef face = steam_library && !strcasecmp(f->name, "GorDIN") ?
                         source_gordin(f->weight, height) : NULL;
    bool weighted = face != NULL;
    if (!face) {
        CFStringRef family = CFStringCreateWithCString(NULL, f->name, kCFStringEncodingUTF8);
        face = CTFontCreateWithName(family ?: CFSTR("Helvetica"), height, NULL);
        if (family) CFRelease(family);
    }
    if (!face) return 0;
    CGFloat scale = height / (CTFontGetAscent(face) + CTFontGetDescent(face));
    CTFontSymbolicTraits traits = (!weighted && f->weight >= 600 ? kCTFontBoldTrait : 0) |
                                 (f->flags & 1 ? kCTFontItalicTrait : 0);
    f->face = traits ? CTFontCreateCopyWithSymbolicTraits(face, height * scale, NULL,
                                                          traits, traits) : NULL;
    if (!f->face) f->face = CTFontCreateCopyWithAttributes(face, height * scale, NULL, NULL);
    CFRelease(face);
    if (!f->face) return 0;
    f->ascent = (int)ceil(CTFontGetAscent(f->face));
    static const unsigned methods[] = {
        FONT_NOP, FONT_NOP, FONT_VALID, FONT_DRAW, FONT_NOP, FONT_VALID, FONT_ABC,
        FONT_NOP, FONT_HEIGHT, FONT_HEIGHT, FONT_ASCENT, FONT_MAX, FONT_FLAGS,
        FONT_UNDERLINE, FONT_NAME, FONT_NAME, FONT_WEIGHT, FONT_KERN, FONT_VALID,
    };
    static const unsigned osx_methods[] = {
        FONT_VALID, FONT_DRAW, FONT_VALID, FONT_VALID, OSX_FONT_ABC, FONT_HEIGHT,
        FONT_HEIGHT, FONT_ASCENT, FONT_MAX, FONT_FLAGS, FONT_UNDERLINE, FONT_WEIGHT,
    };
    struct {
        uint32_t vptr;
        char name[128];
        uint32_t methods[sizeof(methods) / sizeof(methods[0])];
    } obj = {0};
    f->object = bridge_malloc(p, sizeof(obj));
    obj.vptr = f->object + offsetof(typeof(obj), methods);
    strlcpy(obj.name, f->name, sizeof(obj.name));
    const unsigned *table = osx ? osx_methods : methods;
    size_t count = (osx ? sizeof(osx_methods) : sizeof(methods)) / sizeof(*table);
    for (unsigned i = 0; i < count; i++)
        obj.methods[i] = stub_base(p) + thunk_offsets[table[i]];
    if (!f->object || mom_process_write(p, f->object, &obj, sizeof(obj)) != MRC_OK) {
        CFRelease(f->face);
        return 0;
    }
    source_font_count++;
    MRC_LOGD("mom", "CoreText font %s height=%u weight=%u", f->name, height, f->weight);
    return f->object;
}

static int64_t source_font_call(mom_process_t *p, unsigned op, const uint64_t args[8]) {
    uint32_t a[7] = {0};
    if (op == FONT_CREATE || op == OSX_FONT_CREATE || op == FONT_KERN) {
        if (mom_process_read(p, args[0], a, sizeof(a)) != MRC_OK) return 0;
    } else {
        for (unsigned i = 0; i < calls[op].words; i++) a[i] = args[i];
    }
    if (op == FONT_CREATE || op == OSX_FONT_CREATE)
        return source_font_create(p, a, op == OSX_FONT_CREATE);
    source_font_t *f = NULL;
    for (unsigned i = 0; i < source_font_count; i++)
        if (source_fonts[i].object == a[0]) { f = &source_fonts[i]; break; }
    if (!f) return 0;
    switch (op) {
    case FONT_HEIGHT: return f->height;
    case FONT_ASCENT: return f->ascent;
    case FONT_MAX: return f->height * 2;
    case FONT_WEIGHT: return f->weight;
    case FONT_FLAGS: return f->flags;
    case FONT_UNDERLINE: return !!(f->flags & 2);
    case FONT_NAME: return f->object + 4;
    case FONT_VALID: return 1;
    case FONT_NOP: return 0;
    }
    UniChar character = a[1];
    CGGlyph glyph = 0;
    CTFontRef face = (CTFontRef)CFRetain(f->face);
    if (!CTFontGetGlyphsForCharacters(face, &character, &glyph, 1)) {
        CFStringRef text = CFStringCreateWithCharacters(NULL, &character, 1);
        CTFontRef fallback = CTFontCreateForString(face, text, CFRangeMake(0, 1));
        CFRelease(text);
        if (fallback) {
            CFRelease(face);
            face = fallback;
            CTFontGetGlyphsForCharacters(face, &character, &glyph, 1);
        }
    }
    if (op == FONT_DRAW) {
        unsigned w = a[2], h = a[3];
        uint8_t *dst = w && h && w <= 1024 && h <= 1024
                           ? bridge_pointer(p, a[4], 4u * w * h, 1) : NULL;
        if (dst) {
            memset(dst, 0, 4u * w * h);
            CGContextRef ctx = CGBitmapContextCreate(dst, w, h, 8, w, NULL,
                                                      (CGBitmapInfo)kCGImageAlphaOnly);
            if (ctx) {
                CGContextSetGrayFillColor(ctx, 1, 1);
                CGPoint origin = CGPointMake(0, (int)h - f->ascent);
                CTFontDrawGlyphs(face, &glyph, &origin, 1, ctx);
                CGContextRelease(ctx);
                unsigned ink = 0;
                for (size_t i = w * h; i--;) {
                    uint8_t alpha = dst[i];
                    ink += alpha != 0;
                    memset(dst + 4 * i, 255, 3);
                    dst[4 * i + 3] = alpha;
                }
                if (ink && ++source_glyphs <= 5)
                    MRC_LOGD("mom", "CoreText glyph U+%04x %ux%u ink=%u", character, w, h, ink);
            }
        }
    } else {
        CGFloat advance = CTFontGetAdvancesForGlyphs(face, kCTFontOrientationHorizontal,
                                                     &glyph, NULL, 1);
        if (op == FONT_ABC || op == OSX_FONT_ABC) {
            int widths[] = {0, MAX(1, (int)ceil(advance)), 0, 0};
            for (unsigned i = 0; i < (op == OSX_FONT_ABC ? 3 : 4); i++)
                if (a[i + 2]) mom_process_write(p, a[i + 2], &widths[i], 4);
        } else if (op == FONT_KERN || op == OSX_FONT_KERN) {
            float widths[] = {ceil(advance), 0, 0};
            for (unsigned i = 0; i < (op == OSX_FONT_KERN ? 2 : 3); i++)
                if (a[i + 4]) mom_process_write(p, a[i + 4], &widths[i], 4);
        }
    }
    CFRelease(face);
    return 0;
}

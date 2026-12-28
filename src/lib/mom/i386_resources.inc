/* Read the data fork of an AppleDouble sidecar when the original resource
 * fork didn't survive extraction. Resource offsets are big endian. */
static NSData *resource_file;
static NSString *license_text;
static uint32_t license_window;
static uint32_t key_dialog;
static uint16_t key_resource;
static uint8_t key_fields[4][5];

static uint32_t resource_word(NSData *data, NSUInteger at, unsigned width) {
    if (at > data.length || width > data.length - at) return UINT32_MAX;
    const uint8_t *bytes = data.bytes;
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) value = (value << 8) | bytes[at + i];
    return value;
}

static NSData *resource_fork(NSString *path) {
    NSData *data = [NSData dataWithContentsOfFile:[path stringByAppendingString:@"/..namedfork/rsrc"]];
    if (data.length) return data;
    NSString *sidecar = [path.stringByDeletingLastPathComponent
        stringByAppendingPathComponent:[@"._" stringByAppendingString:path.lastPathComponent]];
    data = [NSData dataWithContentsOfFile:sidecar];
    if (resource_word(data, 0, 4) != 0x00051607) return nil;
    NSUInteger count = resource_word(data, 24, 2);
    for (NSUInteger i = 0; i < count && 38 + i * 12 <= data.length; ++i) {
        NSUInteger pos = 26 + i * 12;
        if (resource_word(data, pos, 4) != 2) continue;
        NSUInteger offset = resource_word(data, pos + 4, 4);
        NSUInteger length = resource_word(data, pos + 8, 4);
        if (offset + length <= data.length) return [data subdataWithRange:NSMakeRange(offset, length)];
    }
    return nil;
}

static NSData *resource_item(NSData *data, uint32_t type, uint16_t id_num) {
    NSUInteger start = resource_word(data, 0, 4), map = resource_word(data, 4, 4);
    NSUInteger types = map + resource_word(data, map + 24, 2);
    if (types + 2 > data.length) return nil;
    NSUInteger count = 1 + resource_word(data, types, 2);
    for (NSUInteger i = 0; i < count; ++i) {
        NSUInteger row = types + 2 + 8 * i;
        if (row + 8 > data.length) return nil;
        if (resource_word(data, row, 4) != type) continue;
        NSUInteger refs = types + resource_word(data, row + 6, 2);
        NSUInteger num = 1 + resource_word(data, row + 4, 2);
        for (NSUInteger j = 0; j < num; ++j) {
            NSUInteger item = refs + j * 12;
            if (item + 12 > data.length) return nil;
            if (resource_word(data, item, 2) != id_num) continue;
            NSUInteger pos = start + resource_word(data, item + 5, 3);
            NSUInteger length = resource_word(data, pos, 4);
            if (pos + 4 + length > data.length) return nil;
            return [data subdataWithRange:NSMakeRange(pos + 4, length)];
        }
        break;
    }
    return nil;
}

/* DITL records end in a word-aligned Pascal string. */
static NSString *dialog_string(NSData *items, unsigned number) {
    NSUInteger pos = 2;
    for (unsigned i = 1; i <= number; ++i) {
        if (pos + 14 > items.length) return nil;
        NSUInteger length = resource_word(items, pos + 13, 1);
        pos += 14;
        if (pos + length > items.length) return nil;
        if (i == number)
            return [[[NSString alloc] initWithBytes:(const char *)items.bytes + pos
                                             length:length encoding:NSMacOSRomanStringEncoding] autorelease];
        pos += length + (length & 1);
    }
    return nil;
}

static uint16_t key_dialog_run(void) {
    if (getenv("MOM_SDL_CONSOLE")) return 2;
    @autoreleasepool {
        NSData *items = resource_item(resource_file, 'DITL', key_resource);
        NSData *dialog = resource_item(resource_file, 'DLOG', key_resource);
        NSUInteger length = resource_word(dialog, 20, 1);
        if (21 + length > dialog.length || !items) return 2;
        [NSApplication sharedApplication];
        NSAlert *alert = [[[NSAlert alloc] init] autorelease];
        alert.messageText = [[[NSString alloc] initWithBytes:(const char *)dialog.bytes + 21
                                                     length:length encoding:NSMacOSRomanStringEncoding] autorelease];
        alert.informativeText = dialog_string(items, 10) ?: @"";
        NSSecureTextField *input = [[[NSSecureTextField alloc] initWithFrame:NSMakeRect(0, 0, 320, 26)] autorelease];
        input.placeholderString = @"XXXX-XXXX-XXXX-XXXX";
        alert.accessoryView = input;
        [alert addButtonWithTitle:dialog_string(items, 1) ?: @"OK"];
        [alert addButtonWithTitle:dialog_string(items, 2) ?: @"Quit"].keyEquivalent = @"\e";
        alert.window.initialFirstResponder = input;
        [NSApp activateIgnoringOtherApps:YES];
        MRC_LOGD("mom", "Showing product key dialog (DLOG %u)", key_resource);
        while ([alert runModal] == NSAlertFirstButtonReturn) {
            NSString *text = [[input.stringValue stringByReplacingOccurrencesOfString:@"-" withString:@""]
                              stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
            NSData *bytes = [text dataUsingEncoding:NSASCIIStringEncoding];
            if (bytes.length == 16) {
                for (unsigned i = 0; i < 4; ++i) {
                    key_fields[i][0] = 4;
                    memcpy(key_fields[i] + 1, (const char *)bytes.bytes + 4 * i, 4);
                }
                input.stringValue = @"";
                return 1;
            }
            NSBeep();
            [input selectText:nil];
        }
        return 2;
    }
}

static uint32_t license_command(void) {
    @autoreleasepool {
        if (!license_text.length || getenv("MOM_SDL_CONSOLE")) return 0x6e6f7421;
        [NSApplication sharedApplication];
        NSAlert *alert = [[[NSAlert alloc] init] autorelease];
        alert.messageText = @"Halo — License Agreement";
        NSScrollView *scroll = [[[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 620, 380)] autorelease];
        scroll.hasVerticalScroller = YES;
        NSTextView *view = [[[NSTextView alloc] initWithFrame:scroll.contentView.bounds] autorelease];
        view.editable = NO;
        view.verticallyResizable = YES;
        view.textContainer.widthTracksTextView = YES;
        view.string = license_text;
        scroll.documentView = view;
        alert.accessoryView = scroll;
        [alert addButtonWithTitle:@"Decline"];
        [alert addButtonWithTitle:@"Agree"];
        [NSApp activateIgnoringOtherApps:YES];
        MRC_LOGD("mom", "License dialog: %zu characters, waiting for user", (size_t)license_text.length);
        return [alert runModal] == NSAlertSecondButtonReturn ? 0x6f6b2020 : 0x6e6f7421;
    }
}

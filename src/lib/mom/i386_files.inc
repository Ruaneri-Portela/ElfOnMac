/* Darwin's pre-INODE64 i386 statfs layout uses 90-byte mount names. */
static int legacy_mounts(mom_process_t *p, uint32_t output, int flags) {
    struct statfs *volumes = NULL;
    if (!bridge_pointer(p, output, 4, 1)) return 0;
    int count = getmntinfo(&volumes, flags);
    if (count <= 0 || count > 65536) return 0;
    struct guest_statfs {
        uint16_t otype, oflags;
        uint32_t block, io, blocks, free, avail, files, ffree;
        fsid_t fsid;
        uint32_t owner;
        uint16_t reserved, type;
        uint32_t flags, spare[2];
        char fs[15], path[90], device[90], padding;
        uint32_t tail[4];
    };
    _Static_assert(sizeof(struct guest_statfs) == 272, "i386 statfs");
    size_t bytes = count * sizeof(struct guest_statfs);
    if (bytes > mount_capacity) {
        uint32_t table = bridge_malloc(p, bytes);
        if (!table) return 0;
        if (mount_table) bridge_free(p, mount_table);
        mount_table = table;
        mount_capacity = bytes;
    }
    for (int i = 0; i < count; ++i) {
        const struct statfs *v = volumes + i;
        struct guest_statfs row = {
            .otype = v->f_type, .oflags = v->f_flags, .block = v->f_bsize,
            .io = v->f_iosize, .blocks = MIN(v->f_blocks, INT32_MAX),
            .free = MIN(v->f_bfree, INT32_MAX), .avail = MIN(v->f_bavail, INT32_MAX),
            .files = MIN(v->f_files, INT32_MAX), .ffree = MIN(v->f_ffree, INT32_MAX),
            .fsid = v->f_fsid, .owner = v->f_owner, .type = v->f_type, .flags = v->f_flags,
        };
        strlcpy(row.fs, v->f_fstypename, sizeof(row.fs));
        strlcpy(row.path, v->f_mntonname, sizeof(row.path));
        strlcpy(row.device, v->f_mntfromname, sizeof(row.device));
        if (!strncmp(row.path, "/Volumes/", 9))
            MRC_LOGD("mom", "getmntinfo: %s (%s)", row.path, row.device);
        if (mom_process_write(p, mount_table + i * sizeof(row), &row, sizeof(row))) return 0;
    }
    return mom_process_write(p, output, &mount_table, 4) ? 0 : count;
}

/* Constant CFStrings use four 32-bit words in an i386 image. */
static CFStringRef copy_file_string(mom_process_t *p, uint32_t token) {
    CFStringRef string = guest_string(p, token);
    if (string) return CFRetain(string);
    uint32_t words[4];
    if (!token || mom_process_read(p, token, words, sizeof(words)) != MRC_OK ||
        words[3] > STRING_LIMIT || (words[1] != 0x7c8 && words[1] != 0x7d0))
        return NULL;
    int wide = words[1] == 0x7d0;
    size_t bytes = words[3] * (wide ? 2 : 1);
    const UInt8 *data = bridge_pointer(p, words[2], bytes, 0);
    return data ? CFStringCreateWithBytes(NULL, data, bytes,
        wide ? kCFStringEncodingUTF16LE : kCFStringEncodingUTF8, false) : NULL;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static FSIORefNum guest_forks[256];
static uint8_t fork_used[256];
static FSIterator file_iters[64];

static void pack_catalog(uint8_t *packed, const FSCatalogInfo *info) {
    /* The guest permissions record has a 32-bit security pointer. */
    memcpy(packed, info, 68);
    memset(packed + 68, 0, 4);
    memcpy(packed + 72, (const uint8_t *)info + offsetof(FSCatalogInfo, finderInfo), 72);
}

static void close_guest_forks(void) {
    for (unsigned i = 1; i < 64; ++i) {
        if (file_iters[i]) FSCloseIterator(file_iters[i]);
        file_iters[i] = NULL;
    }
    for (unsigned i = 1; i < 256; ++i) {
        if (fork_used[i]) FSCloseFork(guest_forks[i]);
        fork_used[i] = 0;
    }
}

static int64_t legacy_file_call(mom_process_t *p, unsigned op, const uint64_t a[8]) {
    if (op == BUNDLE_URL || op == BUNDLE_RESOURCE || op == BUNDLE_KEY) {
        CFBundleRef bundle = (CFBundleRef)guest_typed(p, a[0], CFBundleGetTypeID());
        if (!bundle) return 0;
        if (op == BUNDLE_URL) return wrap_object(p, CFBundleCopyBundleURL(bundle), 0);
        CFStringRef key = copy_file_string(p, a[1]);
        if (!key) return 0;
        uint32_t result;
        if (op == BUNDLE_KEY) {
            result = wrap_object(p, CFBundleGetValueForInfoDictionaryKey(bundle, key), 1);
        } else {
            CFStringRef type = copy_file_string(p, a[2]), dir = copy_file_string(p, a[3]);
            CFURLRef url = CFBundleCopyResourceURL(bundle, key, type, dir);
            result = wrap_object(p, url, 0);
            if (type) CFRelease(type);
            if (dir) CFRelease(dir);
        }
        CFRelease(key);
        return result;
    }
    FSRef ref, parent;
    if (op == REF_DELETE || op == REF_RENAME) {
        if (mom_process_read(p, a[0], &ref, sizeof(ref))) return paramErr;
        if (op == REF_DELETE) return FSDeleteObject(&ref);
        if (!a[1] || a[1] > 255) return paramErr;
        const UniChar *name = bridge_pointer(p, a[2], 2 * a[1], 0);
        if (!name) return paramErr;
        OSStatus rc = FSRenameUnicode(&ref, a[1], name, a[3], &parent);
        if (!rc && a[4] && mom_process_write(p, a[4], &parent, sizeof(parent))) return paramErr;
        return rc;
    }
    if (op == VOL_INFO) {
        uint32_t output[2];
        if (mom_process_read(p, a[5], output, 8)) return paramErr;
        FSVolumeInfo info = {0};
        FSVolumeRefNum volume = 0;
        HFSUniStr255 name = {0};
        OSStatus rc = FSGetVolumeInfo(a[0], a[1], &volume, a[3], &info, &name, &ref);
        if (rc) return rc;
        if ((a[2] && mom_process_write(p, a[2], &volume, 2)) ||
            (a[4] && mom_process_write(p, a[4], &info, sizeof(info))) ||
            (output[0] && mom_process_write(p, output[0], &name, sizeof(name))) ||
            (output[1] && mom_process_write(p, output[1], &ref, sizeof(ref)))) return paramErr;
        return noErr;
    }
    if (op == ITER_OPEN) {
        uint32_t slot = 1;
        while (slot < 64 && file_iters[slot]) ++slot;
        if (slot == 64) return tmfoErr;
        if (mom_process_read(p, a[0], &ref, sizeof(ref)) || !bridge_pointer(p, a[2], 4, 1))
            return paramErr;
        OSStatus rc = FSOpenIterator(&ref, a[1], &file_iters[slot]);
        if (!rc) mom_process_write(p, a[2], &slot, 4);
        return rc;
    }
    if (op == ITER_CLOSE || op == ITER_BULK) {
        if (a[0] >= 64 || !file_iters[a[0]]) return paramErr;
        FSIterator it = file_iters[a[0]];
        if (op == ITER_CLOSE) {
            file_iters[a[0]] = NULL;
            return FSCloseIterator(it);
        }
        uint32_t outputs[4];
        if (mom_process_read(p, a[5], outputs, sizeof(outputs)) || outputs[2] ||
            !a[1] || a[1] > 4096) return paramErr;
        uint8_t *packed = outputs[0] ? bridge_pointer(p, outputs[0], a[1] * 144, 1) : NULL;
        FSRef *refs = outputs[1] ? bridge_pointer(p, outputs[1], a[1] * sizeof(FSRef), 1) : NULL;
        HFSUniStr255 *names = outputs[3] ? bridge_pointer(p, outputs[3], a[1] * sizeof(HFSUniStr255), 1) : NULL;
        if ((outputs[0] && !packed) || (outputs[1] && !refs) || (outputs[3] && !names))
            return paramErr;
        FSCatalogInfo *info = packed ? calloc(a[1], sizeof(*info)) : NULL;
        if (packed && !info) return memFullErr;
        ItemCount actual = 0;
        Boolean changed = false;
        OSStatus rc = FSGetCatalogInfoBulk(it, a[1], &actual, &changed, a[4], info, refs, NULL, names);
        for (unsigned i = 0; packed && i < actual; ++i) pack_catalog(packed + 144 * i, info + i);
        free(info);
        uint32_t count = actual;
        if (mom_process_write(p, a[2], &count, 4) ||
            (a[3] && mom_process_write(p, a[3], &changed, 1))) return paramErr;
        return rc;
    }
    if (op == FORK_NAME) {
        HFSUniStr255 name = {0};
        OSStatus rc = FSGetDataForkName(&name);
        if (rc) return rc;
        return mom_process_write(p, a[0], &name, 2 + 2 * name.length) ? paramErr : noErr;
    }
    if (op == REF_CREATE || op == FORK_OPEN) {
        if (mom_process_read(p, a[0], &ref, sizeof(ref)) || a[1] > 255) return paramErr;
        const UniChar *name = a[1] ? bridge_pointer(p, a[2], 2 * a[1], 0) : NULL;
        if (a[1] && !name) return paramErr;
        if (op == REF_CREATE) {
            uint32_t out[2];
            if (a[3] || mom_process_read(p, a[5], out, sizeof(out)) || out[1]) return paramErr;
            OSStatus rc = FSCreateFileUnicode(&ref, a[1], name, 0, NULL, &parent, NULL);
            if (rc) return rc;
            return out[0] && mom_process_write(p, out[0], &parent, sizeof(parent)) ? paramErr : noErr;
        }
        uint16_t id = 1;
        while (id < 256 && fork_used[id]) ++id;
        if (id == 256) return tmfoErr;
        if (!bridge_pointer(p, a[4], 2, 1)) return paramErr;
        OSStatus rc = FSOpenFork(&ref, a[1], name, a[3], &guest_forks[id]);
        if (rc) return rc;
        fork_used[id] = 1;
        if (getenv("MOM_GL_TRACE_FRAMES")) {
            UInt8 path[PATH_MAX];
            if (!FSRefMakePath(&ref, path, sizeof(path)))
                MRC_LOGD("mom", "opened fork: %s", path);
        }
        mom_process_write(p, a[4], &id, 2);
        return noErr;
    }
    if (op >= FORK_CLOSE && op <= FORK_TRUNCATE) {
        uint16_t id = a[0];
        if (id >= 256 || !fork_used[id]) return rfNumErr;
        FSIORefNum fd = guest_forks[id];
        if (op == FORK_CLOSE) {
            fork_used[id] = 0;
            return FSCloseFork(fd);
        }
        if (op == FORK_SIZE || op == FORK_TELL) {
            SInt64 result;
            OSStatus rc = op == FORK_SIZE ? FSGetForkSize(fd, &result) : FSGetForkPosition(fd, &result);
            if (rc) return rc;
            return mom_process_write(p, a[1], &result, 8) ? paramErr : noErr;
        }
        SInt64 offset = a[2] | (a[3] << 32);
        if (op == FORK_SEEK) return FSSetForkPosition(fd, a[1], offset);
        if (op == FORK_TRUNCATE) return FSSetForkSize(fd, a[1], offset);
        uint32_t pair[2];
        if (mom_process_read(p, a[5], pair, sizeof(pair))) return paramErr;
        void *data = bridge_pointer(p, pair[0], a[4], op == FORK_READ);
        if (a[4] && !data) return paramErr;
        ByteCount count = 0;
        OSStatus rc = op == FORK_READ ? FSReadFork(fd, a[1], offset, a[4], data, &count)
                                      : FSWriteFork(fd, a[1], offset, a[4], data, &count);
        uint32_t actual = count;
        if (pair[1] && mom_process_write(p, pair[1], &actual, 4)) return paramErr;
        return rc;
    }
    if (op == SPEC_REF) {
        int16_t volume;
        uint32_t node;
        UInt8 name[64];
        if (mom_process_read(p, a[0], &volume, 2) || mom_process_read(p, a[0] + 2, &node, 4) ||
            mom_process_read(p, a[0] + 6, name, 1) || name[0] >= sizeof(name)) return paramErr;
        OSStatus rc = FSResolveNodeID(volume, node, &ref);
        if (rc) return rc;
        if (name[0]) {
            if (mom_process_read(p, a[0] + 7, name + 1, name[0])) return paramErr;
            CFStringRef str = CFStringCreateWithPascalString(NULL, name, kCFStringEncodingMacRoman);
            if (!str) return paramErr;
            UniChar chars[64];
            CFIndex len = CFStringGetLength(str);
            CFStringGetCharacters(str, CFRangeMake(0, len), chars);
            CFRelease(str);
            parent = ref;
            rc = FSMakeFSRefUnicode(&parent, len, chars, kTextEncodingUnknown, &ref);
            if (rc) return rc;
        }
        return mom_process_write(p, a[1], &ref, sizeof(ref)) ? paramErr : noErr;
    }
    if (op == URL_REF) {
        CFURLRef url = (CFURLRef)guest_typed(p, a[0], CFURLGetTypeID());
        return url && CFURLGetFSRef(url, &ref) &&
               mom_process_write(p, a[1], &ref, sizeof(ref)) == MRC_OK;
    }
    if (op == REF_URL) {
        if (mom_process_read(p, a[1], &ref, sizeof(ref)) != MRC_OK) return 0;
        return wrap_object(p, CFURLCreateFromFSRef(NULL, &ref), 0);
    }
    if (op == PB_VOLUME) {
        int16_t volume, index;
        uint32_t name;
        if (mom_process_read(p, a[0] + 22, &volume, 2) ||
            mom_process_read(p, a[0] + 18, &name, 4) ||
            mom_process_read(p, a[0] + 28, &index, 2) || index < 0) return paramErr;
        FSVolumeInfo info = {0};
        HFSUniStr255 text = {0};
        OSStatus rc = FSGetVolumeInfo(volume, index, &volume, kFSVolInfoSizes,
                                      &info, &text, NULL);
        if (rc) return index > 0 ? nsvErr : rc;
        if (name) {
            CFStringRef str = CFStringCreateWithCharacters(NULL, text.unicode, text.length);
            if (!str) return paramErr;
            UInt8 bytes[28];
            Boolean ok = CFStringGetPascalString(str, bytes, sizeof(bytes), kCFStringEncodingMacRoman);
            CFRelease(str);
            if (!ok || mom_process_write(p, name, bytes, bytes[0] + 1)) return paramErr;
        }
        /* Classic HFS fields use 16-bit counts and 32-bit byte products. */
        uint32_t block = 65536;
        uint16_t total = MIN(info.totalBytes / block, UINT16_MAX);
        uint16_t avail = MIN(info.freeBytes / block, UINT16_MAX);
        if (mom_process_write(p, a[0] + 22, &volume, 2) ||
            mom_process_write(p, a[0] + 46, &total, 2) ||
            mom_process_write(p, a[0] + 48, &block, 4) ||
            mom_process_write(p, a[0] + 62, &avail, 2)) return paramErr;
        return noErr;
    }
    if (op == REF_FOLDER || op == CLASSIC_FOLDER) {
        OSStatus rc = FSFindFolder((int16_t)a[0], a[1], !!a[2], &ref);
        if (rc) return rc;
        if (op == CLASSIC_FOLDER) {
            FSCatalogInfo info;
            rc = FSGetCatalogInfo(&ref, kFSCatInfoVolume | kFSCatInfoNodeID,
                                  &info, NULL, NULL, NULL);
            if (rc) return rc;
            if (mom_process_write(p, a[3], &info.volume, 2) ||
                mom_process_write(p, a[4], &info.nodeID, 4)) return paramErr;
            return noErr;
        }
        return mom_process_write(p, a[3], &ref, sizeof(ref)) == MRC_OK ? noErr : paramErr;
    }
    if (op == PB_CATALOG) {
        /* Packed i386 CInfoPBRec, directory lookup by ID. */
        uint32_t name, node;
        int16_t volume, index;
        if (mom_process_read(p, a[0] + 18, &name, 4) ||
            mom_process_read(p, a[0] + 22, &volume, 2) ||
            mom_process_read(p, a[0] + 28, &index, 2) ||
            mom_process_read(p, a[0] + 48, &node, 4) || index >= 0)
            return paramErr;
        if (FSResolveNodeID(volume, node, &ref)) return dirNFErr;
        FSCatalogInfo info;
        HFSUniStr255 text;
        OSStatus rc = FSGetCatalogInfo(&ref, kFSCatInfoParentDirID, &info, &text, NULL, NULL);
        if (rc) return rc;
        CFStringRef str = CFStringCreateWithCharacters(NULL, text.unicode, text.length);
        UInt8 bytes[256];
        Boolean converted = str && CFStringGetPascalString(str, bytes, sizeof(bytes),
                                                           kCFStringEncodingMacRoman);
        if (str) CFRelease(str);
        if (!converted || mom_process_write(p, name, bytes, bytes[0] + 1) ||
            mom_process_write(p, a[0] + 100, &info.parentDirID, 4)) return paramErr;
        return noErr;
    }
    if (mom_process_read(p, a[0], &ref, sizeof(ref))) return paramErr;
    if (op == REF_COMPARE) {
        if (mom_process_read(p, a[1], &parent, sizeof(parent))) return paramErr;
        return FSCompareFSRefs(&ref, &parent);
    }
    if (op == REF_CHILD) {
        if (a[1] > 255) return paramErr;
        const UniChar *name = bridge_pointer(p, a[2], 2 * a[1], 0);
        if (!name) return paramErr;
        OSStatus rc = FSMakeFSRefUnicode(&ref, a[1], name, a[3], &parent);
        if (rc) return rc;
        return mom_process_write(p, a[4], &parent, sizeof(parent)) ? paramErr : noErr;
    }
    if (op == REF_PATH) {
        UInt8 path[PATH_MAX];
        OSStatus rc = FSRefMakePath(&ref, path, MIN(a[2], sizeof(path)));
        if (rc) return rc;
        MRC_LOGD("mom", "FSRefMakePath: %s", path);
        return mom_process_write(p, a[1], path, strlen((char *)path) + 1) ? paramErr : noErr;
    }
    FSCatalogInfo info = {0};
    HFSUniStr255 text = {0};
    OSStatus rc = FSGetCatalogInfo(&ref, a[1] | kFSCatInfoVolume | kFSCatInfoParentDirID,
                                   &info, &text, NULL, a[5] ? &parent : NULL);
    if (rc) return rc;
    if (a[4]) {
        UInt8 spec[70] = {0};
        memcpy(spec, &info.volume, 2);
        memcpy(spec + 2, &info.parentDirID, 4);
        CFStringRef str = CFStringCreateWithCharacters(NULL, text.unicode, text.length);
        if (!str) return paramErr;
        Boolean ok = CFStringGetPascalString(str, spec + 6, 64, kCFStringEncodingMacRoman);
        CFRelease(str);
        if (!ok || mom_process_write(p, a[4], spec, sizeof(spec))) return paramErr;
    }
    uint8_t packed[144];
    pack_catalog(packed, &info);
    if ((a[2] && mom_process_write(p, a[2], packed, sizeof(packed))) ||
        (a[3] && mom_process_write(p, a[3], &text, sizeof(text))) ||
        (a[5] && mom_process_write(p, a[5], &parent, sizeof(parent)))) return paramErr;
    return noErr;
}
#pragma clang diagnostic pop

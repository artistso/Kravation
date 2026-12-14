#pragma once

// Export a GLES completion fence. A negative return is safe to interpret as
// "no fence to wait on" ONLY if finish() actually completed earlier GL work.
// The caller must have a current, healthy GL context. On the usual successful
// native-fence path this only flushes; finish() is a slow exceptional fallback.
// A successful duplicate transfers ownership of the returned fd to the caller.
// create() returns invalid on failure; destroy() is called exactly once on a
// successfully created sync object, including when duplication fails.
template <class Sync, class Create, class Flush, class Duplicate, class Destroy, class Finish>
int exportNativeFenceOrFinish(bool available, Sync invalid, Create create, Flush flush,
                              Duplicate duplicate, Destroy destroy, Finish finish) {
    if (!available) { finish(); return -1; }
    Sync sync = create();
    if (sync == invalid) { finish(); return -1; }
    flush();
    const int fd = duplicate(sync);
    destroy(sync);
    if (fd < 0) { finish(); return -1; }
    return fd;
}

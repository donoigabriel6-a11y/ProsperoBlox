// Host test for src/rbx_cache.c: content-addressed objects cached in anonymous files,
// private seekable descriptors per open, stale fills dropped after a forget, LRU eviction.
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rbx_cache.h"

size_t rbx_test_limit = (size_t)-1; // rbx_cache.c (RBX_TEST)
static size_t fake_available = (size_t)8 << 30;
int64_t sceKernelGetDirectMemorySize(void) { return (int64_t)fake_available; }
int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t step, int64_t *off, size_t *avail) {
    (void)lo, (void)hi, (void)step, *off = 0, *avail = fake_available;
    return 0;
}
void droid_log(const char *fmt, ...) { (void)fmt; }
int droid_tool(const char *name) { (void)name; return 0; }
void droid_trim_title_heap(void) {}
int rbx_test_anon_fd(void) { return (int)memfd_create("rbx-cache-test", 0); }
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static const char *content_path(char *out, size_t n, int i) {
    snprintf(out, n, "/data/android-fast/games/r/files/rbx-storage/%02x/%08x%024x", i & 255, i, i);
    return out;
}
static int fill_fd(const void *data, size_t n) {
    const int t = rbx_test_anon_fd();
    if (t < 0) return -1;
    if (write(t, data, n) != (ssize_t)n) { close(t); return -1; }
    lseek(t, 0, SEEK_SET);
    return t;
}

int main(void) {
    char p[300], q[300];
    rbx_cache_start(); // enable; the fake free memory gives a 1024 MiB budget
    // Only content-addressed objects under rbx-storage / app_assets are cached.
    uint64_t tk = 7;
    CHECK(rbx_cache_fd("/data/files/notes.txt", &tk) == -1 && tk == 0);
    CHECK(rbx_cache_fd("/data/files/rbx-storage/ab/short", &tk) == -1 && tk == 0);
    CHECK(rbx_cache_fd("/data/files/rbx-storage/ab/0123456789abcdef0123456789abcdeZ", &tk) == -1 && tk == 0);
    content_path(p, sizeof p, 1);
    tk = 0;
    CHECK(rbx_cache_fd(p, &tk) == -1 && tk != 0); // miss: a generation ticket to fill under
    // A fill with that ticket caches the bytes, stat answers from the cache.
    const char data[] = "cached-asset-0123456789";
    int t = fill_fd(data, sizeof data - 1);
    CHECK(t >= 0);
    rbx_cache_fill(p, t, tk);
    close(t);
    struct stat st;
    CHECK(rbx_cache_stat(p, &st) == 1 && st.st_size == (off_t)(sizeof data - 1) && S_ISREG(st.st_mode));
    // Every open gets its own seekable descriptor (simultaneous readers).
    const int a = rbx_cache_fd(p, &tk), b = rbx_cache_fd(p, &tk);
    CHECK(a >= 0 && b >= 0);
    char ba[32] = "", bb[32] = "";
    CHECK(pread(a, ba, 6, 0) == 6 && pread(b, bb, 6, 2) == 6 && !memcmp(ba, "cached", 6) && !memcmp(bb, "ched-a", 6));
    if (a >= 0) close(a);
    if (b >= 0) close(b);
    // Forget drops it.
    rbx_cache_forget(p);
    CHECK(rbx_cache_stat(p, &st) == 0 && rbx_cache_fd(p, &tk) == -1);
    // A fill whose ticket was made before a forget is dropped, not cached.
    tk = 0;
    CHECK(rbx_cache_fd(p, &tk) == -1 && tk != 0);
    rbx_cache_forget(p); // bumps the generation
    t = fill_fd(data, sizeof data - 1);
    CHECK(t >= 0);
    rbx_cache_fill(p, t, tk);
    close(t);
    CHECK(rbx_cache_stat(p, &st) == 0 && rbx_cache_fd(p, &tk) == -1);
    // Files larger than the copy limit are not cached.
    content_path(q, sizeof q, 2);
    tk = 0;
    CHECK(rbx_cache_fd(q, &tk) == -1 && tk != 0);
    t = rbx_test_anon_fd();
    CHECK(t >= 0 && ftruncate(t, (12 << 20) + 1) == 0);
    rbx_cache_fill(q, t, tk);
    close(t);
    CHECK(rbx_cache_stat(q, &st) == 0);
    // Writes through the app are cached without opening a file again.
    rbx_cache_written(q, "hello", 5);
    CHECK(rbx_cache_stat(q, &st) == 1 && st.st_size == 5);
    const int c = rbx_cache_fd(q, &tk);
    char hb[8] = "";
    CHECK(c >= 0 && pread(c, hb, 5, 0) == 5 && !memcmp(hb, "hello", 5));
    if (c >= 0) close(c);

    // Eviction: least recently used first; a read moves an entry to the front.
    char p1[300], p2[300], p3[300], p4[300], buf[1000];
    content_path(p1, sizeof p1, 3);
    content_path(p2, sizeof p2, 4);
    content_path(p3, sizeof p3, 5);
    content_path(p4, sizeof p4, 6);
    memset(buf, 'x', sizeof buf);
    rbx_test_limit = 3000;
    rbx_cache_tick();
    rbx_cache_written(p1, buf, sizeof buf);
    rbx_cache_written(p2, buf, sizeof buf);
    const int touch = rbx_cache_fd(p1, &tk); // p2 is now the oldest
    if (touch >= 0) close(touch);
    CHECK(touch >= 0 && rbx_cache_stat(p1, &st) && rbx_cache_stat(p2, &st));
    rbx_cache_written(p3, buf, sizeof buf);
    rbx_cache_written(p4, buf, sizeof buf); // over the budget: p2 goes, p1 stays
    CHECK(rbx_cache_stat(p1, &st) && !rbx_cache_stat(p2, &st) && rbx_cache_stat(p3, &st) && rbx_cache_stat(p4, &st));

    // More entries than there are slots: the oldest are reused, the newest stay.
    rbx_test_limit = (size_t)1 << 30;
    rbx_cache_tick();
    char bulk[300];
    for (int i = 100000; i < 117000; i++) rbx_cache_written(content_path(bulk, sizeof bulk, i), "x", 1);
    int gone = 0, kept = 0;
    for (int i = 100000; i < 100616; i++) gone += rbx_cache_stat(content_path(bulk, sizeof bulk, i), &st) != 0;
    for (int i = 100616; i < 117000; i++) kept += rbx_cache_stat(content_path(bulk, sizeof bulk, i), &st) != 1;
    CHECK(gone == 0 && kept == 0);

    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    else printf("test_rbx_cache: all checks passed\n");
    return failures != 0;
}

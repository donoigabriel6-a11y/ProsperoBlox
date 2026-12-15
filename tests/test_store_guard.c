// store_guard.c: rows without their file go, good rows stay, a damaged database and a new install start clean
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "../src/store_guard.h"
#include "../third_party/sqlite/sqlite3.h"

void droid_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); }
static char root[300];
static const char *at(const char *rel) { static char p[4][600]; static int i; i = (i + 1) & 3; snprintf(p[i], 600, "%s/%s", root, rel); return p[i]; }
static int there(const char *rel) { struct stat st; return stat(at(rel), &st) == 0; }
static void put(const char *rel, int n) { FILE *f = fopen(at(rel), "wb"); assert(f); while (n--) fputc('x', f); fclose(f); }
static void sql(sqlite3 *db, const char *s) { char *e = NULL; if (sqlite3_exec(db, s, NULL, NULL, &e)) { printf("%s\n", e); abort(); } }
static int rows(void) {
    sqlite3 *db; sqlite3_stmt *q; assert(!sqlite3_open(at("files/appData/rbx-storage.db"), &db));
    assert(!sqlite3_prepare_v2(db, "SELECT count(*) FROM files", -1, &q, NULL) && sqlite3_step(q) == SQLITE_ROW);
    const int n = sqlite3_column_int(q, 0); sqlite3_finalize(q); sqlite3_close(db); return n;
}
static void make(void) {
    static const char *const dirs[] = { "", "files", "files/appData", "files/appData/LocalStorage", "cache", "cache/rbx-storage", "cache/rbx-storage/aa" };
    for (int i = 0; i < 7; i++) mkdir(at(dirs[i]), 0777);
    remove(at("files/appData/rbx-storage.db"));
    put("files/appData/LocalStorage/login", 5);
    put("cache/rbx-storage/aa/aa000000000000000000000000000001", 100); // whole
    put("cache/rbx-storage/aa/aa000000000000000000000000000002", 40);  // cut short
    sqlite3 *db; assert(!sqlite3_open(at("files/appData/rbx-storage.db"), &db));
    sql(db, "PRAGMA journal_mode=WAL; CREATE TABLE files (id BLOB PRIMARY KEY NOT NULL, content BLOB, size INTEGER DEFAULT 0 NOT NULL);"
            "INSERT INTO files VALUES (x'aa000000000000000000000000000001', NULL, 100), (x'aa000000000000000000000000000002', NULL, 100),"
            "(x'aa000000000000000000000000000003', NULL, 100), (x'aa000000000000000000000000000004', x'0102', 2)");
    sqlite3_close(db);
}
int main(int argc, char **argv) {
    if (argc > 2) { snprintf(root, sizeof(root), "%s", argv[2]); store_guard_run(root, 0); store_guard_run(root, 0); return 0; } // real data
    snprintf(root, sizeof(root), "%s", argv[1]);
    make();
    store_guard_run(root, 0);
    assert(rows() == 2); // the whole file's and the one inside the database
    store_guard_run(root, 0);
    assert(rows() == 2);
    FILE *f = fopen(at("files/appData/rbx-storage.db"), "r+b"); // damaged
    for (int i = 0; i < 3000; i++) fputc(0x5a, f);
    fclose(f);
    store_guard_run(root, 0);
    assert(!there("files/appData/rbx-storage.db") && !there("cache/rbx-storage") && there("files/appData/LocalStorage/login"));
    make();
    store_guard_run(root, 1); // a new install
    assert(!there("files/appData/rbx-storage.db") && !there("cache/rbx-storage") && there("store-trash") && there("files/appData/LocalStorage/login"));
    // a save: restored at the next start, a torn one ignored, a newer database kept
    make();
    char db[400]; snprintf(db, sizeof(db), "%s", at("files/appData/rbx-storage.db"));
    FILE *d = fopen(db, "rb"); static char img[1 << 20]; const long long n = (long long)fread(img, 1, sizeof(img), d); fclose(d);
    const void *data[STORE_PARTS] = { img, NULL, NULL };
    long long len[STORE_PARTS] = { n, -1, -1 };
    assert(store_snapshot_write(db, data, len) == 0 && there("files/appData/rbx-storage.db.snap"));
    put("files/appData/rbx-storage.db", 10); // the live one is junk: the save must win
    put("files/appData/rbx-storage.db-wal", 10);
    put("files/appData/rbx-storage.db.restoring", 0); // (as cut short once)
    store_guard_run(root, 0);
    assert(rows() == 2 && !there("files/appData/rbx-storage.db.snap") && !there("files/appData/rbx-storage.db.restoring"));
    assert(store_snapshot_write(db, data, len) == 0);
    assert(truncate(at("files/appData/rbx-storage.db.snap"), n / 2) == 0);
    store_guard_run(root, 0);
    assert(rows() == 2 && !there("files/appData/rbx-storage.db.snap"));
    assert(store_snapshot_write(db, data, len) == 0);
    struct utimbuf old = { 1000, 1000 }; assert(utime(at("files/appData/rbx-storage.db.snap"), &old) == 0);
    store_guard_run(root, 0);
    assert(rows() == 2 && !there("files/appData/rbx-storage.db.snap")); // (kept: still the repaired one)
    puts("store_guard: all checks passed");
    return 0;
}

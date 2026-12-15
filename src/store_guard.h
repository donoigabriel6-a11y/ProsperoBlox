// Roblox's asset store checked before the engine opens it: see store_guard.c
#pragma once
#define STORE_PARTS 3 // rbx-storage.db, its -wal, its -journal
// the three as they are in memory (linux_abi.c ramdb), in one file beside the database; len -1: none. 0: done
int store_snapshot_write(const char *db, const void *const data[STORE_PARTS], const long long len[STORE_PARTS]);
// data: the game's data folder. fresh: the app was just installed (or replaced) over older data
void store_guard_run(const char *data, int fresh);

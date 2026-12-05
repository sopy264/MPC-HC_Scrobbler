#pragma once
#include "types.h"

typedef struct ResumeSession {
    HANDLE handle;
    struct CheckpointWriter *writer;
    DWORD pid, serial;
    int savedPosition;
    BOOL queued;
    ULONGLONG savedAt;
} ResumeSession;

ULONGLONG listen_threshold(int seconds);
void session_open(ResumeSession *s, ListenClock *clock, const Song *song, const WCHAR *user);
void session_save(ResumeSession *s, const ListenClock *clock, const WCHAR *user, BOOL force);
void session_close(ResumeSession *s, BOOL discard);
void session_clean(void);

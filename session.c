#include "storage.h"
#include "session.h"
#include <objbase.h>
#include <strsafe.h>
#include <stdlib.h>
#include <limits.h>
#include <stddef.h>
#include <time.h>
#pragma comment(lib, "ole32.lib")

// Alternate between slots. An interrupted write leaves the preceding checkpoint readable.
typedef struct {
    DWORD version, serial, checksum, pid;
    int64_t updated, started;
    ULONGLONG heard, remaining;
    int position, duration;
    BOOL queued;
    WCHAR user[128], file[512];
} Checkpoint;

static WCHAR directory[MAX_PATH];

ULONGLONG listen_threshold(int seconds)
{
    return seconds > 0 && seconds < 480 ? 500ULL * seconds : 240000;
}

// The tail padding of the aggregate is not part of the record, so the hash
// stops at the last meaningful byte.
static DWORD checksum(const Checkpoint *r)
{
    DWORD hash = 2166136261u;
    const BYTE *data = (const BYTE *)r;
    for (size_t i = offsetof(Checkpoint, pid); i < offsetof(Checkpoint, file) + sizeof(r->file); ++i)
        hash = (hash ^ data[i]) * 16777619u;
    return hash ^ r->serial;
}

static BOOL session_dir(void)
{
    if (directory[0]) return TRUE;
    WCHAR temp[MAX_PATH];
    if (storage_temp(temp) || FAILED(StringCchPrintfW(directory, ARRAYSIZE(directory),
        L"%sMPCHC-Scrobbler-sessions", temp)) || !storage_secure_dir(directory)) {
        directory[0] = 0;
        return FALSE;
    }
    HANDLE dir = CreateFileW(directory, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (dir == INVALID_HANDLE_VALUE) {
        directory[0] = 0;
        return FALSE;
    }
    BY_HANDLE_FILE_INFORMATION info;
    BOOL queried = GetFileInformationByHandle(dir, &info);
    BOOL reparse = queried && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    CloseHandle(dir);
    if (!queried || reparse) {
        directory[0] = 0;
        return FALSE;
    }
    return TRUE;
}

static void discard_file(HANDLE file)
{
    FILE_DISPOSITION_INFO info = {TRUE};
    SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info));
}

static BOOL read_slot(HANDLE file, Checkpoint *best)
{
    Checkpoint slot;
    DWORD bytes;
    for (int i = 0; i < 2; ++i) {
        if (!ReadFile(file, &slot, sizeof(slot), &bytes, NULL) || bytes != sizeof(slot)) break;
        if (slot.version == 1 && slot.serial > best->serial && slot.checksum == checksum(&slot) &&
            slot.file[ARRAYSIZE(slot.file)-1] == 0 && slot.user[ARRAYSIZE(slot.user)-1] == 0)
            *best = slot;
    }
    return best->serial != 0;
}

static void scan(ResumeSession *s, ListenClock *clock, const Song *song, const WCHAR *user)
{
    WCHAR pattern[MAX_PATH], path[MAX_PATH];
    if (!session_dir() || FAILED(StringCchPrintfW(pattern, ARRAYSIZE(pattern), L"%s\\*.session", directory))) return;
    WIN32_FIND_DATAW entry;
    HANDLE list = FindFirstFileW(pattern, &entry);
    if (list == INVALID_HANDLE_VALUE) return;
    Checkpoint best = {0};
    HANDLE match = NULL;
    int bestScore = INT_MAX;
    time_t now = time(NULL);
    do {
        if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (FAILED(StringCchPrintfW(path, ARRAYSIZE(path), L"%s\\%s", directory, entry.cFileName))) continue;
        HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) continue;
        Checkpoint r = {0};
        if (!read_slot(file, &r) || now - r.updated >= 86400 || r.updated > now + 60) discard_file(file);
        else if (s && !_wcsicmp(r.file, song->file) && !_wcsicmp(r.user, user) &&
                 r.position >= 0 && song->position >= 0 && abs(r.position - song->position) <= 5 &&
                 (!r.duration || !song->duration || r.duration == song->duration)) {
            int score = abs(r.position - song->position) + (r.pid == s->pid ? 0 : 10);
            if (score < bestScore || (score == bestScore && r.updated > best.updated)) {
                if (match) CloseHandle(match);
                match = file;
                best = r;
                bestScore = score;
                continue;
            }
        }
        CloseHandle(file);
    } while (FindNextFileW(list, &entry));
    FindClose(list);
    if (match) {
        s->handle = match;
        s->serial = best.serial;
        clock->heard = best.heard;
        clock->started = best.started;
        clock->queued = best.queued;
        clock->last = *song;
        clock->tick = 0;
    }
}

void session_clean(void) { scan(NULL, NULL, NULL, NULL); }

void session_open(ResumeSession *s, ListenClock *clock, const Song *song, const WCHAR *user)
{
    if (s->handle || !user[0] || song->position < 0 || !session_dir()) return;
    scan(s, clock, song, user);
    if (s->handle) return;
    GUID id;
    WCHAR name[40], path[MAX_PATH];
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, name, ARRAYSIZE(name)) ||
        FAILED(StringCchPrintfW(path, ARRAYSIZE(path), L"%s\\%s.session", directory, name))) return;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW, 0, NULL);
    if (file != INVALID_HANDLE_VALUE) s->handle = file;
}

// The window thread owns the session. Workers receive value snapshots and
// serialize writes so the preceding slot survives an interrupted flush.
typedef struct CheckpointWriter {
    SRWLOCK lock;
    PTP_WORK work;
    HANDLE file;
    DWORD serial;
    BOOL running, pending;
    Checkpoint latest;
} CheckpointWriter;

static void CALLBACK write_checkpoints(PTP_CALLBACK_INSTANCE instance, void *context, PTP_WORK work)
{
    (void)instance;
    (void)work;
    CheckpointWriter *w = context;
    AcquireSRWLockExclusive(&w->lock);
    while (w->pending) {
        Checkpoint r = w->latest;
        w->pending = FALSE;
        ReleaseSRWLockExclusive(&w->lock);
        r.serial = w->serial + 1;
        r.checksum = checksum(&r);
        DWORD bytes;
        LONG offset = (LONG)(((r.serial - 1) % 2) * sizeof(r));
        if (SetFilePointer(w->file, offset, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
            WriteFile(w->file, &r, sizeof(r), &bytes, NULL) && bytes == sizeof(r) && FlushFileBuffers(w->file))
            w->serial = r.serial;
        AcquireSRWLockExclusive(&w->lock);
    }
    w->running = FALSE;
    ReleaseSRWLockExclusive(&w->lock);
}

void session_save(ResumeSession *s, const ListenClock *clock, const WCHAR *user, BOOL force)
{
    const Song *song = &clock->last;
    if (!s->handle || !clock->started || song->position < 0) return;
    ULONGLONG now = GetTickCount64();
    if (!force && s->writer && now - s->savedAt < 2000 && s->queued == clock->queued &&
        abs(song->position - s->savedPosition) <= 3) return;
    // Assign every field so the trailing padding stays deterministic.
    Checkpoint r;
    ZeroMemory(&r, sizeof(r));
    r.version = 1;
    r.pid = s->pid;
    r.updated = time(NULL);
    r.started = clock->started;
    r.heard = clock->heard;
    r.position = song->position;
    r.duration = song->duration;
    r.queued = clock->queued;
    ULONGLONG threshold = listen_threshold(r.duration);
    r.remaining = r.heard >= threshold ? 0 : threshold - r.heard;
    if (FAILED(StringCchCopyW(r.user, ARRAYSIZE(r.user), user)) ||
        FAILED(StringCchCopyW(r.file, ARRAYSIZE(r.file), song->file))) return;
    CheckpointWriter *w = s->writer;
    if (!w) {
        w = calloc(1, sizeof(*w));
        if (!w) return;
        w->work = CreateThreadpoolWork(write_checkpoints, w, NULL);
        if (!w->work) { free(w); return; }
        w->file = s->handle;
        w->serial = s->serial;
        s->writer = w;
    }
    AcquireSRWLockExclusive(&w->lock);
    w->latest = r;
    w->pending = TRUE;
    if (!w->running) {
        w->running = TRUE;
        SubmitThreadpoolWork(w->work);
    }
    ReleaseSRWLockExclusive(&w->lock);
    s->savedAt = now;
    s->savedPosition = r.position;
    s->queued = r.queued;
}

void session_close(ResumeSession *s, BOOL discard)
{
    if (s->writer) {
        WaitForThreadpoolWorkCallbacks(s->writer->work, FALSE);
        CloseThreadpoolWork(s->writer->work);
        free(s->writer);
    }
    if (s->handle) {
        if (discard) discard_file(s->handle);
        CloseHandle(s->handle);
    }
    *s = (ResumeSession){.pid = s->pid};
}

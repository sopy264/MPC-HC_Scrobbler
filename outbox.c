#include "outbox.h"
#include "storage.h"
#include <objbase.h>
#include <strsafe.h>
#pragma comment(lib, "ole32.lib")

// Version 1 uses fixed-width fields shared by all three Windows targets.
// Store only the metadata needed to replay a single, never a token or local path.
typedef struct {
    DWORD version, apple;
    int64_t start;
    int32_t duration;
    WCHAR user[128], title[512], artist[512], album[512];
} Record;

static BOOL directory(WCHAR *dir)
{
    return !storage_data(dir) && storage_secure_dir(dir) &&
        SUCCEEDED(StringCchCatW(dir, MAX_PATH, L"\\outbox")) && storage_secure_dir(dir);
}

BOOL outbox_ack(HANDLE file)
{
    FILE_DISPOSITION_INFO info = {TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info));
}

HANDLE outbox_save(const WCHAR *user, const Song *song, int64_t start)
{
    GUID id;
    WCHAR dir[MAX_PATH], name[40], path[MAX_PATH];
    Record r = {.version = 1, .apple = song->appleMusic, .start = start, .duration = song->duration};
    if (!user[0] || FAILED(StringCchCopyW(r.user, ARRAYSIZE(r.user), user)) ||
        FAILED(StringCchCopyW(r.title, ARRAYSIZE(r.title), song->title)) ||
        FAILED(StringCchCopyW(r.artist, ARRAYSIZE(r.artist), song->artist)) ||
        FAILED(StringCchCopyW(r.album, ARRAYSIZE(r.album), song->album)) ||
        !directory(dir) || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, name, ARRAYSIZE(name)) ||
        FAILED(StringCchPrintfW(path, MAX_PATH, L"%s\\%s.listen", dir, name))) return NULL;
    HANDLE file = CreateFileW(path, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    DWORD bytes;
    if (WriteFile(file, &r, sizeof(r), &bytes, NULL) && bytes == sizeof(r) && FlushFileBuffers(file))
        return file;
    outbox_ack(file);
    CloseHandle(file);
    return NULL;
}

BOOL outbox_recover(const WCHAR *user, const WCHAR *token, OutboxVisitor accept)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    if (!directory(dir) || FAILED(StringCchPrintfW(path, MAX_PATH, L"%s\\*.listen", dir))) return FALSE;
    WIN32_FIND_DATAW item;
    HANDLE list = FindFirstFileW(path, &item);
    if (list == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    BOOL ok = TRUE;
    do {
        if (item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (FAILED(StringCchPrintfW(path, MAX_PATH, L"%s\\%s", dir, item.cFileName))) { ok = FALSE; continue; }
        HANDLE file = CreateFileW(path, GENERIC_READ | DELETE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            DWORD error = GetLastError();
            if (error != ERROR_SHARING_VIOLATION && error != ERROR_FILE_NOT_FOUND) ok = FALSE;
            continue;
        }
        Record r;
        DWORD bytes;
        if (!ReadFile(file, &r, sizeof(r), &bytes, NULL) || bytes != sizeof(r) || r.version != 1 ||
            r.user[127] || r.title[511] || r.artist[511] || r.album[511] || r.start <= 0) ok = FALSE;
        else if (!_wcsicmp(user, r.user)) {
            Song song = {.appleMusic = r.apple, .duration = r.duration};
            CopyMemory(song.title, r.title, sizeof(r.title));
            CopyMemory(song.artist, r.artist, sizeof(r.artist));
            CopyMemory(song.album, r.album, sizeof(r.album));
            if (accept(file, &song, r.start, token)) continue;
            ok = FALSE;
        }
        CloseHandle(file);
    } while (FindNextFileW(list, &item));
    if (GetLastError() != ERROR_NO_MORE_FILES) ok = FALSE;
    FindClose(list);
    return ok;
}

#include "storage.h"
#include "log_store.h"
#include <zstd.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <io.h>
#include <errno.h>

#define LIMIT 1000
#define MAX_LINE 6144
typedef struct {
    char *data;
    char *row[LIMIT];
    unsigned count;
    unsigned long long archived, offset;
} Snapshot;

static WCHAR current[MAX_PATH], archive[MAX_PATH], staging[MAX_PATH];
static HANDLE mutex;

UINT log_row_height(void)
{
#ifdef _DEBUG
    DWORD value, size = sizeof(value);
    if (setting_read(L"LogRowHeight", REG_DWORD, &value, &size) == ERROR_SUCCESS && value >= 16 && value <= 96)
        return value;
#endif
    return 20;
}

BOOL log_set_row_height(DWORD height)
{
    return setting_write(L"LogRowHeight", REG_DWORD,
                           &height, sizeof(height)) == ERROR_SUCCESS;
}

BOOL log_open(void)
{
    WCHAR dir[MAX_PATH];
    if (storage_data(dir)) return FALSE;
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return FALSE;
    if (FAILED(StringCchPrintfW(current, MAX_PATH, L"%s\\submit-listens.log", dir)) ||
        FAILED(StringCchPrintfW(archive, MAX_PATH, L"%s\\submit-listens.log.zst", dir)) ||
        FAILED(StringCchPrintfW(staging, MAX_PATH, L"%s\\submit-listens.tmp", dir))) return FALSE;
    mutex = CreateMutexW(NULL, FALSE, L"Local\\MPCHC-Scrobbler-SubmitLog");
    return mutex != NULL;
}

void log_close(void)
{
    if (mutex) CloseHandle(mutex);
    mutex = NULL;
}

static BOOL enter(void)
{
    if (!mutex) return FALSE;
    DWORD result = WaitForSingleObject(mutex, INFINITE);
    return result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
}

static BOOL load(Snapshot *s)
{
    FILE *f = NULL;
    errno_t error = _wfopen_s(&f, current, L"rb");
    if (error || !f) return error == ENOENT;
    BOOL ok = FALSE;
    if (fseek(f, 0, SEEK_END)) goto done;
    long size = ftell(f);
    if (size < 1 || size > LIMIT * MAX_LINE + 100 || fseek(f, 0, SEEK_SET)) goto done;
    s->data = malloc((size_t)size + 1);
    if (!s->data || fread(s->data, 1, size, f) != (size_t)size) goto done;
    s->data[size] = 0;
    char *line = strchr(s->data, '\n');
    if (!line) goto done;
    *line++ = 0;
    if (sscanf_s(s->data, "# archive %llu %llu", &s->archived, &s->offset) != 2) goto done;
    while (line < s->data + size) {
        char *end = strchr(line, '\n');
        if (!end || end - line > MAX_LINE || s->count == LIMIT) goto done;
        *end = 0;
        s->row[s->count++] = line;
        line = end + 1;
    }
    ok = TRUE;
done:
    fclose(f);
    return ok;
}

// The active file records the committed archive offset. A retry overwrites any
// orphan frame left by an interruption before the active file was replaced.
static BOOL archive_oldest(Snapshot *s)
{
    char frame[MAX_LINE + 128];
    char *line = s->row[0];
    size_t len = strlen(line);
    line[len] = '\n';
    size_t bytes = ZSTD_compress(frame, sizeof(frame), line, len + 1, 3);
    line[len] = 0;
    if (ZSTD_isError(bytes)) return FALSE;
    FILE *f = NULL;
    errno_t err = _wfopen_s(&f, archive, L"r+b");
    if (err && (err != ENOENT || s->offset || _wfopen_s(&f, archive, L"w+b"))) return FALSE;
    if (!f) return FALSE;
    BOOL ok = _fseeki64(f, 0, SEEK_END) == 0 && _ftelli64(f) >= (__int64)s->offset &&
              !_fseeki64(f, s->offset, SEEK_SET) && fwrite(frame, 1, bytes, f) == bytes &&
              !fflush(f) && !_chsize_s(_fileno(f), s->offset + bytes) && !_commit(_fileno(f));
    if (fclose(f)) ok = FALSE;
    if (ok) { ++s->archived; s->offset += bytes; }
    return ok;
}

/* Convert to UTF-8, truncating the source so the result (plus NUL) fits in cap bytes.
   Returns the number of bytes written excluding the NUL, or 0 on a hard failure. */
static size_t to_utf8(char *dst, size_t cap, const WCHAR *src)
{
    if (!dst || !cap || !src) return 0;
    int needed = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) return 0;
    if ((size_t)needed <= cap) {
        if (!WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL)) return 0;
        return strlen(dst);
    }
    // The line is too long, so keep the longest prefix that fits the budget.
    size_t budget = cap - 1, chars = 0, bytes = 0;
    for (const WCHAR *p = src; *p; ++p) {
        size_t unit = *p < 0x80 ? 1 : (*p < 0x800 ? 2 : 3);
        if (bytes + unit > budget) break;
        bytes += unit;
        ++chars;
    }
    if (!chars) return 0;
    int written = WideCharToMultiByte(CP_UTF8, 0, src, (int)chars, dst, (int)cap, NULL, NULL);
    if (written <= 0 || (size_t)written >= cap) return 0;
    dst[written] = 0;
    return (size_t)written;
}

BOOL log_write(const WCHAR *line)
{
    char utf8[MAX_LINE];
    size_t written = to_utf8(utf8, sizeof(utf8), line);
    if (!written && line[0]) return FALSE;
    for (char *p = utf8; *p; ++p)
        if ((unsigned char)*p < 32) *p = ' ';
    if (!enter()) return FALSE;
    Snapshot s = {0};
    BOOL ok = FALSE;
    if (!load(&s)) goto done;
    unsigned skip = s.count == LIMIT;
    if (skip && !archive_oldest(&s)) goto done;
    FILE *f = NULL;
    if (_wfopen_s(&f, staging, L"wb") || !f) goto done;
    ok = fprintf(f, "# archive %llu %llu\n", s.archived, s.offset) > 0;
    for (unsigned i = skip; ok && i < s.count; ++i)
        ok = fprintf(f, "%s\n", s.row[i]) > 0;
    ok = ok && fprintf(f, "%s\n", utf8) > 0 && !fflush(f) && !_commit(_fileno(f));
    if (fclose(f)) ok = FALSE;
    if (ok) ok = MoveFileExW(staging, current, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(staging);
done:
    free(s.data);
    ReleaseMutex(mutex);
    return ok;
}

static void display_line(WCHAR *text)
{
    if (wcslen(text) < 21 || text[4] != L'-' || text[7] != L'-') return;
    if (text[10] == L'T' && text[19] == L'Z') {
        SYSTEMTIME utc = {0}, local;
        if (swscanf_s(text, L"%4hu-%2hu-%2huT%2hu:%2hu:%2huZ", &utc.wYear, &utc.wMonth,
                      &utc.wDay, &utc.wHour, &utc.wMinute, &utc.wSecond) != 6 ||
            !SystemTimeToTzSpecificLocalTimeEx(NULL, &utc, &local)) return;
        WCHAR stamp[24];
        StringCchPrintfW(stamp, ARRAYSIZE(stamp), L"%04u-%02u-%02u %02u:%02u:%02u",
                         local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond);
        memcpy(text, stamp, 19 * sizeof(WCHAR));
        memmove(text + 19, text + 20, (wcslen(text + 20) + 1) * sizeof(WCHAR));
    }
    if (text[10] != L' ' || text[19] != L' ') return;
    WCHAR *source = wcschr(text + 20, L' ');
    const WCHAR prefix[] = L" MPCHC-Scrobbler[";
    if (!source || wcsncmp(source, prefix, ARRAYSIZE(prefix)-1)) return;
    WCHAR *pid = source + ARRAYSIZE(prefix)-1;
    WCHAR *end = pid + wcsspn(pid, L"0123456789");
    if (end != pid && !wcsncmp(end, L"]: ", 3))
        memmove(text + 20, end + 3, (wcslen(end + 3) + 1) * sizeof(WCHAR));
}

// The storage layer hands the rows to the caller; it knows nothing about views.
BOOL log_read(LogRowSink sink, void *context, unsigned long long *newest)
{
    if (!sink || !newest) return FALSE;
    if (!enter()) return FALSE;
    Snapshot s = {0};
    BOOL ok = load(&s);
    ReleaseMutex(mutex);
    if (!ok) {
        free(s.data);
        return FALSE;
    }
    WCHAR *text = s.count ? malloc(MAX_LINE * sizeof(*text)) : NULL;
    if (s.count && !text) ok = FALSE;
    for (unsigned i = 0; ok && i < s.count; ++i) {
        unsigned long long seq = s.archived + i + 1;
        if (seq <= *newest) continue;
        if (!MultiByteToWideChar(CP_UTF8, 0, s.row[i], -1, text, MAX_LINE)) continue;
        display_line(text);
        *newest = seq;
        if (!sink(seq, text, context)) { ok = FALSE; break; }
    }
    free(text);
    free(s.data);
    return ok;
}

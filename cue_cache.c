#include "cue_cache.h"
#include "storage.h"
#include <cjson/cJSON.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strsafe.h>
#include <time.h>
#include <wchar.h>

#define CUE_CACHE_MAX_AGE (30LL * 24 * 60 * 60)
#define CUE_CACHE_MAX_BYTES (4 * 1024 * 1024)

static SRWLOCK cacheLock = SRWLOCK_INIT;
static WCHAR customPath[CUE_PATH_CAPACITY];

void cue_cache_set_path(const WCHAR *path)
{
    AcquireSRWLockExclusive(&cacheLock);
    if (path && path[0])
        StringCchCopyW(customPath, ARRAYSIZE(customPath), path);
    else
        customPath[0] = 0;
    ReleaseSRWLockExclusive(&cacheLock);
}

static BOOL cache_file_path(WCHAR out[CUE_PATH_CAPACITY], BOOL createDir)
{
    if (customPath[0])
        return SUCCEEDED(StringCchCopyW(out, CUE_PATH_CAPACITY, customPath));
    WCHAR dir[MAX_PATH];
    if (storage_data(dir)) return FALSE;
    if (createDir && !storage_secure_dir(dir)) return FALSE;
    return SUCCEEDED(StringCchPrintfW(out, CUE_PATH_CAPACITY, L"%s\\cue-cache.json", dir));
}

static BOOL path_exists_file(const WCHAR *path)
{
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static char *wide_to_utf8_alloc(const WCHAR *text)
{
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (size <= 0) return NULL;
    char *utf8 = malloc((size_t)size);
    if (utf8 && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, utf8, size, NULL, NULL)) {
        free(utf8);
        return NULL;
    }
    return utf8;
}

static BOOL utf8_to_wide_buf(const char *utf8, WCHAR *out, size_t capacity)
{
    if (!utf8 || !utf8[0]) return FALSE;
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (needed <= 0 || (size_t)needed > capacity) return FALSE;
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, out, (int)capacity) > 0;
}

static cJSON *load_cache_locked(const WCHAR *path, int64_t now, BOOL *dirty)
{
    *dirty = FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return cJSON_CreateArray();
    LARGE_INTEGER size;
    cJSON *root = NULL;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= CUE_CACHE_MAX_BYTES) {
        DWORD expected = (DWORD)size.QuadPart, read = 0;
        char *text = malloc((size_t)expected + 1);
        if (text) {
            if (ReadFile(file, text, expected, &read, NULL) && read == expected) {
                text[expected] = '\0';
                root = cJSON_Parse(text);
            }
            free(text);
        }
    }
    CloseHandle(file);

    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        *dirty = TRUE;
        return cJSON_CreateArray();
    }

    int count = cJSON_GetArraySize(root);
    for (int i = count - 1; i >= 0; --i) {
        cJSON *item = cJSON_GetArrayItem(root, i);
        const char *audio = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "audio"));
        const char *cue = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "cue"));
        cJSON *updated = cJSON_GetObjectItemCaseSensitive(item, "updated");
        BOOL expired = !audio || !audio[0] || !cue || !cue[0] || !cJSON_IsNumber(updated) ||
                       updated->valuedouble <= 0.0 ||
                       (now - (int64_t)updated->valuedouble) > CUE_CACHE_MAX_AGE ||
                       ((int64_t)updated->valuedouble - now) > 86400;
        if (expired) {
            cJSON_DeleteItemFromArray(root, i);
            *dirty = TRUE;
        }
    }
    return root;
}

static void save_cache_locked(const WCHAR *path, cJSON *root)
{
    char *json = cJSON_Print(root);
    if (!json) return;
    WCHAR temp[CUE_PATH_CAPACITY];
    if (FAILED(StringCchPrintfW(temp, ARRAYSIZE(temp), L"%s.tmp", path))) {
        cJSON_free(json);
        return;
    }
    DWORD access = customPath[0] ? GENERIC_WRITE : (GENERIC_WRITE | STORAGE_SECURE_ACCESS);
    HANDLE file = CreateFileW(temp, access, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        BOOL secured = customPath[0] ? TRUE : storage_secure_file(file);
        DWORD length = (DWORD)strlen(json), written = 0;
        BOOL ok = secured && WriteFile(file, json, length, &written, NULL) && written == length &&
                  FlushFileBuffers(file);
        CloseHandle(file);
        if (ok)
            MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        else
            DeleteFileW(temp);
    }
    cJSON_free(json);
}

static int find_entry_index(cJSON *root, const WCHAR *audio)
{
    int count = cJSON_GetArraySize(root);
    for (int i = 0; i < count; ++i) {
        cJSON *item = cJSON_GetArrayItem(root, i);
        const char *stored = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "audio"));
        WCHAR wide[CUE_PATH_CAPACITY];
        if (utf8_to_wide_buf(stored, wide, ARRAYSIZE(wide)) && !_wcsicmp(wide, audio))
            return i;
    }
    return -1;
}

BOOL cue_cache_get(const WCHAR *audio, WCHAR cue[CUE_PATH_CAPACITY])
{
    if (cue) cue[0] = 0;
    if (!audio || !audio[0]) return FALSE;
    WCHAR normalized[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(audio, normalized)) return FALSE;

    BOOL found = FALSE;
    AcquireSRWLockExclusive(&cacheLock);
    WCHAR path[CUE_PATH_CAPACITY];
    if (cache_file_path(path, FALSE)) {
        int64_t now = (int64_t)time(NULL);
        BOOL dirty = FALSE;
        cJSON *root = load_cache_locked(path, now, &dirty);
        if (root) {
            int index = find_entry_index(root, normalized);
            if (index >= 0) {
                cJSON *item = cJSON_GetArrayItem(root, index);
                const char *storedCue = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "cue"));
                WCHAR wideCue[CUE_PATH_CAPACITY];
                if (utf8_to_wide_buf(storedCue, wideCue, ARRAYSIZE(wideCue)) && path_exists_file(wideCue)) {
                    if (cue) StringCchCopyW(cue, CUE_PATH_CAPACITY, wideCue);
                    cJSON *updated = cJSON_GetObjectItemCaseSensitive(item, "updated");
                    if (!cJSON_IsNumber(updated) || now - (int64_t)updated->valuedouble >= 3600) {
                        cJSON_ReplaceItemInObjectCaseSensitive(item, "updated", cJSON_CreateNumber((double)now));
                        dirty = TRUE;
                    }
                    found = TRUE;
                } else {
                    cJSON_DeleteItemFromArray(root, index);
                    dirty = TRUE;
                }
            }
            if (dirty && cache_file_path(path, TRUE)) save_cache_locked(path, root);
            cJSON_Delete(root);
        }
    }
    ReleaseSRWLockExclusive(&cacheLock);
    return found;
}

void cue_cache_put(const WCHAR *audio, const WCHAR *cue)
{
    if (!audio || !audio[0] || !cue || !cue[0]) return;
    WCHAR normAudio[CUE_PATH_CAPACITY], normCue[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(audio, normAudio) || !cue_absolute_path(cue, normCue)) return;
    char *utf8Audio = wide_to_utf8_alloc(normAudio);
    char *utf8Cue = wide_to_utf8_alloc(normCue);
    if (!utf8Audio || !utf8Cue) {
        free(utf8Audio);
        free(utf8Cue);
        return;
    }

    AcquireSRWLockExclusive(&cacheLock);
    WCHAR path[CUE_PATH_CAPACITY];
    if (cache_file_path(path, TRUE)) {
        int64_t now = (int64_t)time(NULL);
        BOOL dirty = FALSE;
        cJSON *root = load_cache_locked(path, now, &dirty);
        if (root) {
            int index = find_entry_index(root, normAudio);
            if (index >= 0) cJSON_DeleteItemFromArray(root, index);
            cJSON *entry = cJSON_CreateObject();
            if (entry) {
                cJSON_AddStringToObject(entry, "audio", utf8Audio);
                cJSON_AddStringToObject(entry, "cue", utf8Cue);
                cJSON_AddNumberToObject(entry, "updated", (double)now);
                cJSON_AddItemToArray(root, entry);
                save_cache_locked(path, root);
            }
            cJSON_Delete(root);
        }
    }
    ReleaseSRWLockExclusive(&cacheLock);
    free(utf8Audio);
    free(utf8Cue);
}

void cue_cache_remove(const WCHAR *audio)
{
    if (!audio || !audio[0]) return;
    WCHAR normalized[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(audio, normalized)) return;

    AcquireSRWLockExclusive(&cacheLock);
    WCHAR path[CUE_PATH_CAPACITY];
    if (cache_file_path(path, FALSE)) {
        int64_t now = (int64_t)time(NULL);
        BOOL dirty = FALSE;
        cJSON *root = load_cache_locked(path, now, &dirty);
        if (root) {
            int index = find_entry_index(root, normalized);
            if (index >= 0) {
                cJSON_DeleteItemFromArray(root, index);
                dirty = TRUE;
            }
            if (dirty && cache_file_path(path, TRUE)) save_cache_locked(path, root);
            cJSON_Delete(root);
        }
    }
    ReleaseSRWLockExclusive(&cacheLock);
}

void cue_cache_prune(void)
{
    AcquireSRWLockExclusive(&cacheLock);
    WCHAR path[CUE_PATH_CAPACITY];
    if (cache_file_path(path, FALSE) && path_exists_file(path)) {
        int64_t now = (int64_t)time(NULL);
        BOOL dirty = FALSE;
        cJSON *root = load_cache_locked(path, now, &dirty);
        if (root) {
            if (dirty) save_cache_locked(path, root);
            cJSON_Delete(root);
        }
    }
    ReleaseSRWLockExclusive(&cacheLock);
}

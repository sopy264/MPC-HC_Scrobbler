#include "storage.h"
#include "media.h"
#include <cjson/cJSON.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

void media_close(MediaProbe *p)
{
    if (p->process) {
        if (WaitForSingleObject(p->process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(p->process, 1);
            WaitForSingleObject(p->process, 1000);
        }
        CloseHandle(p->process);
    }
    if (p->output[0]) DeleteFileW(p->output);
    *p = (MediaProbe){0};
}

// Only drive-rooted and UNC paths qualify; a relative setting is ignored.
static BOOL absolute_path(const WCHAR *path)
{
    if (!path[0]) return FALSE;
    if (path[0] == L'\\' && path[1] == L'\\') return TRUE;
    return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

// A candidate must be a regular file carrying the MZ header.
static BOOL usable_binary(const WCHAR *path)
{
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) return FALSE;
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    char signature[2];
    DWORD read = 0;
    BOOL ok = ReadFile(file, signature, sizeof(signature), &read, NULL) && read == (DWORD)sizeof(signature) &&
              signature[0] == 'M' && signature[1] == 'Z';
    CloseHandle(file);
    return ok;
}

/* Resolve ffprobe.exe without consulting the ambient PATH.
   Order: the FfprobePath setting, the EXE directory, then machine-wide Program Files.
   Returns TRUE and fills out[] when a usable ffprobe.exe was found. */
static BOOL ffprobe_path(WCHAR *out, size_t chars)
{
    WCHAR candidate[MAX_PATH], exe[MAX_PATH], root[MAX_PATH];

    DWORD size = sizeof(candidate);
    if (setting_read(L"FfprobePath", REG_SZ, candidate, &size) == ERROR_SUCCESS && candidate[0] &&
        absolute_path(candidate) && usable_binary(candidate))
        return StringCchCopyW(out, chars, candidate) == S_OK;

    DWORD length = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (length && length < ARRAYSIZE(exe)) {
        WCHAR *end = wcsrchr(exe, L'\\');
        if (end) {
            end[1] = 0;
            if (SUCCEEDED(StringCchPrintfW(candidate, ARRAYSIZE(candidate), L"%sffprobe.exe", exe)) &&
                usable_binary(candidate))
                return StringCchCopyW(out, chars, candidate) == S_OK;
        }
    }

    static const WCHAR *roots[] = {L"ProgramFiles", L"ProgramFiles(x86)"};
    for (size_t i = 0; i < ARRAYSIZE(roots); ++i) {
        DWORD n = GetEnvironmentVariableW(roots[i], root, ARRAYSIZE(root));
        if (!n || n >= ARRAYSIZE(root)) continue;
        if (FAILED(StringCchPrintfW(candidate, ARRAYSIZE(candidate), L"%s\\ffmpeg\\bin\\ffprobe.exe", root)))
            continue;
        if (usable_binary(candidate)) return StringCchCopyW(out, chars, candidate) == S_OK;
    }
    return FALSE;
}

void media_start(MediaProbe *p, const WCHAR *file)
{
    media_close(p);
    p->error = UI_media_read_failed;
    size_t length = wcslen(file);
    if (!length || wcschr(file, L'"') ||
        !((length >= 3 && file[1] == L':' && file[2] == L'\\') ||
          (length >= 2 && !wcsncmp(file, L"\\\\", 2)))) return;
    WCHAR exe[1024], temp[MAX_PATH], command[4096];
    if (!ffprobe_path(exe, ARRAYSIZE(exe))) { p->error = UI_ffprobe_not_found; return; }
    if (storage_temp(temp) || !GetTempFileNameW(temp, L"mpc", 0, p->output)) return;
    if (FAILED(StringCchPrintfW(command, ARRAYSIZE(command),
        L"ffprobe -v error -protocol_whitelist file -show_entries "
        L"stream=codec_type:stream_disposition=attached_pic,timed_thumbnails,still_image:"
        L"format_tags=album:stream_tags=album -of json -o \"%s\" -i \"%s\"", p->output, file))) {
        DeleteFileW(p->output);
        p->output[0] = 0;
        return;
    }
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        p->process = pi.hProcess;
        p->deadline = GetTickCount64() + 15000;
        p->error = UI_media_reading;
    } else {
        DeleteFileW(p->output);
        p->output[0] = 0;
    }
}

static const char *album_tag(cJSON *section)
{
    cJSON *tags = cJSON_GetObjectItem(section, "tags");
    return cJSON_GetStringValue(cJSON_GetObjectItem(tags, "album"));
}

static BOOL flag(cJSON *item, const char *name)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItem(item, name)) == 1;
}

static void parse(MediaProbe *p, Song *song, cJSON *root)
{
    cJSON *streams = cJSON_GetObjectItem(root, "streams"), *stream;
    if (!cJSON_IsArray(streams) || !cJSON_GetArraySize(streams)) return;
    BOOL audio = FALSE, video = FALSE;
    const char *album = album_tag(cJSON_GetObjectItem(root, "format"));
    cJSON_ArrayForEach(stream, streams) {
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(stream, "codec_type"));
        if (!type) return;
        if (!strcmp(type, "audio")) {
            audio = TRUE;
            if (!album || !*album) album = album_tag(stream);
        } else if (!strcmp(type, "video")) {
            cJSON *d = cJSON_GetObjectItem(stream, "disposition");
            if (!flag(d,"attached_pic") && !flag(d,"timed_thumbnails") && !flag(d,"still_image")) video = TRUE;
        }
    }
    p->kind = audio && !video ? MEDIA_AUDIO : MEDIA_OTHER;
    if (p->kind == MEDIA_OTHER) { p->error = UI_media_not_audio; return; }
    if (!album || !*album) { p->error = UI_album_tag_missing; return; }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, album, -1, song->album, ARRAYSIZE(song->album)))
        p->error = UI_none;
    else { song->album[0] = 0; p->error = UI_album_read_failed; }
}

void media_poll(MediaProbe *p, Song *song)
{
    if (!p->process) return;
    if (WaitForSingleObject(p->process, 0) == WAIT_TIMEOUT) {
        if (GetTickCount64() < p->deadline) return;
        media_close(p);
        p->error = UI_media_probe_timeout;
        return;
    }
    DWORD code;
    BOOL ok = GetExitCodeProcess(p->process, &code) && !code;
    FILE *input = ok ? _wfopen(p->output, L"rb") : NULL;
    p->error = UI_media_read_failed;
    if (input) {
        long length = -1;
        if (!fseek(input, 0, SEEK_END)) length = ftell(input);
        rewind(input);
        if (length > 0 && length <= 1024 * 1024) {
            char *data = calloc((size_t)length + 1, 1);
            if (data && fread(data, 1, length, input) == (size_t)length) {
                cJSON *root = cJSON_Parse(data);
                parse(p, song, root);
                cJSON_Delete(root);
            }
            free(data);
        }
        fclose(input);
    }
    CloseHandle(p->process);
    p->process = NULL;
    DeleteFileW(p->output);
    p->output[0] = 0;
}

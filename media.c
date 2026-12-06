#include "storage.h"
#include "media.h"
#include <cjson/cJSON.h>
#include <strsafe.h>
#include <stdio.h>
#include <stddef.h>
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

// A path is accepted only when it is rooted on a drive or a UNC share.
static BOOL rooted_path(const WCHAR *path)
{
    if (!path[0]) return FALSE;
    if (path[0] == L'\\' && path[1] == L'\\') return TRUE;
    return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

static BOOL read_at(HANDLE file, LONGLONG offset, void *data, DWORD size)
{
    LARGE_INTEGER position;
    position.QuadPart = offset;
    DWORD bytes;
    return SetFilePointerEx(file, position, NULL, FILE_BEGIN) &&
           ReadFile(file, data, size, &bytes, NULL) && bytes == size;
}

static BOOL executable_pe(HANDLE file)
{
    LARGE_INTEGER length;
    IMAGE_DOS_HEADER dos;
    if (!GetFileSizeEx(file, &length) || !read_at(file, 0, &dos, sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < (LONG)sizeof(dos)) return FALSE;

    DWORD signature;
    IMAGE_FILE_HEADER header;
    LONGLONG offset = dos.e_lfanew;
    if (!read_at(file, offset, &signature, sizeof(signature)) || signature != IMAGE_NT_SIGNATURE ||
        !read_at(file, offset + sizeof(signature), &header, sizeof(header)) ||
        !(header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) || (header.Characteristics & IMAGE_FILE_DLL) ||
        !header.NumberOfSections || header.NumberOfSections > 96) return FALSE;

    offset += sizeof(signature) + sizeof(header);
    WORD magic;
    if (!read_at(file, offset, &magic, sizeof(magic))) return FALSE;
    size_t minimum;
    if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) minimum = offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory);
    else if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) minimum = offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
    else return FALSE;
    return header.SizeOfOptionalHeader >= minimum &&
           offset + (LONGLONG)header.SizeOfOptionalHeader +
               (LONGLONG)header.NumberOfSections * (LONGLONG)sizeof(IMAGE_SECTION_HEADER)
               <= length.QuadPart;
}

static HANDLE open_probe(const WCHAR *path, WCHAR resolved[1024])
{
    if (!rooted_path(path)) return NULL;
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return NULL;
    BY_HANDLE_FILE_INFORMATION info;
    DWORD length=GetFinalPathNameByHandleW(file,resolved,1024,FILE_NAME_NORMALIZED);
    const WCHAR *name=length && length<1024 ? wcsrchr(resolved,L'\\') : NULL;
    if (name && !_wcsicmp(name+1,L"ffprobe.exe") && GetFileInformationByHandle(file,&info) &&
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && executable_pe(file)) return file;
    CloseHandle(file);
    return NULL;
}

// Validates a path the user picked. UI_ffprobe_invalid_path means the file is
// not a usable ffprobe.exe, as opposed to UI_ffprobe_not_found which means no
// probe program could be located at all.
UiString media_check_path(const WCHAR *path)
{
    WCHAR resolved[1024];
    HANDLE file=open_probe(path,resolved);
    if (!file) return UI_ffprobe_invalid_path;
    CloseHandle(file);
    return UI_none;
}

static HANDLE ffprobe_path(WCHAR resolved[1024])
{
    WCHAR path[MAX_PATH];
    DWORD size=sizeof(path);
    if (setting_read(L"FfprobePath",REG_SZ,path,&size)==ERROR_SUCCESS && path[0])
        return open_probe(path,resolved);

    WCHAR *paths=NULL;
    size_t chars;
    if (_wdupenv_s(&paths,&chars,L"PATH") || !paths) return NULL;
    HANDLE file=NULL;
    WCHAR *context=NULL;
    for (WCHAR *dir=wcstok_s(paths,L";",&context); dir; dir=wcstok_s(NULL,L";",&context)) {
        size_t n=wcslen(dir);
        if (n>=2 && dir[0]==L'"' && dir[n-1]==L'"') { dir[n-1]=0; ++dir; }
        // Only drive rooted entries are considered; a network share on the path
        // would make the probe depend on a remote file system.
        if (!rooted_path(dir) || dir[1]!=L':') continue;
        if (SUCCEEDED(StringCchPrintfW(path,ARRAYSIZE(path),L"%s\\ffprobe.exe",dir))) {
            file=open_probe(path,resolved);
            if (file) break;
        }
    }
    free(paths);
    return file;
}

void media_start(MediaProbe *p, const WCHAR *file)
{
    media_close(p);
    p->error = UI_media_read_failed;
    // The path is quoted into the ffprobe command line, so a quote in it would
    // break out of the argument.
    if (!rooted_path(file) || wcschr(file, L'"')) return;
    WCHAR exe[1024], temp[MAX_PATH], command[4096];
    HANDLE executable=ffprobe_path(exe);
    if (!executable) { p->error=UI_ffprobe_not_found; return; }
    if (storage_temp(temp) || !GetTempFileNameW(temp, L"mpc", 0, p->output)) { CloseHandle(executable); return; }
    if (FAILED(StringCchPrintfW(command, ARRAYSIZE(command),
        L"ffprobe -v error -protocol_whitelist file -show_entries "
        L"stream=codec_type:stream_disposition=attached_pic,timed_thumbnails,still_image:"
        L"format_tags=album:stream_tags=album -of json -o \"%s\" -i \"%s\"", p->output, file))) {
        CloseHandle(executable);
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
    CloseHandle(executable);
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

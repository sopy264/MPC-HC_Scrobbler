#include "cue_sheet.h"
#include <libcue.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strsafe.h>
#include <wchar.h>

static const WCHAR *filename_part(const WCHAR *path)
{
    const WCHAR *name = path;
    for (; *path; ++path)
        if (*path == L'\\' || *path == L'/') name = path + 1;
    return name;
}

BOOL cue_sheet_path(const WCHAR *path)
{
    const WCHAR *ext = wcsrchr(filename_part(path), L'.');
    return ext && !_wcsicmp(ext, L".cue");
}

BOOL cue_absolute_path(const WCHAR *path, WCHAR out[CUE_PATH_CAPACITY])
{
    if (!(path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) &&
        !(path[0] == L'\\' && path[1] == L'\\')) return FALSE;
    DWORD length = GetFullPathNameW(path, CUE_PATH_CAPACITY, out, NULL);
    return length && length < CUE_PATH_CAPACITY;
}

static char *read_bytes(const WCHAR *path, int *length)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    char *bytes = NULL;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 1024 * 1024) {
        DWORD read, expected = (DWORD)size.QuadPart;
        bytes = malloc(expected);
        if (bytes && (!ReadFile(file, bytes, expected, &read, NULL) || read != expected)) {
            free(bytes);
            bytes = NULL;
        }
        if (bytes) *length = (int)expected;
    }
    CloseHandle(file);
    return bytes;
}

static char *wide_to_utf8(const WCHAR *wide, int count)
{
    if (count <= 0 || wmemchr(wide, 0, count)) return NULL;
    int size = WideCharToMultiByte(CP_UTF8, 0, wide, count, NULL, 0, NULL, NULL);
    if (size <= 0) return NULL;
    char *utf8 = malloc((size_t)size + 2);
    if (!utf8) return NULL;
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, count, utf8, size, NULL, NULL)) {
        free(utf8);
        return NULL;
    }
    utf8[size] = '\n';
    utf8[size + 1] = '\0';
    return utf8;
}

static char *decode_code_page(const char *bytes, int length, UINT codePage, DWORD flags)
{
    int count = MultiByteToWideChar(codePage, flags, bytes, length, NULL, 0);
    if (count <= 0) return NULL;
    WCHAR *wide = malloc((size_t)count * sizeof(*wide));
    if (!wide) return NULL;
    char *utf8 = MultiByteToWideChar(codePage, flags, bytes, length, wide, count) ?
                 wide_to_utf8(wide, count) : NULL;
    free(wide);
    return utf8;
}

// Mirrors MPC-HC's CTextFile(CTextFile::UTF8) with SetFallbackEncoding(CTextFile::ANSI):
// detect UTF-16 LE/BE or UTF-8 BOM (including a duplicate BOM), otherwise try strict UTF-8
// and fall back to the system ANSI code page (CP_ACP).
static char *normalize_utf8(const char *bytes, int length, UINT *codePage)
{
    const unsigned char *prefix = (const unsigned char *)bytes;
    BOOL hasBom = FALSE;
    *codePage = 0;

    if (length >= 2 && prefix[0] == 0xff && prefix[1] == 0xfe) {
        bytes += 2;
        length -= 2;
        *codePage = 1200;
        hasBom = TRUE;
    } else if (length >= 2 && prefix[0] == 0xfe && prefix[1] == 0xff) {
        bytes += 2;
        length -= 2;
        *codePage = 1201;
        hasBom = TRUE;
    } else if (length >= 3 && prefix[0] == 0xef && prefix[1] == 0xbb && prefix[2] == 0xbf) {
        bytes += 3;
        length -= 3;
        *codePage = CP_UTF8;
        hasBom = TRUE;
    }

    if (hasBom) {
        prefix = (const unsigned char *)bytes;
        if (*codePage == CP_UTF8 && length >= 3 &&
            prefix[0] == 0xef && prefix[1] == 0xbb && prefix[2] == 0xbf) {
            bytes += 3;
            length -= 3;
        } else if ((*codePage == 1200 || *codePage == 1201) && length >= 2 &&
                   ((prefix[0] == 0xff && prefix[1] == 0xfe) ||
                    (prefix[0] == 0xfe && prefix[1] == 0xff))) {
            bytes += 2;
            length -= 2;
        }
    }

    if (*codePage == 1200 || *codePage == 1201) {
        if (length < 2 || length % 2) return NULL;
        int count = length / 2;
        WCHAR *wide = malloc((size_t)count * sizeof(*wide));
        if (!wide) return NULL;
        prefix = (const unsigned char *)bytes;
        int low = *codePage == 1200 ? 0 : 1;
        for (int i = 0; i < count; ++i, prefix += 2)
            wide[i] = (WCHAR)(prefix[low] | (prefix[1 - low] << 8));
        char *utf8 = wide_to_utf8(wide, count);
        free(wide);
        return utf8;
    }

    if (length <= 0 || memchr(bytes, 0, length)) return NULL;

    // A confirmed UTF-8 BOM stays UTF-8 even if the file contains damaged bytes.
    if (hasBom) return decode_code_page(bytes, length, CP_UTF8, 0);

    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, length, NULL, 0) > 0) {
        *codePage = CP_UTF8;
        char *utf8 = malloc((size_t)length + 2);
        if (!utf8) return NULL;
        memcpy(utf8, bytes, (size_t)length);
        utf8[length] = '\n';
        utf8[length + 1] = '\0';
        return utf8;
    }

    *codePage = GetACP();
    return decode_code_page(bytes, length, CP_ACP, 0);
}

static void read_text(const Cdtext *tags, enum Pti field, WCHAR out[512])
{
    const char *text = tags ? cue_cdtext_get(field, tags) : NULL;
    if (!text || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out, 512)) {
        out[0] = 0;
        return;
    }
    WCHAR *start = out;
    while (*start == L' ' || *start == L'\t' || *start == L'\r' || *start == L'\n') ++start;
    size_t len = wcslen(start);
    while (len && (start[len - 1] == L' ' || start[len - 1] == L'\t' ||
                   start[len - 1] == L'\r' || start[len - 1] == L'\n'))
        --len;
    if (start != out) memmove(out, start, len * sizeof(WCHAR));
    out[len] = 0;
}

static BOOL read_media_path(const char *file, const WCHAR *cue, WCHAR out[CUE_PATH_CAPACITY])
{
    WCHAR decoded[CUE_PATH_CAPACITY], joined[CUE_PATH_CAPACITY];
    if (!file || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, file, -1, decoded, ARRAYSIZE(decoded)))
        return FALSE;
    if (cue_absolute_path(decoded, out)) return TRUE;
    if (decoded[0] == L'\\' || decoded[0] == L'/' || wcschr(decoded, L':')) return FALSE;
    int directory = (int)(filename_part(cue) - cue);
    if (FAILED(StringCchPrintfW(joined, ARRAYSIZE(joined), L"%.*s%s", directory, cue, decoded))) return FALSE;
    return cue_absolute_path(joined, out);
}

static CueSheet *read_tracks(const Cd *cd, const WCHAR *path, UINT codePage)
{
    int count = cd_get_ntrack(cd);
    if (count < 1 || count > 99) return NULL;
    CueSheet *sheet = calloc(1, sizeof(*sheet) + (size_t)count * sizeof(CueTrack));
    if (!sheet) return NULL;
    sheet->codePage = codePage;
    const Cdtext *album = cd_get_cdtext(cd);
    read_text(album, PTI_TITLE, sheet->album);
    read_text(album, PTI_PERFORMER, sheet->artist);
    for (int number = 1; number <= count; ++number) {
        Track *track = cd_get_track(cd, number);
        if (!track || track_get_mode(track) != MODE_AUDIO) continue;
        long start = track_get_start(track);
        CueTrack *item = &sheet->tracks[sheet->count];
        if (start < 0 || !read_media_path(track_get_filename(track), path, item->file)) continue;
        item->number = number;
        item->startFrame = start;
        const Cdtext *tags = track_get_cdtext(track);
        read_text(tags, PTI_TITLE, item->title);
        read_text(tags, PTI_PERFORMER, item->artist);
        ++sheet->count;
    }
    if (sheet->count) return sheet;
    free(sheet);
    return NULL;
}

static CueSheet *parse_utf8(char *utf8, const WCHAR *path, UINT codePage)
{
    Cd *cd = cue_parse_string(utf8);
    CueSheet *sheet = cd ? read_tracks(cd, path, codePage) : NULL;
    if (cd) cd_delete(cd);
    free(utf8);
    return sheet;
}

static CueSheet *parse_cue_bytes(const char *bytes, int length,
                                 const WCHAR *path, CueReadResult *result)
{
    UINT codePage = 0;
    *result = CUE_READ_ENCODING;
    char *utf8 = normalize_utf8(bytes, length, &codePage);
    if (!utf8) return NULL;
    *result = CUE_READ_TRACKS;
    return parse_utf8(utf8, path, codePage);
}

CueSheet *cue_read(const WCHAR *path, CueReadResult *result)
{
    CueReadResult status = CUE_READ_FILE;
    if (!result) result = &status;
    *result = CUE_READ_FILE;
    WCHAR absolute[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(path, absolute)) return NULL;
    CueSheet *sheet = NULL;
    int length;
    char *bytes = read_bytes(absolute, &length);
    if (bytes) {
        sheet = parse_cue_bytes(bytes, length, absolute, result);
        free(bytes);
    }
    if (sheet) *result = CUE_READ_OK;
    return sheet;
}

static BOOL file_exists(const WCHAR *path)
{
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static size_t stem_length(const WCHAR *name)
{
    const WCHAR *dot = wcsrchr(name, L'.');
    return dot && dot > name ? (size_t)(dot - name) : wcslen(name);
}

static BOOL same_directory(const WCHAR *a, const WCHAR *b)
{
    size_t lenA = (size_t)(filename_part(a) - a);
    size_t lenB = (size_t)(filename_part(b) - b);
    return lenA == lenB && !_wcsnicmp(a, b, lenA);
}

static BOOL same_stem(const WCHAR *a, const WCHAR *b)
{
    const WCHAR *nameA = filename_part(a), *nameB = filename_part(b);
    size_t lenA = stem_length(nameA), lenB = stem_length(nameB);
    return lenA && lenA == lenB && !_wcsnicmp(nameA, nameB, lenA);
}

static int track_match_rank(const WCHAR *trackFile, const WCHAR *media)
{
    if (!_wcsicmp(trackFile, media)) return 3;
    if (same_directory(trackFile, media) && same_stem(trackFile, media)) return 2;
    if ((!_wcsicmp(filename_part(trackFile), filename_part(media)) || same_stem(trackFile, media)) &&
        !file_exists(trackFile))
        return 1;
    return 0;
}

static int sheet_match_rank(const CueSheet *sheet, const WCHAR *media)
{
    int best = 0;
    for (int i = 0; i < sheet->count; ++i) {
        int rank = track_match_rank(sheet->tracks[i].file, media);
        if (rank > best) best = rank;
        if (best == 3) break;
    }
    return best;
}

BOOL cue_matches_media(const CueSheet *sheet, const WCHAR *media)
{
    if (!sheet || !media || !media[0]) return FALSE;
    WCHAR normalized[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(media, normalized)) return FALSE;
    return sheet_match_rank(sheet, normalized) > 0;
}

typedef struct {
    const WCHAR *media;
    const WCHAR *skipA;
    const WCHAR *skipB;
    CueSheet *best;
    WCHAR bestPath[CUE_PATH_CAPACITY];
    int bestRank;
} CueSearch;

static BOOL consider_cue_file(CueSearch *search, const WCHAR *candidate)
{
    if ((search->skipA && !_wcsicmp(candidate, search->skipA)) ||
        (search->skipB && !_wcsicmp(candidate, search->skipB)) ||
        !file_exists(candidate))
        return FALSE;
    CueSheet *sheet = cue_read(candidate, NULL);
    if (!sheet) return FALSE;
    int rank = sheet_match_rank(sheet, search->media);
    if (rank > search->bestRank) {
        free(search->best);
        search->best = sheet;
        search->bestRank = rank;
        StringCchCopyW(search->bestPath, ARRAYSIZE(search->bestPath), candidate);
        return rank == 3;
    }
    free(sheet);
    return FALSE;
}

static BOOL scan_directory_cues(CueSearch *search, const WCHAR *dir)
{
    WCHAR pattern[CUE_PATH_CAPACITY], candidate[CUE_PATH_CAPACITY];
    size_t len = wcslen(dir);
    if (!len || len + 7 >= ARRAYSIZE(pattern)) return FALSE;
    const WCHAR *sep = (dir[len - 1] == L'\\' || dir[len - 1] == L'/') ? L"" : L"\\";
    if (FAILED(StringCchPrintfW(pattern, ARRAYSIZE(pattern), L"%s%s*.cue", dir, sep))) return FALSE;
    WIN32_FIND_DATAW entry;
    HANDLE find = FindFirstFileW(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE) return FALSE;
    BOOL exact = FALSE;
    do {
        if ((entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !cue_sheet_path(entry.cFileName))
            continue;
        if (SUCCEEDED(StringCchPrintfW(candidate, ARRAYSIZE(candidate), L"%s%s%s", dir, sep, entry.cFileName)) &&
            consider_cue_file(search, candidate)) {
            exact = TRUE;
            break;
        }
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    return exact;
}

static BOOL is_root_directory(const WCHAR *dir)
{
    size_t len = wcslen(dir);
    if (len == 3 && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/')) return TRUE;
    if (len >= 2 && dir[0] == L'\\' && dir[1] == L'\\') {
        const WCHAR *serverEnd = wcschr(dir + 2, L'\\');
        if (!serverEnd) return TRUE;
        const WCHAR *shareEnd = wcschr(serverEnd + 1, L'\\');
        return !shareEnd || !shareEnd[1];
    }
    return FALSE;
}

static BOOL parent_directory(const WCHAR *dir, WCHAR out[CUE_PATH_CAPACITY])
{
    if (is_root_directory(dir)) return FALSE;
    if (FAILED(StringCchCopyW(out, CUE_PATH_CAPACITY, dir))) return FALSE;
    size_t len = wcslen(out);
    while (len > 3 && (out[len - 1] == L'\\' || out[len - 1] == L'/')) out[--len] = 0;
    WCHAR *slash = wcsrchr(out, L'\\');
    if (!slash) return FALSE;
    if (slash == out + 2 && out[1] == L':') {
        slash[1] = 0;
    } else {
        *slash = 0;
        if (out[0] == L'\\' && out[1] == L'\\' && !wcschr(out + 2, L'\\')) return FALSE;
    }
    return TRUE;
}

typedef struct {
    WCHAR path[CUE_PATH_CAPACITY];
    int depth;
} DirNode;

static BOOL search_inward(CueSearch *search, const WCHAR *baseDir, int maxDepth, int maxDirs)
{
    DirNode *queue = calloc((size_t)maxDirs, sizeof(*queue));
    if (!queue) return FALSE;
    int head = 0, tail = 0;
    StringCchCopyW(queue[tail].path, ARRAYSIZE(queue[tail].path), baseDir);
    queue[tail++].depth = 0;
    BOOL exact = FALSE;

    while (head < tail && !exact) {
        DirNode current = queue[head++];
        if (current.depth > 0 && scan_directory_cues(search, current.path)) {
            exact = TRUE;
            break;
        }
        if (current.depth >= maxDepth) continue;
        WCHAR pattern[CUE_PATH_CAPACITY];
        size_t len = wcslen(current.path);
        const WCHAR *sep = (len && (current.path[len - 1] == L'\\' || current.path[len - 1] == L'/')) ? L"" : L"\\";
        if (FAILED(StringCchPrintfW(pattern, ARRAYSIZE(pattern), L"%s%s*", current.path, sep))) continue;
        WIN32_FIND_DATAW entry;
        HANDLE find = FindFirstFileW(pattern, &entry);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            if (tail >= maxDirs) break;
            if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                !wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L".."))
                continue;
            if (SUCCEEDED(StringCchPrintfW(queue[tail].path, ARRAYSIZE(queue[tail].path),
                                           L"%s%s%s", current.path, sep, entry.cFileName))) {
                queue[tail].depth = current.depth + 1;
                ++tail;
            }
        } while (FindNextFileW(find, &entry));
        FindClose(find);
    }
    free(queue);
    return exact;
}

static BOOL search_sibling_dirs(CueSearch *search, const WCHAR *parentDir, const WCHAR *skipChild, int maxDirs)
{
    if (is_root_directory(parentDir)) return FALSE;
    WCHAR pattern[CUE_PATH_CAPACITY], child[CUE_PATH_CAPACITY];
    size_t len = wcslen(parentDir);
    const WCHAR *sep = (len && (parentDir[len - 1] == L'\\' || parentDir[len - 1] == L'/')) ? L"" : L"\\";
    if (FAILED(StringCchPrintfW(pattern, ARRAYSIZE(pattern), L"%s%s*", parentDir, sep))) return FALSE;
    WIN32_FIND_DATAW entry;
    HANDLE find = FindFirstFileW(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE) return FALSE;
    BOOL exact = FALSE;
    int visited = 0;
    do {
        if (visited >= maxDirs) break;
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L".."))
            continue;
        if (FAILED(StringCchPrintfW(child, ARRAYSIZE(child), L"%s%s%s", parentDir, sep, entry.cFileName))) continue;
        if (skipChild && !_wcsicmp(child, skipChild)) continue;
        ++visited;
        if (scan_directory_cues(search, child)) {
            exact = TRUE;
            break;
        }
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    return exact;
}

CueSheet *cue_find_for_media(const WCHAR *media, WCHAR cuePath[CUE_PATH_CAPACITY])
{
    if (cuePath) cuePath[0] = 0;
    if (!media || !media[0]) return NULL;
    WCHAR normalized[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(media, normalized)) return NULL;

    const WCHAR *name = filename_part(normalized);
    size_t dirLen = (size_t)(name - normalized);
    WCHAR baseDir[CUE_PATH_CAPACITY];
    if (!dirLen || dirLen >= ARRAYSIZE(baseDir)) return NULL;
    if (FAILED(StringCchCopyNW(baseDir, ARRAYSIZE(baseDir), normalized, dirLen))) return NULL;
    if (dirLen > 3 && (baseDir[dirLen - 1] == L'\\' || baseDir[dirLen - 1] == L'/'))
        baseDir[dirLen - 1] = 0;

    WCHAR sameStemCue[CUE_PATH_CAPACITY] = L"", appendedCue[CUE_PATH_CAPACITY] = L"";
    size_t stem = stem_length(name);
    if (stem) StringCchPrintfW(sameStemCue, ARRAYSIZE(sameStemCue), L"%.*s%.*s.cue",
                               (int)dirLen, normalized, (int)stem, name);
    StringCchPrintfW(appendedCue, ARRAYSIZE(appendedCue), L"%s.cue", normalized);

    CueSearch search = {.media = normalized};

    // 1. Direct same-stem .cue (e.g. album.flac -> album.cue) and appended .cue (album.flac.cue).
    if (sameStemCue[0] && consider_cue_file(&search, sameStemCue) && search.best) goto done;
    if (appendedCue[0] && _wcsicmp(appendedCue, sameStemCue) &&
        consider_cue_file(&search, appendedCue) && search.best) goto done;
    if (search.best && search.bestRank >= 2) goto done;

    // 2. Other .cue files in the same directory.
    search.skipA = sameStemCue[0] ? sameStemCue : NULL;
    search.skipB = appendedCue[0] ? appendedCue : NULL;
    if (scan_directory_cues(&search, baseDir)) goto done;

    // 3. Up to 3 levels inward (subdirectories of the media folder).
    if (search_inward(&search, baseDir, 3, 256)) goto done;

    // 4. Up to 3 levels outward (parent folders, plus sibling folders at parent level 1).
    WCHAR current[CUE_PATH_CAPACITY], parent[CUE_PATH_CAPACITY];
    StringCchCopyW(current, ARRAYSIZE(current), baseDir);
    for (int level = 1; level <= 3 && parent_directory(current, parent); ++level) {
        if (scan_directory_cues(&search, parent)) goto done;
        if (level == 1 && search_sibling_dirs(&search, parent, baseDir, 64)) goto done;
        StringCchCopyW(current, ARRAYSIZE(current), parent);
    }

done:
    if (search.best && cuePath)
        StringCchCopyW(cuePath, CUE_PATH_CAPACITY, search.bestPath);
    return search.best;
}

const CueTrack *cue_track_at(const CueSheet *sheet, const WCHAR *media, double position,
                             double mediaDuration, double *elapsed, double *length)
{
    if (!sheet || !media || !media[0]) return NULL;
    WCHAR normalized[CUE_PATH_CAPACITY];
    if (!cue_absolute_path(media, normalized)) return NULL;
    int targetRank = sheet_match_rank(sheet, normalized);
    if (!targetRank) return NULL;

    const CueTrack *first = NULL;
    const CueTrack *current = NULL;
    const CueTrack *next = NULL;
    for (int i = 0; i < sheet->count; ++i) {
        const CueTrack *track = &sheet->tracks[i];
        if (track_match_rank(track->file, normalized) < targetRank) continue;
        if (!first || track->startFrame < first->startFrame) first = track;
        // The player rounds its position to milliseconds, while a CUE uses CD frames.
        if (track->startFrame / 75.0 <= position + 0.0005) {
            if (!current || track->startFrame > current->startFrame) current = track;
        } else if (!next || track->startFrame < next->startFrame) next = track;
    }
    if (!current && first && position >= 0.0 && position < first->startFrame / 75.0) {
        current = first;
        next = NULL;
        for (int i = 0; i < sheet->count; ++i) {
            const CueTrack *track = &sheet->tracks[i];
            if (track_match_rank(track->file, normalized) < targetRank) continue;
            if (track->startFrame > current->startFrame &&
                (!next || track->startFrame < next->startFrame))
                next = track;
        }
    }
    if (!current) return NULL;
    double start = current->startFrame / 75.0;
    double end = next ? next->startFrame / 75.0 : mediaDuration;
    *elapsed = max(0.0, position - start);
    *length = end > start ? end - start : 0.0;
    if (*length > 0.0 && *elapsed > *length) *elapsed = *length;
    return current;
}

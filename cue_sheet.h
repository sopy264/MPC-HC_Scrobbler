#pragma once
#include <windows.h>

#define CUE_PATH_CAPACITY 1024

typedef struct {
    WCHAR file[CUE_PATH_CAPACITY];
    WCHAR title[512], artist[512];
    long startFrame;
    int number;
} CueTrack;

typedef struct {
    WCHAR album[512], artist[512];
    UINT codePage;
    int count;
    CueTrack tracks[];
} CueSheet;

typedef enum {
    CUE_READ_OK, CUE_READ_FILE, CUE_READ_ENCODING, CUE_READ_TRACKS
} CueReadResult;

// Follows MPC-HC's CTextFile decoding: UTF-16/UTF-8 BOM, UTF-8, then CP_ACP fallback.
CueSheet *cue_read(const WCHAR *path, CueReadResult *result);
// Returns TRUE when the parsed CUE sheet references the given audio file.
BOOL cue_matches_media(const CueSheet *sheet, const WCHAR *media);
// Finds and parses the CUE sheet matching media: first same-stem .cue in the same
// folder, then other .cue files up to 3 levels inward and 3 levels outward.
CueSheet *cue_find_for_media(const WCHAR *media, WCHAR cuePath[CUE_PATH_CAPACITY]);
const CueTrack *cue_track_at(const CueSheet *sheet, const WCHAR *media, double position,
                             double mediaDuration, double *elapsed, double *length);
BOOL cue_absolute_path(const WCHAR *path, WCHAR out[CUE_PATH_CAPACITY]);
BOOL cue_sheet_path(const WCHAR *path);

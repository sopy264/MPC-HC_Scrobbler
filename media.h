#pragma once
#include "listenbrainz.h"
#include "language.h"

enum MediaKind { MEDIA_UNKNOWN, MEDIA_AUDIO, MEDIA_OTHER, MEDIA_AMBIGUOUS };
typedef struct {
    HANDLE process;
    WCHAR output[MAX_PATH];
    ULONGLONG deadline;
    enum MediaKind kind;
    UiString error;
} MediaProbe;

void media_start(MediaProbe *probe, const WCHAR *file);
UiString media_check_path(const WCHAR *path);
void media_poll(MediaProbe *probe, Song *song);
void media_close(MediaProbe *probe);

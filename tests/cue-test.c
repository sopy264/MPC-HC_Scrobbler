#include "../cue_sheet.h"
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2) {
        fwprintf(stderr, L"Usage: cue-test.exe CUE_PATH\n");
        return 2;
    }
    CueReadResult result;
    CueSheet *sheet = cue_read(argv[1], &result);
    if (!sheet) {
        const WCHAR *messages[] = {
            L"Unknown CUE read error.",
            L"Could not read the CUE file. Check the path and whether the file is empty.",
            L"Could not decode the CUE file.",
            L"libcue found no usable audio tracks with a FILE and INDEX 01."
        };
        fwprintf(stderr, L"%ls\n", messages[result]);
        return 1;
    }
    _setmode(_fileno(stdout), _O_U8TEXT);
    wprintf(L"Code page %u, %d audio tracks\nAlbum: %ls\nPerformer: %ls\n",
            sheet->codePage, sheet->count, sheet->album, sheet->artist);
    for (int i = 0; i < sheet->count; ++i) {
        const CueTrack *track = &sheet->tracks[i];
        long frame = track->startFrame;
        wprintf(L"%02d  %02ld:%02ld:%02ld  %ls  /  %ls\n    %ls\n", track->number,
                frame / (60 * 75), frame / 75 % 60, frame % 75, track->title,
                track->artist[0] ? track->artist : sheet->artist, track->file);
    }
    free(sheet);
    return 0;
}

#pragma once
#include "cue_sheet.h"

// Persistent JSON cache mapping audio file paths to their matched CUE paths.
// Entries older than 30 days are automatically pruned.
BOOL cue_cache_get(const WCHAR *audio, WCHAR cue[CUE_PATH_CAPACITY]);
void cue_cache_put(const WCHAR *audio, const WCHAR *cue);
void cue_cache_remove(const WCHAR *audio);
void cue_cache_prune(void);

// Optional override for isolated testing; pass NULL to restore default storage path.
void cue_cache_set_path(const WCHAR *path);

#pragma once
#include "media.h"

BOOL smtc_apple_snapshot(Song *song);
void smtc_enable_apple(BOOL enabled);
void smtc_refresh(void);
BOOL smtc_player_matches(const WCHAR *source, const WCHAR *exe);
enum PlayerState smtc_player_state(const Song *song, const WCHAR *exe, int *position);
enum MediaKind smtc_match(const Song *song, const WCHAR *exe, WCHAR matchedArtist[512], WCHAR source[MAX_PATH], BOOL consensus);
void smtc_close(void);

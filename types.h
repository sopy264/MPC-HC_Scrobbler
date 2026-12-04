#pragma once
#include <windows.h>
#include <stdint.h>

// Shared playback state. These types belong to the application domain rather
// than to any one transport, so every module may use them without depending
// on the network client or the player bridge.

#define TIMER_LB_USERNAME 2
#define WM_LB_LOG (WM_APP + 4)

#define WM_LB_STATUS (WM_APP + 2)
enum PlayerState { INACTIVE, PLAYING, PAUSED, UNCERTAIN };
typedef struct {
    WCHAR title[512], artist[512], album[512], file[512];
    enum PlayerState state;
    BOOL appleMusic, nonMusic;
    int duration, position; // Seconds. Duration zero or position -1 means unavailable.
} Song;

typedef struct {
    Song last;
    ULONGLONG tick, heard;
    int64_t started;
    LONG account;
    BOOL submitted;
} ListenClock;

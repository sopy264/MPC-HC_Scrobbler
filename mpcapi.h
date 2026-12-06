#pragma once
#include "types.h"
#define WM_FFPROBE_NOTICE (WM_APP + 48)
#define WM_MPC_QUERY (WM_APP + 3)
// Payload handed from the foreign window procedure to the user interface thread.
#define WM_MPC_PAYLOAD (WM_APP + 11)
// Completed background CUE lookup handed back to the user interface thread.
#define WM_MPC_CUE (WM_APP + 12)
void mpc_init(HWND host, HWND label);
// Validates and copies an inbound WM_COPYDATA payload, then hands it to the
// interface thread. Safe to call from any thread: it touches no shared state.
BOOL mpc_receive(HWND sender, const COPYDATASTRUCT *data);
// Applies a payload posted by mpc_receive. Runs on the interface thread.
void mpc_payload(WPARAM wParam, LPARAM lParam);
// Applies a completed CUE lookup posted by the background worker.
void mpc_cue(WPARAM wParam, LPARAM lParam);
void mpc_query(HWND window, BOOL all);
BOOL mpc_dialog_message(MSG *msg);
void mpc_details(void);
void mpc_shutdown(void);
void mpc_tick(void);
void mpc_enable_apple(BOOL enabled);
// Re-runs the media probe for the current track.
void mpc_reprobe(void);
void mpc_refresh_language(void);

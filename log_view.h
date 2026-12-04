#pragma once
#include <windows.h>
#define LOG_VIEW_CLASS L"ScrobblerLogView"
#define WM_LOG_BARS_CHANGED (WM_APP + 9)
BOOL log_view_register(HINSTANCE instance);
int log_view_default_height(HWND view);
void log_view_set_height(HWND view, int height);
unsigned long long log_view_latest(HWND view);
BOOL log_view_insert(HWND view, unsigned long long sequence, const WCHAR *text);
void log_view_refresh(HWND view);

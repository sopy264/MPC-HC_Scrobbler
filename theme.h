#pragma once
#include <windows.h>

enum ThemeMode { THEME_SYSTEM, THEME_LIGHT, THEME_DARK };
BOOL theme_is_dark(void);
BOOL theme_is_contrast(void);
enum ThemeMode theme_current_mode(void);
#define WM_UI_REFONT (WM_APP + 31)
void theme_init(void);
LRESULT CALLBACK theme_main_proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
void theme_refresh(void);
BOOL theme_choose(enum ThemeMode mode);
INT_PTR theme_dialog(HWND window, UINT message, WPARAM wp, LPARAM lp, int points);

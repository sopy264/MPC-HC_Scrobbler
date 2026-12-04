#pragma once
#include <windows.h>

#define LANGUAGE_FIRST 40000
#define LANGUAGE_LIMIT 128
void language_init(void);
void language_close(void);
typedef enum {
    UI_none,
#define UI_STRING(key, english) UI_##key,
#include "ui_strings.def"
#undef UI_STRING
    UI_string_count
} UiString;

const WCHAR *tr(UiString id);
void language_set(HWND window, UiString id);
void language_menu(HWND window);
void language_list(HMENU popup);
BOOL language_choose(HWND owner, UINT id);
void language_dialog(HWND dialog);

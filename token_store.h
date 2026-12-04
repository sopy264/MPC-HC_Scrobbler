#pragma once
#include <windows.h>

#define TOKEN_CAPACITY 129
DWORD token_load(WCHAR token[TOKEN_CAPACITY]);
DWORD token_save(const WCHAR *token);
DWORD token_forget(void);

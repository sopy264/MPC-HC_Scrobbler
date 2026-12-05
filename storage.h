#pragma once
#include <windows.h>

/* Access rights a handle needs so that its DACL can be rewritten. */
#define STORAGE_SECURE_ACCESS (READ_CONTROL | WRITE_DAC)

DWORD storage_init(void);
DWORD storage_data(WCHAR path[MAX_PATH]);
DWORD storage_temp(WCHAR path[MAX_PATH]);
LONG setting_read(const WCHAR *name, DWORD type, void *data, DWORD *bytes);
LONG setting_delete(const WCHAR *name);
LONG setting_write(const WCHAR *name, DWORD type, const void *data, DWORD bytes);

/* Creates the directory when missing and restricts it to the current user,
   LocalSystem and the builtin administrators. TRUE when it exists afterwards. */
BOOL storage_secure_dir(const WCHAR *path);
/* Restricts an open file handle to the current user, LocalSystem and the
   builtin administrators. The handle must be opened with STORAGE_SECURE_ACCESS. */
BOOL storage_secure_file(HANDLE file);

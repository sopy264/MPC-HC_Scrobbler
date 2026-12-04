#include "storage.h"
#include "token_store.h"
#include <wincrypt.h>
#include <strsafe.h>
#include <wchar.h>

static DWORD paths(WCHAR directory[MAX_PATH], WCHAR file[MAX_PATH])
{
    DWORD err = storage_data(directory);
    if (err) return err;
    if (FAILED(StringCchPrintfW(file, MAX_PATH, L"%s\\listenbrainz-token.dat", directory)))
        return ERROR_FILENAME_EXCED_RANGE;
    return ERROR_SUCCESS;
}

DWORD token_load(WCHAR token[TOKEN_CAPACITY])
{
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    token[0] = 0;
    DWORD err = paths(directory, path);
    if (err) return err;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    // The store must be a plain file. A link would redirect the DPAPI payload.
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        CloseHandle(file);
        return ERROR_INVALID_DATA;
    }
    LARGE_INTEGER size;
    DATA_BLOB encrypted = {0}, plain = {0};
    if (!GetFileSizeEx(file, &size)) err = GetLastError();
    else if (size.QuadPart <= 0 || size.QuadPart > 65536) err = ERROR_INVALID_DATA;
    else {
        encrypted.pbData = LocalAlloc(LMEM_FIXED, (SIZE_T)size.QuadPart);
        if (!encrypted.pbData) err = ERROR_OUTOFMEMORY;
        else if (!ReadFile(file, encrypted.pbData, size.LowPart, &encrypted.cbData, NULL)) err = GetLastError();
        else if (encrypted.cbData != size.LowPart) err = ERROR_INVALID_DATA;
        else if (!CryptUnprotectData(&encrypted, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain))
            err = GetLastError();
        else if (plain.cbData == sizeof(WCHAR) && *(WCHAR *)plain.pbData == 0) {
            // Recreated store awaiting a new token.
            token[0] = 0;
        }
        else if (!plain.cbData || plain.cbData % sizeof(WCHAR) || plain.cbData >= TOKEN_CAPACITY * sizeof(WCHAR) ||
                 wmemchr((WCHAR *)plain.pbData, 0, plain.cbData / sizeof(WCHAR))) err = ERROR_INVALID_DATA;
        else {
            CopyMemory(token, plain.pbData, plain.cbData);
            token[plain.cbData / sizeof(WCHAR)] = 0;
        }
    }
    if (plain.pbData) SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    LocalFree(encrypted.pbData);
    CloseHandle(file);
    return err;
}

DWORD token_save(const WCHAR *token)
{
    WCHAR directory[MAX_PATH], path[MAX_PATH], temp[MAX_PATH];
    DWORD err = paths(directory, path);
    if (err) return err;
    if (!CreateDirectoryW(directory, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return GetLastError();
    DATA_BLOB plain = {(DWORD)(wcslen(token) * sizeof(WCHAR)), (BYTE *)token}, encrypted = {0};
    if (!plain.cbData) plain.cbData = sizeof(WCHAR);
    if (!CryptProtectData(&plain, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &encrypted))
        return GetLastError();
    if (!GetTempFileNameW(directory, L"lbt", 0, temp)) err = GetLastError();
    else {
        HANDLE file = CreateFileW(temp, GENERIC_WRITE | STORAGE_SECURE_ACCESS, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) err = GetLastError();
        else {
            DWORD written = 0;
            // Lock the temporary file down before it holds any secret. The
            // DACL survives the rename into place on the same volume.
            if (!storage_secure_file(file)) err = GetLastError();
            else if (!WriteFile(file, encrypted.pbData, encrypted.cbData, &written, NULL)) err = GetLastError();
            else if (written != encrypted.cbData) err = ERROR_WRITE_FAULT;
            if (!CloseHandle(file) && !err) err = GetLastError();
        }
        if (!err && !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            err = GetLastError();
        if (err) DeleteFileW(temp);
    }
    LocalFree(encrypted.pbData);
    return err;
}

DWORD token_forget(void)
{
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    DWORD err = paths(directory, path);
    if (!err && !DeleteFileW(path)) {
        err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) err = ERROR_SUCCESS;
    }
    return err;
}

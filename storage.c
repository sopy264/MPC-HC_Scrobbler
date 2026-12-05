#include "storage.h"
#include <aclapi.h>
#include <sddl.h>
#include <strsafe.h>
#include <wchar.h>

static WCHAR portable[MAX_PATH], preferences[MAX_PATH];
static const WCHAR registry[] = L"Software\\MPCHC-Scrobbler";

// Longest SID string is well below this, but keep room for the domain form.
#define SID_TEXT 256
#define SDDL_TEXT 1024

static BOOL fail(DWORD code)
{
    SetLastError(code);
    return FALSE;
}

// Resolve the SID of the user running this process to its SDDL text form.
static BOOL user_sid(WCHAR *text, size_t cap)
{
    HANDLE token = NULL;
    BOOL ok = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, NULL, 0, &size);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && size) {
        TOKEN_USER *user = (TOKEN_USER *)LocalAlloc(LMEM_FIXED, size);
        if (user) {
            if (GetTokenInformation(token, TokenUser, user, size, &size)) {
                LPWSTR sid = NULL;
                if (ConvertSidToStringSidW(user->User.Sid, &sid)) {
                    ok = SUCCEEDED(StringCchCopyW(text, cap, sid));
                    LocalFree(sid);
                }
            }
            LocalFree(user);
        }
    }
    CloseHandle(token);
    return ok;
}

// The access control entries of the restrictive descriptor. Full control for
// the current user, LocalSystem and the builtin administrators, nobody else.
static BOOL ace_list(WCHAR *text, size_t cap, BOOL inherit)
{
    WCHAR sid[SID_TEXT];
    if (!user_sid(sid, ARRAYSIZE(sid))) return FALSE;
    HRESULT hr = inherit
        ? StringCchPrintfW(text, cap, L"(A;OICI;FA;;;%s)(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", sid)
        : StringCchPrintfW(text, cap, L"(A;;FA;;;%s)(A;;FA;;;SY)(A;;FA;;;BA)", sid);
    return SUCCEEDED(hr);
}

// A self-relative descriptor that carries the given entries and is protected
// from inheritance.
static PSECURITY_DESCRIPTOR restrictive_sd(const WCHAR *aces)
{
    WCHAR sddl[SDDL_TEXT];
    if (FAILED(StringCchPrintfW(sddl, ARRAYSIZE(sddl), L"D:P%s", aces))) return NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL))
        return NULL;
    return sd;
}

// Compare the DACL of an open object with the expected entry list. The system
// may report a failure although the descriptor is already in place, so the
// result of the write is read back instead of trusted.
static BOOL acl_matches(HANDLE handle, const WCHAR *aces)
{
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                         NULL, NULL, NULL, NULL, &sd) != ERROR_SUCCESS)
        return FALSE;
    BOOL ok = FALSE;
    WCHAR *text = NULL;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1,
            DACL_SECURITY_INFORMATION, &text, NULL)) {
        const WCHAR *entries = wcschr(text, L'(');
        ok = entries && _wcsicmp(entries, aces) == 0;
        LocalFree(text);
    }
    LocalFree(sd);
    return ok;
}

// Replace the DACL of an open file or directory instead of merging it with
// the inherited one.
static BOOL apply_sd(HANDLE handle, PSECURITY_DESCRIPTOR sd, const WCHAR *aces, DWORD *error)
{
    PACL dacl = NULL;
    BOOL present = FALSE, defaulted = FALSE;
    if (!GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) || !present || !dacl) {
        *error = ERROR_INVALID_DATA;
        return FALSE;
    }
    SetLastError(0);
    SetSecurityInfo(handle, SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        NULL, NULL, dacl, NULL);
    DWORD code = GetLastError();
    if (acl_matches(handle, aces)) return TRUE;
    *error = code ? code : ERROR_ACCESS_DENIED;
    return FALSE;
}

BOOL storage_secure_dir(const WCHAR *path)
{
    if (!path || !path[0]) return fail(ERROR_INVALID_NAME);
    WCHAR aces[SDDL_TEXT];
    if (!ace_list(aces, ARRAYSIZE(aces), TRUE)) return fail(ERROR_INVALID_SID);
    PSECURITY_DESCRIPTOR sd = restrictive_sd(aces);
    if (!sd) return fail(ERROR_INVALID_SID);
    SECURITY_ATTRIBUTES sa = {(DWORD)sizeof(sa), sd, FALSE};
    if (!CreateDirectoryW(path, &sa)) {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
            LocalFree(sd);
            return fail(err);
        }
    }
    // A link must never be used to redirect the descriptor onto another tree.
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        LocalFree(sd);
        return fail(err);
    }
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        LocalFree(sd);
        return fail(ERROR_ACCESS_DENIED);
    }
    HANDLE dir = CreateFileW(path, FILE_READ_ATTRIBUTES | STORAGE_SECURE_ACCESS,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD error = ERROR_ACCESS_DENIED;
    BOOL ok = FALSE;
    if (dir != INVALID_HANDLE_VALUE) {
        ok = apply_sd(dir, sd, aces, &error);
        CloseHandle(dir);
    } else {
        error = GetLastError();
    }
    LocalFree(sd);
    return ok ? TRUE : fail(error);
}

BOOL storage_secure_file(HANDLE file)
{
    if (!file || file == INVALID_HANDLE_VALUE) return fail(ERROR_INVALID_HANDLE);
    WCHAR aces[SDDL_TEXT];
    if (!ace_list(aces, ARRAYSIZE(aces), FALSE)) return fail(ERROR_INVALID_SID);
    PSECURITY_DESCRIPTOR sd = restrictive_sd(aces);
    if (!sd) return fail(ERROR_INVALID_SID);
    DWORD error = ERROR_ACCESS_DENIED;
    BOOL ok = apply_sd(file, sd, aces, &error);
    LocalFree(sd);
    return ok ? TRUE : fail(error);
}

DWORD storage_init(void)
{
    WCHAR exe[MAX_PATH], marker[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL,exe,MAX_PATH);
    if (!n || n >= MAX_PATH) return ERROR_FILENAME_EXCED_RANGE;
    WCHAR *end = wcsrchr(exe,L'\\');
    if (!end) return ERROR_BAD_PATHNAME;
    end[1] = 0;
    if (FAILED(StringCchPrintfW(marker,MAX_PATH,L"%sportable.flag",exe))) return ERROR_FILENAME_EXCED_RANGE;
    DWORD attr = GetFileAttributesW(marker);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : err;
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) return ERROR_INVALID_DATA;
    if (FAILED(StringCchPrintfW(portable,MAX_PATH,L"%sdata",exe)) ||
        FAILED(StringCchPrintfW(preferences,MAX_PATH,L"%s\\settings.ini",portable))) return ERROR_FILENAME_EXCED_RANGE;
    if (!storage_secure_dir(portable)) {
        DWORD err = GetLastError();
        return err ? err : ERROR_ACCESS_DENIED;
    }
    HANDLE f = CreateFileW(preferences,GENERIC_READ|GENERIC_WRITE|STORAGE_SECURE_ACCESS,FILE_SHARE_READ,NULL,OPEN_ALWAYS,0,NULL);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    if (!storage_secure_file(f)) {
        DWORD err = GetLastError();
        CloseHandle(f);
        return err ? err : ERROR_ACCESS_DENIED;
    }
    DWORD err = ERROR_SUCCESS;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(f,&size)) err = GetLastError();
    else if (!size.QuadPart) {
        const WCHAR bom = 0xfeff;
        DWORD written;
        if (!WriteFile(f,&bom,sizeof(bom),&written,NULL) || written!=sizeof(bom)) err = ERROR_WRITE_FAULT;
    }
    CloseHandle(f);
    return err;
}

DWORD storage_data(WCHAR path[MAX_PATH])
{
    if (portable[0]) return SUCCEEDED(StringCchCopyW(path,MAX_PATH,portable)) ? 0 : ERROR_FILENAME_EXCED_RANGE;
    DWORD n = GetEnvironmentVariableW(L"APPDATA",path,MAX_PATH);
    if (!n) return GetLastError();
    if (n>=MAX_PATH || FAILED(StringCchCatW(path,MAX_PATH,L"\\MPCHC-Scrobbler"))) return ERROR_FILENAME_EXCED_RANGE;
    return ERROR_SUCCESS;
}

// Both forms end in a separator as required by the session and probe callers.
DWORD storage_temp(WCHAR path[MAX_PATH])
{
    if (portable[0]) return SUCCEEDED(StringCchPrintfW(path,MAX_PATH,L"%s\\",portable)) ? 0 : ERROR_FILENAME_EXCED_RANGE;
    DWORD n = GetTempPathW(MAX_PATH,path);
    if (!n) return GetLastError();
    return n<MAX_PATH ? ERROR_SUCCESS : ERROR_FILENAME_EXCED_RANGE;
}

LONG setting_read(const WCHAR *name, DWORD type, void *data, DWORD *bytes)
{
    if (!portable[0]) {
        DWORD flags = type==REG_SZ ? RRF_RT_REG_SZ : type==REG_DWORD ? RRF_RT_REG_DWORD : RRF_RT_REG_BINARY;
        return RegGetValueW(HKEY_CURRENT_USER,registry,name,flags,NULL,data,bytes);
    }
    if (type == REG_SZ) {
        DWORD capacity = *bytes/sizeof(WCHAR);
        DWORD n = GetPrivateProfileStringW(L"Settings",name,L"",data,capacity,preferences);
        if (!n) return ERROR_FILE_NOT_FOUND;
        if (n+1 >= capacity) return ERROR_MORE_DATA;
        *bytes = (n+1)*sizeof(WCHAR);
        return ERROR_SUCCESS;
    }
    return GetPrivateProfileStructW(L"Settings",name,data,*bytes,preferences) ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}

LONG setting_write(const WCHAR *name, DWORD type, const void *data, DWORD bytes)
{
    if (!portable[0]) return RegSetKeyValueW(HKEY_CURRENT_USER,registry,name,type,data,bytes);
    BOOL ok = type == REG_SZ ? WritePrivateProfileStringW(L"Settings",name,data,preferences) :
        WritePrivateProfileStructW(L"Settings",name,(void *)data,bytes,preferences);
    return ok ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

LONG setting_delete(const WCHAR *name)
{
    if (portable[0])
        return WritePrivateProfileStringW(L"Settings",name,NULL,preferences) ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
    LONG err=RegDeleteKeyValueW(HKEY_CURRENT_USER,registry,name);
    return err==ERROR_FILE_NOT_FOUND || err==ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : err;
}

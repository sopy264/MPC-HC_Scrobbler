#include "storage.h"
#include "language.h"
#include "Resource.h"
#include <cjson/cJSON.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static const struct { const WCHAR *key, *english; } catalog[UI_string_count] = {
    {L"", L""},
#define UI_STRING(key, english) {L ## #key, english},
#include "ui_strings.def"
#undef UI_STRING
};

typedef struct { WCHAR *values[UI_string_count]; } LanguagePack;
static LanguagePack current;
static const WCHAR captionProperty[] = L"MPCHC.CaptionId";

static UiString find_key(const WCHAR *key)
{
    for (UiString id=1; id<UI_string_count; ++id)
        if (!wcscmp(catalog[id].key,key)) return id;
    return UI_none;
}

static WCHAR dir[MAX_PATH], selected[MAX_PATH], filenames[LANGUAGE_LIMIT][MAX_PATH];
static HMENU picker;
static UINT fileCount;

static WCHAR *wide(const char *s)
{
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (!n) return NULL;
    WCHAR *w = malloc(n*sizeof(*w));
    if (w) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n);
    return w;
}

static cJSON *read_external_pack(const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    if (!name[0] || wcspbrk(name,L"/\\:") || FAILED(StringCchPrintfW(path,MAX_PATH,L"%s\\%s",dir,name))) return NULL;
    FILE *f=NULL;
    if (_wfopen_s(&f,path,L"rb") || !f) return NULL;
    cJSON *json = NULL;
    if (!fseek(f,0,SEEK_END)) {
        long n = ftell(f);
        if (n > 0 && n <= 1024*1024 && !fseek(f,0,SEEK_SET)) {
            char *buf = malloc(n+1);
            if (buf && fread(buf,1,n,f)==(size_t)n) {
                buf[n]=0;
                json=cJSON_ParseWithOpts(buf,NULL,1);
            }
            free(buf);
        }
    }
    fclose(f);
    return json;
}

static const struct { const WCHAR *name; UINT resource; } bundled[] = {
    {L"en_US.json",IDR_LANGUAGE_EN}, {L"zh-CN.json",IDR_LANGUAGE_ZH_CN}
};

static BOOL valid_pack(cJSON *json)
{
    const cJSON *label=cJSON_GetObjectItemCaseSensitive(json,"name");
    return cJSON_IsString(label) && label->valuestring[0] &&
           cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(json,"strings"));
}

static cJSON *read_bundled_pack(const WCHAR *name)
{
    cJSON *json=NULL;
    for (size_t i=0;i<ARRAYSIZE(bundled);++i) {
        if (_wcsicmp(name,bundled[i].name)) continue;
        HMODULE module=GetModuleHandleW(NULL);
        HRSRC resource=FindResourceW(module,MAKEINTRESOURCEW(bundled[i].resource),RT_RCDATA);
        if (!resource) return NULL;
        HGLOBAL loaded=LoadResource(module,resource);
        if (!loaded) return NULL;
        const char *data=LockResource(loaded);
        if (data) json=cJSON_ParseWithLength(data,SizeofResource(module,resource));
        else json=NULL;
        if (valid_pack(json)) return json;
        cJSON_Delete(json);
        break;
    }
    return NULL;
}

// Only accept the same ordered printf conversions used by the source string.
static BOOL same_formats(const WCHAR *a,const WCHAR *b)
{
    for (;;) {
        a=wcschr(a,L'%'); b=wcschr(b,L'%');
        if (!a || !b) return a==b;
        size_t n=wcsspn(a+1,L"0123456789.l")+1;
        if (!a[n] || !wcschr(L"usd%",a[n]) || wcsncmp(a,b,n+1)) return FALSE;
        a+=n+1; b+=n+1;
    }
}

// Entries in an external pack override the bundled translation by stable ID.
static BOOL apply_pack(LanguagePack *pack,cJSON *json)
{
    if (!valid_pack(json)) return FALSE;
    cJSON *strings=cJSON_GetObjectItemCaseSensitive(json,"strings");
    cJSON *item;
    BOOL matched=FALSE;
    cJSON_ArrayForEach(item,strings) {
        WCHAR *key=wide(item->string);
        UiString id=key ? find_key(key) : UI_none;
        free(key);
        if (!id) continue;
        WCHAR *value=wide(cJSON_GetStringValue(item));
        if (value && *value && same_formats(catalog[id].english,value)) {
            free(pack->values[id]);
            pack->values[id]=value;
            matched=TRUE;
        } else free(value);
    }
    return matched;
}

static BOOL activate(const WCHAR *name)
{
    LanguagePack next={0};
    cJSON *builtin=read_bundled_pack(name);
    BOOL loaded=apply_pack(&next,builtin);
    cJSON_Delete(builtin);
    cJSON *external=read_external_pack(name);
    BOOL overridden=apply_pack(&next,external);
    cJSON_Delete(external);
    if (!loaded && !overridden) return FALSE;
    language_close();
    current=next;
    StringCchCopyW(selected,MAX_PATH,name);
    return TRUE;
}

void language_init(void)
{
    DWORD n=GetModuleFileNameW(NULL,dir,MAX_PATH);
    if (!n || n>=MAX_PATH) return;
    WCHAR *end=wcsrchr(dir,L'\\');
    if (!end) return;
    end[1]=0;
    if (FAILED(StringCchCatW(dir,MAX_PATH,L"lang"))) return;
    WCHAR name[MAX_PATH];
    DWORD size=sizeof(name);
    if (setting_read(L"LanguageFile", REG_SZ, name,&size)==ERROR_SUCCESS &&
        (activate(name) || (!_wcsicmp(name,L"en.json") && activate(L"en_US.json")))) return;
    WCHAR locale[LOCALE_NAME_MAX_LENGTH];
    if (LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(),SORT_DEFAULT),locale,ARRAYSIZE(locale),0)) {
        StringCchPrintfW(name,MAX_PATH,L"%s.json",locale);
        if (activate(name)) return;
        WCHAR *dash=wcschr(locale,L'-');
        if (dash) {
            *dash=L'_';
            StringCchPrintfW(name,MAX_PATH,L"%s.json",locale);
            if (activate(name)) return;
            *dash=0;
            StringCchPrintfW(name,MAX_PATH,L"%s.json",locale);
            if (activate(name)) return;
        }
        if (!_wcsicmp(locale,L"zh") && activate(L"zh-CN.json")) return;
    }
    activate(L"en_US.json");
}

void language_close(void)
{
    for (UiString id=1;id<UI_string_count;++id) free(current.values[id]);
    current=(LanguagePack){0};
}

const WCHAR *tr(UiString id)
{
    return current.values[id] ? current.values[id] : catalog[id].english;
}

void language_set(HWND window, UiString id)
{
    SetPropW(window,captionProperty,(HANDLE)(UINT_PTR)id);
    SetWindowTextW(window,tr(id));
}

static BOOL CALLBACK translate_window(HWND w, LPARAM unused)
{
    (void)unused;
    WCHAR caption[128];
    if (GetWindowTextW(w,caption,ARRAYSIZE(caption)) && caption[0]==L'@') {
        UiString id=find_key(caption+1);
        if (id) {
            WCHAR cls[32];
            GetClassNameW(w,cls,ARRAYSIZE(cls));
            if (!_wcsicmp(cls,L"Edit")) SetWindowTextW(w,tr(id));
            else language_set(w,id);
        }
    }
    return TRUE;
}
void language_dialog(HWND w) {translate_window(w,0); EnumChildWindows(w,translate_window,0);}

static void translate_menu(HMENU menu)
{
    for (int i=0;i<GetMenuItemCount(menu);++i) {
        WCHAR s[128];
        if (GetMenuStringW(menu,i,s,ARRAYSIZE(s),MF_BYPOSITION) && s[0]==L'@') {
            MENUITEMINFOW item={.cbSize=sizeof(item),.fMask=MIIM_STRING,.dwTypeData=(WCHAR*)tr(find_key(s+1))};
            SetMenuItemInfoW(menu,i,TRUE,&item);
        }
        HMENU sub=GetSubMenu(menu,i);
        if(sub) translate_menu(sub);
    }
}

void language_menu(HWND w)
{
    HMENU menu=GetMenu(w);
    translate_menu(menu);
    picker=CreatePopupMenu();
    if (picker) AppendMenuW(GetSubMenu(menu,2),MF_POPUP,(UINT_PTR)picker,tr(UI_menu_language));
}

static void append_language(HMENU popup,const WCHAR *name)
{
    cJSON *json=read_bundled_pack(name);
    if (!json) json=read_external_pack(name);
    if (!valid_pack(json)) { cJSON_Delete(json); return; }
    WCHAR *label=wide(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json,"name")));
    if (label && AppendMenuW(popup,MF_STRING|(!_wcsicmp(selected,name)?MF_CHECKED:0),
                             LANGUAGE_FIRST+fileCount,label)) {
        StringCchCopyW(filenames[fileCount++],MAX_PATH,name);
    }
    free(label);
    cJSON_Delete(json);
}

void language_list(HMENU popup)
{
    if (!picker || picker!=popup) return;
    while(GetMenuItemCount(popup)>0) DeleteMenu(popup,0,MF_BYPOSITION);
    fileCount=0;
    for (size_t i=0;i<ARRAYSIZE(bundled);++i) append_language(popup,bundled[i].name);
    WCHAR pattern[MAX_PATH];
    if (FAILED(StringCchPrintfW(pattern,MAX_PATH,L"%s\\*.json",dir))) return;
    WIN32_FIND_DATAW item;
    HANDLE search=FindFirstFileW(pattern,&item);
    if(search!=INVALID_HANDLE_VALUE) {
        do {
            BOOL duplicate=FALSE;
            for (size_t i=0;i<ARRAYSIZE(bundled);++i)
                if (!_wcsicmp(item.cFileName,bundled[i].name)) duplicate=TRUE;
            if (!duplicate) append_language(popup,item.cFileName);
        } while(fileCount<LANGUAGE_LIMIT && FindNextFileW(search,&item));
        FindClose(search);
    }
    if (!fileCount) AppendMenuW(popup,MF_GRAYED,0,tr(UI_language_files_missing));
}

static BOOL CALLBACK refresh_caption(HWND w, LPARAM unused)
{
    (void)unused;
    UiString id=(UiString)(UINT_PTR)GetPropW(w,captionProperty);
    if (id) SetWindowTextW(w,tr(id));
    return TRUE;
}

static BOOL CALLBACK refresh_dialog(HWND w, LPARAM param)
{
    if (!GetPropW(w,L"MPCHC.ThemeDialog")) return TRUE;
    refresh_caption(w,param);
    EnumChildWindows(w,refresh_caption,param);
    return TRUE;
}

BOOL language_choose(HWND w,UINT id)
{
    UINT i=id-LANGUAGE_FIRST;
    if (i>=fileCount || !wcscmp(filenames[i],selected)) return FALSE;
    if (!activate(filenames[i])) {
        MessageBoxW(w,tr(UI_language_read_failed),tr(UI_language_title),MB_ICONERROR);
        return FALSE;
    }
    EnumThreadWindows(GetCurrentThreadId(),refresh_dialog,0);
    if (setting_write(L"LanguageFile",REG_SZ,selected,(DWORD)(wcslen(selected)+1)*sizeof(WCHAR)))
        MessageBoxW(w,tr(UI_language_save_failed),tr(UI_language_title),MB_ICONERROR);
    return TRUE;
}

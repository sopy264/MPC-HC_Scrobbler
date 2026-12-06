#include "smtc.h"
#include <roapi.h>
#include <windows.media.control.h>
#include <asyncinfo.h>
#include <shlobj.h>
#pragma comment(lib,"shell32.lib")
#include <strsafe.h>
#include <stdlib.h>
#include <wchar.h>
#pragma comment(lib,"windowsapp.lib")

typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionManagerStatics ManagerFactory;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionManager Manager;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSession Session;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionMediaProperties Properties;
typedef __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionManager ManagerRequest;
typedef __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionMediaProperties PropertiesRequest;
typedef __FIVectorView_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSession Sessions;
typedef __FIReference_1_Windows__CMedia__CMediaPlaybackType PlaybackType;

typedef struct {
    WCHAR title[512], artist[512], player[MAX_PATH];
    enum MediaKind kind;
    enum PlayerState state;
    int position;
} Entry;

static SRWLOCK lock = SRWLOCK_INIT;
static Song appleSong;
static BOOL applePresent;
static BOOL appleEnabled;
static unsigned appleGeneration;

void smtc_enable_apple(BOOL enabled)
{
    AcquireSRWLockExclusive(&lock);
    appleEnabled = enabled;
    ++appleGeneration;
    applePresent = FALSE;
    appleSong = (Song){0};
    ReleaseSRWLockExclusive(&lock);
}
static Entry *entries;
static UINT32 entryCount;
static ULONGLONG updated;
static HANDLE thread, stop, refresh;

static BOOL completed(IUnknown *operation)
{
    IAsyncInfo *info = NULL;
    if (FAILED(operation->lpVtbl->QueryInterface(operation, &IID_IAsyncInfo, (void **)&info))) return FALSE;
    AsyncStatus state = Started;
    ULONGLONG deadline = GetTickCount64() + 1500;
    while (SUCCEEDED(info->lpVtbl->get_Status(info, &state)) && state == Started) {
        if (WaitForSingleObject(stop, 15) != WAIT_TIMEOUT || GetTickCount64() >= deadline) {
            info->lpVtbl->Cancel(info);
            break;
        }
    }
    info->lpVtbl->Release(info);
    return state == Completed;
}

static Manager *get_manager(void)
{
    // The C ABI header declares this IID, but WindowsApp.lib does not define it.
    static const IID staticsId = {0x2050c4ee,0x11a0,0x57de,{0xae,0xd7,0xc9,0x7c,0x70,0x33,0x82,0x45}};
    const WCHAR name[] = L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
    HSTRING id = NULL;
    ManagerFactory *factory = NULL;
    ManagerRequest *request = NULL;
    Manager *manager = NULL;
    if (SUCCEEDED(WindowsCreateString(name, ARRAYSIZE(name)-1, &id)) && id &&
        SUCCEEDED(RoGetActivationFactory(id,
          &staticsId,
          (void **)&factory)) && SUCCEEDED(factory->lpVtbl->RequestAsync(factory, &request)) &&
        completed((IUnknown *)request)) request->lpVtbl->GetResults(request, &manager);
    if (request) request->lpVtbl->Release(request);
    if (factory) factory->lpVtbl->Release(factory);
    WindowsDeleteString(id);
    return manager;
}

static BOOL player_id(HSTRING id, Entry *entry)
{
    const WCHAR *app = WindowsGetStringRawBuffer(id,NULL);
    if (!app) return FALSE;
    // Desktop session IDs may contain a known-folder prefix and the executable path.
    const WCHAR *base = wcsrchr(app,L'\\');
    base = base ? base + 1 : app;
    if (!_wcsicmp(base,L"mpc-hc.exe") || !_wcsicmp(base,L"mpc-hc64.exe")) {
        if (app[0] == L'{' && wcslen(app) > 39 && app[38] == L'\\') {
            WCHAR prefix[39];
            GUID folder;
            PWSTR path = NULL;
            StringCchCopyNW(prefix,ARRAYSIZE(prefix),app,38);
            if (SUCCEEDED(CLSIDFromString(prefix,&folder)) &&
                SUCCEEDED(SHGetKnownFolderPath(&folder,0,NULL,&path))) {
                HRESULT hr = StringCchPrintfW(entry->player,ARRAYSIZE(entry->player),L"%s%s",path,app+38);
                CoTaskMemFree(path);
                if (FAILED(hr)) return FALSE;
            }
        } else if (base != app && FAILED(StringCchCopyW(entry->player,ARRAYSIZE(entry->player),app))) return FALSE;
        if (!entry->player[0]) StringCchCopyW(entry->player,ARRAYSIZE(entry->player),base);
        return TRUE;
    }
    return
           !_wcsicmp(base,L"MPC-HC") || !_wcsicmp(base,L"MPC-HC.MPC-HC") ||
           !_wcsicmp(base,L"MPC-HC.MPC-HC64") || !_wcsicmp(base,L"Media Player Classic - Home Cinema");
}

static BOOL apple_id(HSTRING id)
{
    static const WCHAR family[] = L"AppleInc.AppleMusicWin_nzyj5cx40ttqa!";
    const WCHAR *app = WindowsGetStringRawBuffer(id,NULL);
    return app && !_wcsnicmp(app,family,ARRAYSIZE(family)-1) && app[ARRAYSIZE(family)-1];
}

static void copy_tag(WCHAR dest[512], HSTRING tag)
{
    if (tag) StringCchCopyNW(dest,512,WindowsGetStringRawBuffer(tag,NULL),511);
    WindowsDeleteString(tag);
}

static void apple_split_album(WCHAR artist[512], WCHAR album[512])
{
    if (album[0]) return;
    static const WCHAR separator[] = L" \u2014 ";
    WCHAR *split = wcsstr(artist, separator);
    if (!split) return;
    *split = L'\0';
    StringCchCopyW(album, 512, split + ARRAYSIZE(separator) - 1);
}

static void read_apple(Session *session, Song *song)
{
    *song = (Song){.state=UNCERTAIN, .position=-1, .appleMusic=TRUE};
    enum __x_ABI_CWindows_CMedia_CMediaPlaybackType kind=MediaPlaybackType_Unknown;
    __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionPlaybackInfo *info=NULL;
    if (SUCCEEDED(session->lpVtbl->GetPlaybackInfo(session,&info)) && info) {
        enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus state;
        if (SUCCEEDED(info->lpVtbl->get_PlaybackStatus(info,&state))) {
            if (state==GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing) song->state=PLAYING;
            if (state==GlobalSystemMediaTransportControlsSessionPlaybackStatus_Paused) song->state=PAUSED;
            if (state==GlobalSystemMediaTransportControlsSessionPlaybackStatus_Stopped ||
                state==GlobalSystemMediaTransportControlsSessionPlaybackStatus_Closed) song->state=INACTIVE;
        }
        PlaybackType *type=NULL;
        if (SUCCEEDED(info->lpVtbl->get_PlaybackType(info,&type)) && type) {
            type->lpVtbl->get_Value(type,&kind);
            type->lpVtbl->Release(type);
        }
        info->lpVtbl->Release(info);
    }
    __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionTimelineProperties *timeline=NULL;
    if (SUCCEEDED(session->lpVtbl->GetTimelineProperties(session,&timeline)) && timeline) {
        __x_ABI_CWindows_CFoundation_CTimeSpan start={0},end,pos;
        if (SUCCEEDED(timeline->lpVtbl->get_StartTime(timeline,&start)) && start.Duration>=0) {
            if (SUCCEEDED(timeline->lpVtbl->get_EndTime(timeline,&end)) && end.Duration>start.Duration)
                song->duration=(int)min(INT_MAX,(end.Duration-start.Duration)/10000000);
            if (SUCCEEDED(timeline->lpVtbl->get_Position(timeline,&pos)) && pos.Duration>=start.Duration)
                song->position=(int)min(INT_MAX,(pos.Duration-start.Duration)/10000000);
        }
        timeline->lpVtbl->Release(timeline);
    }
    PropertiesRequest *request=NULL;
    Properties *props=NULL;
    if (SUCCEEDED(session->lpVtbl->TryGetMediaPropertiesAsync(session,&request)) && request &&
        completed((IUnknown*)request) && SUCCEEDED(request->lpVtbl->GetResults(request,&props)) && props) {
        if (kind==MediaPlaybackType_Unknown) {
            PlaybackType *type=NULL;
            if (SUCCEEDED(props->lpVtbl->get_PlaybackType(props,&type)) && type) {
                type->lpVtbl->get_Value(type,&kind);
                type->lpVtbl->Release(type);
            }
        }
        HSTRING tag=NULL;
        if (SUCCEEDED(props->lpVtbl->get_Title(props,&tag))) copy_tag(song->title,tag);
        tag=NULL;
        if (SUCCEEDED(props->lpVtbl->get_Artist(props,&tag))) copy_tag(song->artist,tag);
        tag=NULL;
        if (SUCCEEDED(props->lpVtbl->get_AlbumTitle(props,&tag))) copy_tag(song->album,tag);
        apple_split_album(song->artist, song->album);
        props->lpVtbl->Release(props);
    }
    song->nonMusic = kind==MediaPlaybackType_Video || kind==MediaPlaybackType_Image;
    if (request) request->lpVtbl->Release(request);
}

static BOOL read_entry(Session *session, HSTRING id, Entry *entry)
{
    HSTRING title = NULL, artist = NULL;
    PropertiesRequest *request = NULL;
    Properties *props = NULL;
    PlaybackType *type = NULL;
    BOOL ok = FALSE;
    *entry = (Entry){.state=UNCERTAIN, .position=-1};
    if (player_id(id,entry) &&
        SUCCEEDED(session->lpVtbl->TryGetMediaPropertiesAsync(session,&request)) &&
        completed((IUnknown *)request) && SUCCEEDED(request->lpVtbl->GetResults(request,&props)) && props &&
        SUCCEEDED(props->lpVtbl->get_Title(props,&title)) &&
        SUCCEEDED(props->lpVtbl->get_Artist(props,&artist)) &&
        SUCCEEDED(StringCchCopyW(entry->title,ARRAYSIZE(entry->title),title ? WindowsGetStringRawBuffer(title,NULL) : L"")) &&
        SUCCEEDED(StringCchCopyW(entry->artist,ARRAYSIZE(entry->artist),artist ? WindowsGetStringRawBuffer(artist,NULL) : L""))) {
        ok = TRUE;
        enum __x_ABI_CWindows_CMedia_CMediaPlaybackType value = MediaPlaybackType_Unknown;
        if (SUCCEEDED(props->lpVtbl->get_PlaybackType(props,&type)) && type) {
            type->lpVtbl->get_Value(type,&value);
            type->lpVtbl->Release(type);
            type = NULL;
        }
        // Cache this session alongside the API polls for gaps in position replies.
        __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionPlaybackInfo *info = NULL;
        if (SUCCEEDED(session->lpVtbl->GetPlaybackInfo(session,&info)) && info) {
            if (value == MediaPlaybackType_Unknown) {
                if (SUCCEEDED(info->lpVtbl->get_PlaybackType(info,&type)) && type) {
                    type->lpVtbl->get_Value(type,&value);
                    type->lpVtbl->Release(type);
                    type = NULL;
                }
            }
            enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus status;
            if (SUCCEEDED(info->lpVtbl->get_PlaybackStatus(info,&status))) {
                if (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing) entry->state = PLAYING;
                else if (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Paused) entry->state = PAUSED;
                // A stopped or closed session says nothing about an instance
                // that only the player knows about, so the state stays unknown
                // and the player keeps the last word.
            }
            info->lpVtbl->Release(info);
        }
        __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionTimelineProperties *timeline = NULL;
        if (SUCCEEDED(session->lpVtbl->GetTimelineProperties(session,&timeline)) && timeline) {
            __x_ABI_CWindows_CFoundation_CTimeSpan start, end, pos;
            if (SUCCEEDED(timeline->lpVtbl->get_StartTime(timeline,&start)) && start.Duration >= 0 &&
                SUCCEEDED(timeline->lpVtbl->get_EndTime(timeline,&end)) && end.Duration > start.Duration &&
                SUCCEEDED(timeline->lpVtbl->get_Position(timeline,&pos)) &&
                pos.Duration >= start.Duration && pos.Duration <= end.Duration)
                entry->position = (int)min(INT_MAX,(pos.Duration-start.Duration)/10000000);
            timeline->lpVtbl->Release(timeline);
        }
        if (value == MediaPlaybackType_Music) entry->kind = MEDIA_AUDIO;
        if (value == MediaPlaybackType_Video || value == MediaPlaybackType_Image) entry->kind = MEDIA_OTHER;
    }
    WindowsDeleteString(title);
    WindowsDeleteString(artist);
    if (type) type->lpVtbl->Release(type);
    if (props) props->lpVtbl->Release(props);
    if (request) request->lpVtbl->Release(request);
    return ok;
}

static DWORD WINAPI monitor(void *unused)
{
    (void)unused;
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    HANDLE events[] = {stop,refresh};
    Manager *manager = NULL;
    while (WaitForMultipleObjects(2,events,FALSE,INFINITE) == WAIT_OBJECT_0+1) {
        if (!manager) manager = get_manager();
        Sessions *list = NULL;
        UINT32 size = 0, count = 0;
        Entry *snapshot = NULL;
        Song apple={0};
        BOOL foundApple=FALSE;
        AcquireSRWLockShared(&lock);
        BOOL readApple=appleEnabled;
        unsigned generation=appleGeneration;
        ReleaseSRWLockShared(&lock);
        if (manager && SUCCEEDED(manager->lpVtbl->GetSessions(manager,&list)) && list) {
            if (SUCCEEDED(list->lpVtbl->get_Size(list,&size)) && size) snapshot = calloc(size,sizeof(*snapshot));
            for (UINT32 i=0; snapshot && i<size && WaitForSingleObject(stop,0)==WAIT_TIMEOUT; ++i) {
                Session *session = NULL;
                if (SUCCEEDED(list->lpVtbl->GetAt(list,i,&session)) && session) {
                    HSTRING id=NULL;
                    if (SUCCEEDED(session->lpVtbl->get_SourceAppUserModelId(session,&id))) {
                        if (apple_id(id)) {
                            if (readApple) {
                                Song candidate;
                                read_apple(session,&candidate);
                                if (!foundApple || (apple.state!=PLAYING && candidate.state==PLAYING))
                                    apple=candidate;
                                foundApple=TRUE;
                            }
                        } else if (read_entry(session,id,&snapshot[count])) ++count;
                    }
                    WindowsDeleteString(id);
                    session->lpVtbl->Release(session);
                }
            }
            list->lpVtbl->Release(list);
        } else if (manager) {
            manager->lpVtbl->Release(manager);
            manager = NULL;
        }
        AcquireSRWLockExclusive(&lock);
        free(entries);
        entries = snapshot;
        entryCount = count;
        if (generation == appleGeneration) {
            appleSong=apple;
            applePresent=foundApple;
        }
        updated = GetTickCount64();
        ReleaseSRWLockExclusive(&lock);
    }
    if (manager) manager->lpVtbl->Release(manager);
    RoUninitialize();
    return 0;
}

BOOL smtc_apple_snapshot(Song *song)
{
    AcquireSRWLockShared(&lock);
    BOOL found=applePresent && GetTickCount64()-updated<5000;
    if (found) *song=appleSong;
    ReleaseSRWLockShared(&lock);
    return found;
}

void smtc_refresh(void)
{
    if (!thread) {
        if (!stop) stop = CreateEventW(NULL,TRUE,FALSE,NULL);
        if (!refresh) refresh = CreateEventW(NULL,FALSE,FALSE,NULL);
        if (stop && refresh) thread = CreateThread(NULL,0,monitor,NULL,0,NULL);
    }
    if (thread) SetEvent(refresh);
}

BOOL smtc_player_matches(const WCHAR *source, const WCHAR *exe)
{
    if (!source[0]) return TRUE;
    const WCHAR *base = wcsrchr(exe,L'\\');
    return !_wcsicmp(source, wcschr(source,L'\\') || !base ? exe : base+1);
}

enum MediaKind smtc_match(const Song *song, const WCHAR *exe, WCHAR matchedArtist[512], WCHAR source[MAX_PATH], BOOL consensus)
{
    enum MediaKind result = MEDIA_UNKNOWN;
    AcquireSRWLockShared(&lock);
    BOOL found = FALSE;
    for (UINT32 i=0; i<entryCount && GetTickCount64()-updated<5000; ++i) {
        const Entry *e = &entries[i];
        if (!smtc_player_matches(e->player,exe) || !song->title[0] || _wcsicmp(e->title,song->title) ||
            (e->artist[0] && _wcsicmp(e->artist,song->artist))) continue;
        if (found) {
            if (!consensus || result != e->kind) { result = MEDIA_AMBIGUOUS; break; }
            // A shared result must also cover sessions without an artist or exact installation.
            if (_wcsicmp(matchedArtist,e->artist)) matchedArtist[0] = 0;
            if (_wcsicmp(source,e->player)) source[0] = 0;
            continue;
        }
        found = TRUE;
        result = e->kind;
        StringCchCopyW(matchedArtist,512,e->artist);
        StringCchCopyW(source,MAX_PATH,e->player);
    }
    ReleaseSRWLockShared(&lock);
    return result;
}

// A fallback must identify one session, including its artist. An incomplete
// matching candidate makes the source ambiguous.
enum PlayerState smtc_player_state(const Song *song, const WCHAR *exe, int *position)
{
    enum PlayerState result = UNCERTAIN;
    *position = -1;
    AcquireSRWLockShared(&lock);
    if (song->title[0] && song->artist[0] && GetTickCount64()-updated<5000) {
        BOOL found = FALSE;
        for (UINT32 i=0; i<entryCount; ++i) {
            const Entry *e = &entries[i];
            if (!smtc_player_matches(e->player,exe) || _wcsicmp(e->title,song->title) ||
                (e->artist[0] && _wcsicmp(e->artist,song->artist))) continue;
            if (found || !e->artist[0] || e->state == UNCERTAIN) {
                result = UNCERTAIN;
                *position = -1;
                break;
            }
            found = TRUE;
            result = e->state;
            *position = e->position;
        }
    }
    ReleaseSRWLockShared(&lock);
    return result;
}
static BOOL title_matches_media(const WCHAR *title, const WCHAR *label, const WCHAR *media)
{
    if (!title[0]) return TRUE;
    if (label && label[0] && !_wcsicmp(title, label)) return TRUE;
    if (!media || !media[0]) return FALSE;
    const WCHAR *base = wcsrchr(media, L'\\');
    const WCHAR *slash = wcsrchr(media, L'/');
    if (slash && (!base || slash > base)) base = slash;
    base = base ? base + 1 : media;
    if (!_wcsicmp(title, base)) return TRUE;
    const WCHAR *dot = wcsrchr(base, L'.');
    if (dot && dot > base) {
        size_t stem = (size_t)(dot - base);
        if (wcslen(title) == stem && !_wcsnicmp(title, base, stem)) return TRUE;
    }
    return FALSE;
}

BOOL smtc_untagged_music(const WCHAR *exe, const WCHAR *label, const WCHAR *media)
{
    BOOL exactFound = FALSE, exactResult = FALSE;
    BOOL anyUntaggedMusic = FALSE;
    AcquireSRWLockShared(&lock);
    if (GetTickCount64() - updated < 5000) {
        for (UINT32 i = 0; i < entryCount; ++i) {
            const Entry *e = &entries[i];
            if (!smtc_player_matches(e->player, exe)) continue;
            BOOL missingMeta = !e->title[0] || !e->artist[0];
            if (title_matches_media(e->title, label, media)) {
                exactFound = TRUE;
                // MPC-HC falls back to the filename/playlist label for SMTC Title and
                // does not clear a previous track's SMTC Artist when the new file has none.
                if (e->kind == MEDIA_AUDIO) exactResult = TRUE;
                else if (e->kind == MEDIA_OTHER) { exactResult = FALSE; break; }
            }
            if (e->kind == MEDIA_AUDIO && missingMeta) anyUntaggedMusic = TRUE;
        }
    }
    ReleaseSRWLockShared(&lock);
    return exactFound ? exactResult : anyUntaggedMusic;
}

void smtc_close(void)
{
    if (thread) {
        SetEvent(stop);
        WaitForSingleObject(thread,INFINITE);
        CloseHandle(thread);
    }
    if (stop) CloseHandle(stop);
    if (refresh) CloseHandle(refresh);
    free(entries);
    entries = NULL;
    entryCount = 0;
    thread = stop = refresh = NULL;
}

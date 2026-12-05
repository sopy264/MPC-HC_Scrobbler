#include "theme.h"
#include "language.h"
#include "mpcapi.h"
#include "media.h"
#include "smtc.h"
#include "session.h"
#include "Resource.h"
#include <commdlg.h>
#include <strsafe.h>
#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <wchar.h>
#pragma comment(lib, "comdlg32.lib")

// MpcApi.h response IDs are consecutive from CMD_CONNECT through CMD_CURRENTMUTE.
#define RESPONSE_BASE 0x50000000u
// Commands the host sends to the player, see MpcApi.h.
#define MPC_CMD_GETSUBTITLETRACKS 0xa0003000u
#define MPC_CMD_GETAUDIOTRACKS 0xa0003001u
#define MPC_CMD_GETNOWPLAYING 0xa0003002u
#define MPC_CMD_GETPLAYLIST 0xa0003003u
#define MPC_CMD_GETCURRENTPOSITION 0xa0003004u
#define MPC_CMD_GETVERSION 0xa0003006u
#define MPC_CMD_GETCURRENTAUDIOTRACK 0xa0003007u
#define MPC_CMD_GETCURRENTSUBTITLETRACK 0xa0003008u
#define MPC_CMD_GETVOLUME 0xa0003009u
#define MPC_CMD_GETMUTE 0xa000300au
enum Field
{
    CONNECT,
    LOAD,
    MODE,
    NOW_PLAYING,
    SUBTITLES,
    AUDIO,
    PLAYLIST,
    POSITION,
    SEEK,
    END_STREAM,
    VERSION,
    DISCONNECT,
    AUDIO_INDEX,
    SUBTITLE_INDEX,
    VOLUME,
    MUTE,
    FIELD_COUNT
};
static const WCHAR *const names[] = {
    L"CONNECT",         L"STATE",      L"PLAYMODE",          L"NOWPLAYING",           L"LISTSUBTITLETRACKS",
    L"LISTAUDIOTRACKS", L"PLAYLIST",   L"CURRENTPOSITION",   L"NOTIFYSEEK",           L"NOTIFYENDOFSTREAM",
    L"VERSION",         L"DISCONNECT", L"CURRENTAUDIOTRACK", L"CURRENTSUBTITLETRACK", L"CURRENTVOLUME",
    L"CURRENTMUTE"};
typedef struct Peer
{
    struct Peer *next;
    HWND window;
    DWORD pid;
    WCHAR exe[MAX_PATH];
    BOOL connected;
    enum PlayerState wireMode, positionMode;
    ULONGLONG positionAt, baselineAt;
    double wirePosition, baselinePosition, observedRate;
    ULONGLONG nextAttempt, priority;
    Song song;
    ListenClock clock;
    MediaProbe probe;
    ResumeSession session;
    WCHAR *values[FIELD_COUNT]; // latest complete wire payload, including valid empty replies
} Peer;

static Peer *peers;
static HWND host, label, dialog;
static HWND displayedPeer;
static int displayedField;
static WCHAR *displayedValue;
static BOOL valueDeferred;
static ULONGLONG order;

// The player answers on the thread that called SendMessage, so every reply
// arrives on a foreign thread. Replies are copied and posted to the interface
// thread; only that thread ever touches the peer list.
typedef struct
{
    HWND sender;
    DWORD command;
} PayloadHeader;

typedef enum { POLL_ATTACH, POLL_COMMAND } PollKind;
typedef struct
{
    HWND window;
    PollKind kind;
    DWORD command;
} PollItem;

#define POLL_SLOTS 64
static SRWLOCK pollLock = SRWLOCK_INIT;
static PollItem pollItems[POLL_SLOTS];
static unsigned pollCount;
static HANDLE pollThread, pollStop, pollWake;

static Peer *lookup(HWND window)
{
    for (Peer *p = peers; p; p = p->next)
        if (p->window == window)
            return p;
    return NULL;
}

static BOOL player_path(HWND w, WCHAR *path)
{
    WCHAR cls[48];
    DWORD pid, size = MAX_PATH;
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcscmp(cls, L"MediaPlayerClassicW"))
        return FALSE;
    GetWindowThreadProcessId(w, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return FALSE;
    BOOL ok = QueryFullProcessImageNameW(process, 0, path, &size);
    CloseHandle(process);
    if (!ok)
        return FALSE;
    WCHAR *name = wcsrchr(path, L'\\');
    return name && (!_wcsicmp(name + 1, L"mpc-hc64.exe") || !_wcsicmp(name + 1, L"mpc-hc.exe"));
}

static Peer *viewed(void)
{
    if (!dialog)
        return NULL;
    LRESULT index = SendDlgItemMessageW(dialog, IDC_MPC_INSTANCE, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR)
        return NULL;
    return lookup((HWND)SendDlgItemMessageW(dialog, IDC_MPC_INSTANCE, CB_GETITEMDATA, index, 0));
}

static BOOL unpack(WCHAR *s, WCHAR *fields[5])
{
    WCHAR *dst = s;
    unsigned count = 1;
    fields[0] = s;
    for (const WCHAR *src = s; *src; ++src)
    {
        if (*src == L'\\' && src[1] == L'|')
            *dst++ = *++src;
        else if (*src == L'|')
        {
            if (count == 5)
                return FALSE;
            *dst++ = 0;
            fields[count++] = dst;
        }
        else
            *dst++ = *src;
    }
    *dst = 0;
    return count == 5;
}

static void show_value(void)
{
    if (!dialog)
        return;
    Peer *p = viewed();
    int field = (int)SendDlgItemMessageW(dialog, IDC_MPC_FIELDS, LB_GETCURSEL, 0, 0);
    WCHAR info[240];
    if (p)
        StringCchPrintfW(info, ARRAYSIZE(info), L"PID %lu    HWND %p    %s", p->pid, (void *)p->window,
                         p->connected ? tr(UI_player_connected) : tr(UI_player_waiting_handshake));
    else
        StringCchCopyW(info, ARRAYSIZE(info), tr(UI_player_waiting_start));
    SetDlgItemTextW(dialog, IDC_MPC_INFO, info);
    HWND edit = GetDlgItem(dialog, IDC_MPC_VALUE);
    HWND window = p ? p->window : NULL;
    DWORD start, end;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    if (displayedValue && displayedPeer == window && displayedField == field &&
        (GetCapture() == edit || start != end))
    {
        if (!valueDeferred)
            SetTimer(dialog, 1, 150, NULL);
        valueDeferred = TRUE;
        return;
    }
    if (valueDeferred)
    {
        KillTimer(dialog, 1);
        valueDeferred = FALSE;
    }
    const WCHAR *raw = p && field >= 0 && field < FIELD_COUNT ? p->values[field] : NULL;
    WCHAR *details = NULL;
    if (raw && field == NOW_PLAYING)
    {
        WCHAR *copy = _wcsdup(raw), *fields[5];
        if (copy && unpack(copy, fields))
        {
            size_t size = 2 * wcslen(raw) + 128;
            details = calloc(size, sizeof(WCHAR));
            if (details)
                StringCchPrintfW(details, size,
                                 tr(UI_api_track_details),
                                 fields[1][0] ? fields[1] : tr(UI_metadata_unavailable), fields[0][0] ? fields[0] : tr(UI_metadata_unavailable),
                                 fields[2], fields[3], fields[4], raw);
        }
        free(copy);
    }
    const WCHAR *value = details ? details : raw ? (*raw ? raw : tr(UI_api_empty_message)) : tr(UI_api_no_message);
    if (!displayedValue || displayedPeer != window || displayedField != field || wcscmp(displayedValue, value))
    {
        SetWindowTextW(edit, value);
        free(displayedValue);
        displayedValue = _wcsdup(value);
        displayedPeer = window;
        displayedField = field;
    }
    free(details);
}

static void list_instances(void)
{
    if (!dialog)
        return;
    Peer *selected = viewed();
    HWND combo = GetDlgItem(dialog, IDC_MPC_INSTANCE);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    int choice = 0;
    for (Peer *p = peers; p; p = p->next)
    {
        WCHAR title[256], entry[300];
        GetWindowTextW(p->window, title, ARRAYSIZE(title));
        StringCchPrintfW(entry, ARRAYSIZE(entry), L"%lu · %s", p->pid, title);
        int index = (int)SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)entry);
        if (index >= 0)
        {
            SendMessageW(combo, CB_SETITEMDATA, index, (LPARAM)p->window);
            if (p == selected)
                choice = index;
        }
    }
    SendMessageW(combo, CB_SETCURSEL, choice, 0);
    show_value();
}

static BOOL CALLBACK discover(HWND window, LPARAM unused)
{
    (void)unused;
    if (!IsWindow(window) || lookup(window))
        return TRUE;
    WCHAR path[MAX_PATH];
    if (!player_path(window, path))
        return TRUE;
    Peer *p = calloc(1, sizeof(*p));
    if (!p)
        return TRUE;
    StringCchCopyW(p->exe, ARRAYSIZE(p->exe), path);
    p->wireMode = p->positionMode = UNCERTAIN;
    p->window = window;
    GetWindowThreadProcessId(window, &p->pid);
    p->session.pid = p->pid;
    p->song = (Song){.state = UNCERTAIN, .position = -1};
    p->next = peers;
    peers = p;
    list_instances();
    return TRUE;
}

// New player windows arrive as creation events, so the periodic scan below is
// only a safety net rather than the primary discovery path.
static VOID CALLBACK on_window_created(HWINEVENTHOOK hook, DWORD type, HWND window,
                                        LONG object, LONG child, DWORD thread, DWORD time)
{
    (void)hook; (void)type; (void)object; (void)child; (void)thread; (void)time;
    // The hook also reports child windows; only top level windows matter here.
    if (window && GetAncestor(window, GA_ROOT) == window)
        discover(window, 0);
}

static HWINEVENTHOOK creationHook;

static void attach(HWND window)
{
    // Same-instance command-line forwarding layout used by MPC-HC's SendCommandLine:
    // DWORD argc followed by argc consecutive NUL-terminated UTF-16 arguments.
    struct
    {
        DWORD count;
        WCHAR args[48];
    } packet = {2, L"/slave"};
    size_t offset = ARRAYSIZE(L"/slave");
    StringCchPrintfW(packet.args + offset, ARRAYSIZE(packet.args) - offset, L"%u", HandleToUlong(host));
    COPYDATASTRUCT data = {
        0x6abe51, (DWORD)(sizeof(DWORD) + (offset + wcslen(packet.args + offset) + 1) * sizeof(WCHAR)),
        &packet};
    DWORD_PTR result;
    SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 250,
                        &result);
}

// Positions are whole seconds and the windows reply to separate one-second polls.
static BOOL synchronous(const Peer *a, const Peer *b)
{
    const Song *x = &a->song, *y = &b->song;
    return a != b && a->connected && b->connected &&
        (x->state == PLAYING || x->state == PAUSED) && x->state == y->state &&
        x->position >= 0 && y->position >= 0 && abs(x->position-y->position) <= 2 &&
        x->title[0] && x->artist[0] && !_wcsicmp(x->title,y->title) && !_wcsicmp(x->artist,y->artist) &&
        x->file[0] && !_wcsicmp(x->file,y->file) &&
        (!x->duration || !y->duration || x->duration == y->duration);
}

static enum MediaKind evidence(Peer *p, BOOL grouped)
{
    WCHAR artist[512] = L"", source[MAX_PATH] = L"";
    enum MediaKind kind = smtc_match(&p->song, p->exe, artist, source, grouped);
    if (kind == MEDIA_AMBIGUOUS) return p->probe.kind == MEDIA_UNKNOWN ? MEDIA_AMBIGUOUS : p->probe.kind;
    if (kind != MEDIA_UNKNOWN) {
        for (Peer *other = peers; other; other = other->next) {
            if (other == p || !other->connected || !smtc_player_matches(source,other->exe) ||
                _wcsicmp(other->song.title,p->song.title) || (artist[0] && _wcsicmp(other->song.artist,artist))) continue;
            if (!synchronous(p,other) || (other->probe.kind != MEDIA_UNKNOWN && other->probe.kind != kind))
                return p->probe.kind == MEDIA_UNKNOWN ? MEDIA_AMBIGUOUS : p->probe.kind;
        }
        return kind;
    }
    return p->probe.kind;
}

static enum MediaKind peer_kind(Peer *p)
{
    BOOL grouped = FALSE;
    for (Peer *other = peers; other; other = other->next)
        if (synchronous(p,other)) grouped = TRUE;
    enum MediaKind kind = evidence(p,grouped);
    if (!grouped || kind != MEDIA_UNKNOWN || p->probe.process) return kind;
    // Identical untyped playback can report as a group until the observations split.
    for (Peer *other = peers; other; other = other->next) {
        if (!synchronous(p,other)) continue;
        enum MediaKind otherKind = evidence(other,TRUE);
        if (otherKind == MEDIA_OTHER || otherKind == MEDIA_AMBIGUOUS || other->probe.process)
            return MEDIA_UNKNOWN;
    }
    return MEDIA_AUDIO;
}

static enum PlayerState effective_state(const Song *song, enum MediaKind kind)
{
    if (kind == MEDIA_OTHER) return INACTIVE;
    if ((song->state == PLAYING || song->state == PAUSED) &&
        (kind != MEDIA_AUDIO || !song->title[0] || !song->artist[0] || song->position < 0))
        return UNCERTAIN;
    return song->state;
}

static ListenClock appleClock;

void mpc_enable_apple(BOOL enabled)
{
    appleClock = (ListenClock){0};
    smtc_enable_apple(enabled);
}

// The regular one-second poll can land anywhere within the displayed second.
// Recheck the visible player near the next whole second using its last reply.
#define TIMER_MPC_POSITION 3
static HWND timedWindow;
static ULONGLONG timedPositionAt;

static void CALLBACK query_display_position(HWND window, UINT message, UINT_PTR timer, DWORD time)
{
    (void)message;
    (void)time;
    KillTimer(window, timer);
    Peer *p = lookup(timedWindow);
    if (p && p->song.state == PLAYING && IsWindowVisible(host) && !IsIconic(host))
        mpc_query(p->window, FALSE);
}

static void schedule_display_position(const Peer *p)
{
    if (!p || p->song.state != PLAYING || !p->positionAt || !IsWindowVisible(host) || IsIconic(host)) {
        if (timedWindow) KillTimer(host, TIMER_MPC_POSITION);
        timedWindow = NULL;
        return;
    }
    if (timedWindow == p->window && timedPositionAt == p->positionAt) return;
    double fraction = p->wirePosition - (int)p->wirePosition;
    double rate = p->observedRate > 0 ? p->observedRate : 1.0;
    ULONGLONG delay = (ULONGLONG)ceil((1.0 - fraction) * 1000.0 / rate) + 20;
    ULONGLONG age = GetTickCount64() - p->positionAt;
    UINT interval = (UINT)max(80ULL, delay > age ? delay - age : 0);
    if (SetTimer(host, TIMER_MPC_POSITION, interval, query_display_position)) {
        timedWindow = p->window;
        timedPositionAt = p->positionAt;
    }
}

static void update_presence(void)
{
    Peer *active = NULL;
    BOOL mpcMusic=FALSE;
    unsigned count = 0;
    for (Peer *p = peers; p; p = p->next)
    {
        if (!p->connected)
            continue;
        ++count;
        enum MediaKind kind=peer_kind(p);
        if (kind==MEDIA_AUDIO && p->song.state==PLAYING) mpcMusic=TRUE;
        if (effective_state(&p->song,kind) == PLAYING && (!active || p->priority > active->priority))
            active = p;
    }
    Song apple={0};
    if (smtc_apple_snapshot(&apple)) {
        if (apple.nonMusic) apple.state=INACTIVE;
        else if (!apple.title[0] || !apple.artist[0]) apple.state=UNCERTAIN;
        else if (mpcMusic && apple.state==PLAYING) apple.state=PAUSED;
    }
    lb_count(&appleClock,NULL,&apple,FALSE);
    if (active && !active->probe.process)
        lb_presence(&active->song);
    else
        lb_presence(apple.state==PLAYING ? &apple : NULL);
    Peer *shown = active;
    for (Peer *p = peers; !shown && p; p = p->next)
        if (p->connected) shown = p;
    schedule_display_position(shown);
    WCHAR text[2048];
    if (shown) {
        const Song *s = &shown->song;
        const WCHAR *state = s->state == PLAYING ? tr(UI_playback_playing) : s->state == PAUSED ? tr(UI_playback_paused) :
                             s->state == INACTIVE ? tr(UI_playback_stopped) : tr(UI_playback_unknown);
        WCHAR position[32] = L"—", duration[32] = L"—";
        if (s->position >= 0) StringCchPrintfW(position, ARRAYSIZE(position), L"%d:%02d", s->position / 60, s->position % 60);
        if (s->duration > 0) StringCchPrintfW(duration, ARRAYSIZE(duration), L"%d:%02d", s->duration / 60, s->duration % 60);
        WCHAR instance[80] = L"";
        if (count > 1) StringCchPrintfW(instance, ARRAYSIZE(instance), tr(UI_player_instance_count), count, shown->pid);
        StringCchPrintfW(text, ARRAYSIZE(text), tr(UI_track_details),
                         s->title[0] ? s->title : tr(UI_metadata_unavailable), s->artist[0] ? s->artist : tr(UI_metadata_unavailable),
                         s->album[0] ? s->album : shown->probe.error ? tr(shown->probe.error) : tr(UI_metadata_unavailable),
                         state, position, duration, instance);
    } else
        StringCchCopyW(text, ARRAYSIZE(text), tr(UI_mpc_waiting_connection));
    DWORD start, end;
    SendMessageW(label, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    if (start == end && GetCapture() != label) {
        WCHAR previous[2048];
        GetWindowTextW(label, previous, ARRAYSIZE(previous));
        if (wcscmp(previous, text)) SetWindowTextW(label, text);
    }
}

void mpc_refresh_language(void)
{
    update_presence();
    show_value();
}

static void share_receipts(Peer *p)
{
    for (Peer *other = peers; other; other = other->next) {
        if (synchronous(p,other) && p->clock.queued != other->clock.queued) {
            Peer *from = p->clock.queued ? p : other;
            Peer *to = from == p ? other : p;
            lb_share_receipt(&from->clock, &to->clock, &to->session, &to->song);
        }
    }
}

// Position replies normally arrive once per second. Briefly tolerate delayed
// polls, but never compare samples across a gap, seek, or track change.
#define POSITION_MAX_AGE 3500

static void reset_position(Peer *p)
{
    p->positionAt = p->baselineAt = 0;
    p->positionMode = UNCERTAIN;
    p->observedRate = 0;
    p->song.position = -1;
}

static void record_position(Peer *p, double pos, BOOL seek, ULONGLONG now)
{
    if (seek || !p->positionAt || now - p->positionAt >= POSITION_MAX_AGE)
        reset_position(p);
    if (p->baselineAt && now - p->baselineAt >= 750) {
        double delta = pos - p->baselinePosition;
        double elapsed = (now - p->baselineAt) / 1000.0;
        p->positionMode = delta == 0 ? PAUSED :
            delta > 0 && delta <= 3 * elapsed + 1 ? PLAYING : UNCERTAIN;
        p->observedRate = p->positionMode == PLAYING ? max(0.125, delta / elapsed) : 0;
        p->baselineAt = 0;
    }
    if (!p->baselineAt) {
        p->baselineAt = now;
        p->baselinePosition = pos;
    }
    p->positionAt = now;
    p->wirePosition = pos;
}

static void resolve_playback(Peer *p, ULONGLONG now)
{
    p->song.state = p->wireMode;
    if (p->positionAt && now - p->positionAt < POSITION_MAX_AGE) {
        p->song.position = (int)p->wirePosition;
        if (p->wireMode == UNCERTAIN) p->song.state = p->positionMode;
        return;
    }
    p->song.position = -1;
    if (!p->connected || p->wireMode == INACTIVE || !p->song.title[0] || !p->song.artist[0]) return;
    for (Peer *other = peers; other; other = other->next) {
        if (other != p && other->connected &&
            !_wcsicmp(other->song.title,p->song.title) &&
            (!other->song.artist[0] || !_wcsicmp(other->song.artist,p->song.artist))) return;
    }
    enum PlayerState fallback = smtc_player_state(&p->song, p->exe, &p->song.position);
    if (p->wireMode == UNCERTAIN) p->song.state = fallback;
}

static void count_peer(Peer *p)
{
    resolve_playback(p, GetTickCount64());
    enum MediaKind kind=peer_kind(p);
    Song s = p->song;
    s.state = effective_state(&p->song,kind);
    share_receipts(p);
    lb_count(&p->clock, &p->session, &s, kind == MEDIA_OTHER);
    share_receipts(p);
}

static BOOL seconds_value(const WCHAR *s, double *out)
{
    WCHAR *end;
    double n = wcstod(s, &end);
    if (s == end || *end || !isfinite(n) || n < 0 || n > INT_MAX)
        return FALSE;
    *out = n;
    return TRUE;
}

static void start_probe(MediaProbe *probe, const WCHAR *file)
{
    media_start(probe,file);
    if (probe->error == UI_ffprobe_not_found)
        PostMessageW(host, WM_FFPROBE_NOTICE, probe->error, 0);
}

// Applies one player reply. Runs on the interface thread only.
static BOOL apply_payload(HWND sender, DWORD command, const WCHAR *raw)
{
    Peer *p = lookup(sender);
    if (!p) return FALSE;
    enum Field f = (enum Field)(command - RESPONSE_BASE);
    if (!p->connected && f != CONNECT)
        return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(sender, &pid);
    if (pid != p->pid)
        return FALSE;
    if (f == CONNECT)
    {
        WCHAR *end;
        if (!p->nextAttempt || (DWORD)wcstoul(raw, &end, 10) != HandleToUlong(sender) || *end)
            return FALSE;
        if (!p->connected) {
            reset_position(p);
            p->wireMode = UNCERTAIN;
        }
        p->connected = TRUE;
        PostMessageW(host, WM_MPC_QUERY, TRUE, (LPARAM)sender);
    }
    WCHAR *value = _wcsdup(raw);
    if (!value)
        return FALSE;
    free(p->values[f]);
    p->values[f] = value;
    // Settle the synchronized interval before applying a seek, pause, track change or disconnect.
    if (f == NOW_PLAYING || f == MODE || f == LOAD || f == SEEK || f == DISCONNECT || f == END_STREAM)
        count_peer(p);
    switch (f)
    {
    case NOW_PLAYING: {
        WCHAR *copy = _wcsdup(raw), *parts[5];
        if (!copy)
            return FALSE;
        if (unpack(copy, parts))
        {
            Song next = {.position = -1, .state = p->song.state};
            if (SUCCEEDED(StringCchCopyW(next.title, ARRAYSIZE(next.title), parts[0])) &&
                SUCCEEDED(StringCchCopyW(next.artist, ARRAYSIZE(next.artist), parts[1])) &&
                SUCCEEDED(StringCchCopyW(next.file, ARRAYSIZE(next.file), parts[3])))
            {
                double duration;
                if (seconds_value(parts[4], &duration)) next.duration = (int)duration;
                if (wcscmp(next.file, p->song.file) || wcscmp(next.title, p->song.title) ||
                    wcscmp(next.artist, p->song.artist)) {
                    reset_position(p);
                    p->priority = ++order;
                }
                if (_wcsicmp(next.file, p->song.file) || (!p->probe.process && !p->probe.error && !p->song.album[0])) {
                    if (!wcsncmp(next.title, L"DVD - ", 6) && !wcschr(next.file, L'\\')) {
                        media_close(&p->probe);
                        p->probe.kind = MEDIA_OTHER;
                        p->probe.error = UI_media_not_audio;
                    } else start_probe(&p->probe, next.file);
                } else StringCchCopyW(next.album, ARRAYSIZE(next.album), p->song.album);
                p->song = next;
            }
            else {
                reset_position(p);
                p->song = (Song){.position = -1, .state = UNCERTAIN};
            }
        }
        free(copy);
        break;
    }
    case MODE:
        if (!wcscmp(raw, L"0"))
        {
            if (p->song.state != PLAYING)
                p->priority = ++order;
            p->wireMode = PLAYING;
        }
        else if (!wcscmp(raw, L"1"))
            p->wireMode = PAUSED;
        else if (!wcscmp(raw, L"2"))
            p->wireMode = INACTIVE;
        else
            break;
        break;
    case LOAD:
        if (!wcscmp(raw, L"2")) {
            if (p->wireMode == INACTIVE && !p->song.title[0]) p->wireMode = UNCERTAIN;
            PostMessageW(host, WM_MPC_QUERY, TRUE, (LPARAM)sender);
        }
        else {
            reset_position(p);
            p->wireMode = INACTIVE;
            media_close(&p->probe);
            p->song = (Song){.position = -1, .state = INACTIVE};
        }
        break;
    case POSITION:
    case SEEK: {
        double pos;
        if (seconds_value(raw, &pos))
            record_position(p, pos, f == SEEK, GetTickCount64());
        else
            reset_position(p);
        break;
    }
    case DISCONNECT:
        reset_position(p);
        p->connected = FALSE;
        p->nextAttempt = GetTickCount64() + 15000;
        p->wireMode = INACTIVE;
        break;
    case END_STREAM:
        reset_position(p);
        session_close(&p->session, TRUE);
        p->wireMode = INACTIVE;
        break;
    default:
        break;
    }
    if (f == NOW_PLAYING || f == MODE || f == LOAD || f == POSITION || f == SEEK || f == DISCONNECT ||
        f == END_STREAM)
    {
        count_peer(p);
        update_presence();
    }
    if (dialog && viewed() == p &&
        (f == CONNECT || f == DISCONNECT ||
         SendDlgItemMessageW(dialog, IDC_MPC_FIELDS, LB_GETCURSEL, 0, 0) == (LRESULT)f))
        show_value();
    return TRUE;
}

// The player answers on its own thread, so the reply is copied and posted to
// the interface thread before anything shared is touched.
BOOL mpc_receive(HWND sender, const COPYDATASTRUCT *data)
{
    if (!sender || !data || !data->lpData || data->cbData < sizeof(WCHAR) || data->cbData % sizeof(WCHAR) ||
        data->cbData > 2 * 1024 * 1024 || data->dwData < RESPONSE_BASE ||
        data->dwData >= RESPONSE_BASE + FIELD_COUNT)
        return FALSE;
    size_t n = data->cbData / sizeof(WCHAR);
    if (wcsnlen_s(data->lpData, n) != n - 1)
        return FALSE;
    PayloadHeader *header = malloc(sizeof(*header) + n * sizeof(WCHAR));
    if (!header)
        return FALSE;
    header->sender = sender;
    header->command = (DWORD)data->dwData;
    memcpy(header + 1, data->lpData, n * sizeof(WCHAR));
    if (!PostMessageW(host, WM_MPC_PAYLOAD, 0, (LPARAM)header))
    {
        free(header);
        return FALSE;
    }
    return TRUE;
}

void mpc_payload(WPARAM wParam, LPARAM lParam)
{
    (void)wParam;
    PayloadHeader *header = (PayloadHeader *)lParam;
    if (!header)
        return;
    apply_payload(header->sender, header->command, (const WCHAR *)(header + 1));
    free(header);
}

static void query(HWND window, DWORD command)
{
    WCHAR empty[] = L"";
    COPYDATASTRUCT data = {command, sizeof(empty), empty};
    DWORD_PTR result;
    SendMessageTimeoutW(window, WM_COPYDATA, (WPARAM)host, (LPARAM)&data, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
                        200, &result);
}

// Outgoing requests are sent by the worker so a busy player cannot stall the
// interface thread.
static void queue_poll(HWND window, PollKind kind, DWORD command)
{
    AcquireSRWLockExclusive(&pollLock);
    if (pollCount < POLL_SLOTS)
    {
        pollItems[pollCount].window = window;
        pollItems[pollCount].kind = kind;
        pollItems[pollCount].command = command;
        ++pollCount;
    }
    ReleaseSRWLockExclusive(&pollLock);
    if (pollWake)
        SetEvent(pollWake);
}

static DWORD WINAPI poll_worker(void *unused)
{
    (void)unused;
    HANDLE events[2] = { pollStop, pollWake };
    for (;;)
    {
        DWORD result = WaitForMultipleObjects(2, events, FALSE, 1000);
        if (result == WAIT_OBJECT_0)
            break;
        PollItem items[POLL_SLOTS];
        unsigned count;
        AcquireSRWLockExclusive(&pollLock);
        count = pollCount;
        memcpy(items, pollItems, count * sizeof(items[0]));
        pollCount = 0;
        ReleaseSRWLockExclusive(&pollLock);
        for (unsigned i = 0; i < count; ++i)
        {
            if (!IsWindow(items[i].window))
                continue;
            if (items[i].kind == POLL_ATTACH)
                attach(items[i].window);
            else
                query(items[i].window, items[i].command);
        }
    }
    return 0;
}

void mpc_query(HWND window, BOOL all)
{
    Peer *p = lookup(window);
    if (!p || !p->connected)
        return;
    if (all)
    {
        static const DWORD queries[] = {
            MPC_CMD_GETVERSION, MPC_CMD_GETNOWPLAYING, MPC_CMD_GETSUBTITLETRACKS,
            MPC_CMD_GETAUDIOTRACKS, MPC_CMD_GETPLAYLIST, MPC_CMD_GETCURRENTAUDIOTRACK,
            MPC_CMD_GETCURRENTSUBTITLETRACK, MPC_CMD_GETVOLUME, MPC_CMD_GETMUTE};
        for (size_t i=0; i<ARRAYSIZE(queries); ++i)
            queue_poll(window, POLL_COMMAND, queries[i]);
    }
    queue_poll(window, POLL_COMMAND, MPC_CMD_GETCURRENTPOSITION);
}

static void free_peer(Peer *p)
{
    for (unsigned i = 0; i < FIELD_COUNT; ++i)
        free(p->values[i]);
    lb_checkpoint(&p->clock, &p->session);
    media_close(&p->probe);
    session_close(&p->session, FALSE);
    free(p);
}

void mpc_tick(void)
{
    static ULONGLONG nextCleanup, nextScan;
    if (GetTickCount64() >= nextCleanup) {
        session_clean();
        nextCleanup = GetTickCount64() + 60000;
    }
    for (Peer **link = &peers; *link;)
    {
        Peer *p = *link;
        DWORD pid = 0;
        GetWindowThreadProcessId(p->window, &pid);
        if (pid != p->pid)
        {
            count_peer(p);
            *link = p->next;
            free_peer(p);
            list_instances();
        }
        else
            link = &p->next;
    }
    // Safety net for windows created before the hook was installed.
    if (GetTickCount64() >= nextScan)
    {
        nextScan = GetTickCount64() + 10000;
        EnumWindows(discover, 0);
    }
    for (Peer *p = peers; p; p = p->next)
    {
        if (!p->connected && GetTickCount64() >= p->nextAttempt)
        {
            p->nextAttempt = GetTickCount64() + 15000;
            queue_poll(p->window, POLL_ATTACH, 0);
        }
        else if (p->connected)
        {
            // The player only pushes a position when it seeks, so the current
            // one is asked for once per tick.
            mpc_query(p->window, FALSE);
            media_poll(&p->probe, &p->song);
            count_peer(p);
        }
    }
    update_presence();
}

void mpc_init(HWND window, HWND status)
{
    host = window;
    label = status;
    if (!pollStop)
        pollStop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!pollWake)
        pollWake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (pollStop && pollWake && !pollThread)
        pollThread = CreateThread(NULL, 0, poll_worker, NULL, 0, NULL);
    if (!creationHook)
        creationHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, NULL,
                                       on_window_created, 0, 0, WINEVENT_OUTOFCONTEXT);
}

// Re-runs the media probe for the current track after the probe program changes.
void mpc_reprobe(void)
{
    for (Peer *p = peers; p; p = p->next)
    {
        if (!p->song.file[0]) continue;
        media_close(&p->probe);
        p->song.album[0] = 0;
        start_probe(&p->probe, p->song.file);
    }
}

static void launch_player(void)
{
    WCHAR path[MAX_PATH] = L"";
    OPENFILENAMEW dlg = {.lStructSize = sizeof(dlg),
                         .hwndOwner = dialog,
                         .lpstrFilter = L"MPC-HC\0mpc-hc*.exe\0",
                         .lpstrFile = path,
                         .nMaxFile = MAX_PATH,
                         .Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR};
    if (!GetOpenFileNameW(&dlg))
        return;
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
        MessageBoxW(dialog, tr(UI_mpc_launch_failed), L"MPC-HC", MB_OK | MB_ICONERROR);
}

static INT_PTR CALLBACK details_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR color = theme_dialog(w,msg,wp,lp,10);
    if (color) return color;
    static int fixedWidth, minimumHeight, bottomMargin, buttonOffset;
    static UINT layoutDpi;
    switch (msg)
    {
    case WM_DPICHANGED: {
        UINT dpi = HIWORD(wp);
        if (layoutDpi && dpi != layoutDpi) {
            fixedWidth = MulDiv(fixedWidth, dpi, layoutDpi);
            minimumHeight = MulDiv(minimumHeight, dpi, layoutDpi);
            bottomMargin = MulDiv(bottomMargin, dpi, layoutDpi);
            buttonOffset = MulDiv(buttonOffset, dpi, layoutDpi);
        }
        layoutDpi = dpi;
        return FALSE; // Let the PMv2 dialog manager scale its font and controls.
    }
    case WM_GETMINMAXINFO:
        if (dialog == w && fixedWidth) {
            MINMAXINFO *limits = (MINMAXINFO *)lp;
            limits->ptMinTrackSize.x = limits->ptMaxTrackSize.x = fixedWidth;
            limits->ptMinTrackSize.y = minimumHeight;
            return TRUE;
        }
        break;
    case WM_SIZE:
        if (dialog == w && wp != SIZE_MINIMIZED) {
            HWND list = GetDlgItem(w, IDC_MPC_VALUE), button = GetDlgItem(w, IDCANCEL);
            RECT box, btn;
            GetWindowRect(list, &box);
            MapWindowPoints(NULL, w, (POINT *)&box, 2);
            GetWindowRect(button, &btn);
            MapWindowPoints(NULL, w, (POINT *)&btn, 2);
            SetWindowPos(list, NULL, 0, 0, box.right-box.left, max(1, HIWORD(lp)-bottomMargin-box.top),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            RECT fields;
            GetWindowRect(GetDlgItem(w, IDC_MPC_FIELDS), &fields);
            SetWindowPos(GetDlgItem(w, IDC_MPC_FIELDS), NULL, 0, 0, fields.right-fields.left,
                         max(1, HIWORD(lp)-bottomMargin-box.top), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            SetWindowPos(button, NULL, btn.left, HIWORD(lp)-buttonOffset, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return TRUE;
        }
        break;
    case WM_INITDIALOG: {
        language_dialog(w);
        dialog = w;
        layoutDpi = GetDpiForWindow(w);
        RECT window, client, box, btn;
        GetWindowRect(w, &window);
        GetClientRect(w, &client);
        GetWindowRect(GetDlgItem(w, IDC_MPC_VALUE), &box);
        MapWindowPoints(NULL, w, (POINT *)&box, 2);
        GetWindowRect(GetDlgItem(w, IDCANCEL), &btn);
        MapWindowPoints(NULL, w, (POINT *)&btn, 2);
        RECT button;
        GetClientRect(GetDlgItem(w, IDC_MPC_REFRESH), &button);
        HWND combo = GetDlgItem(w, IDC_MPC_INSTANCE);
        RECT field;
        GetWindowRect(combo, &field);
        int itemHeight = (int)SendMessageW(combo, CB_GETITEMHEIGHT, (WPARAM)-1, 0);
        SendMessageW(combo, CB_SETITEMHEIGHT, (WPARAM)-1,
                     max(1, itemHeight + button.bottom - (field.bottom-field.top)));
        fixedWidth = window.right-window.left;
        bottomMargin = client.bottom-box.bottom;
        buttonOffset = client.bottom-btn.top;
        minimumHeight = window.bottom-window.top-(box.bottom-box.top)+MulDiv(80, layoutDpi, 96);
        for (unsigned i = 0; i < FIELD_COUNT; ++i)
        {
            WCHAR item[96];
            StringCchPrintfW(item, ARRAYSIZE(item), L"0x%08X  CMD_%s", RESPONSE_BASE + i, names[i]);
            SendDlgItemMessageW(w, IDC_MPC_FIELDS, LB_ADDSTRING, 0, (LPARAM)item);
        }
        SendDlgItemMessageW(w, IDC_MPC_FIELDS, LB_SETCURSEL, NOW_PLAYING, 0);
        list_instances();
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDC_MPC_INSTANCE:
            if (HIWORD(wp) == CBN_SELCHANGE)
                show_value();
            return TRUE;
        case IDC_MPC_FIELDS:
            if (HIWORD(wp) == LBN_SELCHANGE)
                show_value();
            return TRUE;
        case IDC_MPC_REFRESH: {
            Peer *p = viewed();
            if (p)
            {
                if (!p->connected)
                    queue_poll(p->window, POLL_ATTACH, 0);
                else
                    PostMessageW(host, WM_MPC_QUERY, TRUE, (LPARAM)p->window);
            }
            return TRUE;
        }
        case IDC_MPC_USE:
            launch_player();
            return TRUE;
        case IDCANCEL:
            DestroyWindow(w);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(w);
        return TRUE;
    case WM_TIMER:
        if (wp == 1 && valueDeferred)
            show_value();
        return TRUE;
    case WM_DESTROY:
        free(displayedValue);
        displayedValue = NULL;
        valueDeferred = FALSE;
        dialog = NULL;
        return TRUE;
    }
    return FALSE;
}

void mpc_details(void)
{
    if (!dialog)
        CreateDialogW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_MPC_DETAILS), host, details_proc);
    if (dialog)
    {
        ShowWindow(dialog, SW_SHOW);
        SetForegroundWindow(dialog);
    }
}

BOOL mpc_dialog_message(MSG *msg)
{
    if (dialog && msg->hwnd == GetDlgItem(dialog, IDC_MPC_VALUE) &&
        msg->message == WM_KEYDOWN && msg->wParam == 'A' && GetKeyState(VK_CONTROL) < 0)
    {
        SendMessageW(msg->hwnd, EM_SETSEL, 0, -1);
        return TRUE;
    }
    return dialog && IsDialogMessageW(dialog, msg);
}
void mpc_shutdown(void)
{
    KillTimer(host, TIMER_MPC_POSITION);
    timedWindow = NULL;
    if (creationHook)
    {
        UnhookWinEvent(creationHook);
        creationHook = NULL;
    }
    if (pollStop)
        SetEvent(pollStop);
    if (pollThread)
    {
        WaitForSingleObject(pollThread, INFINITE);
        CloseHandle(pollThread);
        pollThread = NULL;
    }
    if (pollStop)
    {
        CloseHandle(pollStop);
        pollStop = NULL;
    }
    if (pollWake)
    {
        CloseHandle(pollWake);
        pollWake = NULL;
    }
    if (dialog)
        DestroyWindow(dialog);
    while (peers)
    {
        Peer *next = peers->next;
        count_peer(peers);
        free_peer(peers);
        peers = next;
    }
    smtc_close();
}

#include "language.h"
#include "listenbrainz.h"
#include "session.h"
#include "outbox.h"
#include "app_version.h"
#include <winhttp.h>
#include "log_store.h"
#include "token_store.h"
#include <strsafe.h>
#include <time.h>
#include <stdlib.h>
#include <limits.h>
#include <wchar.h>
#include <cjson/cJSON.h>

#define CLIENT "MPCHC-Scrobbler"
enum Action { VALIDATE, NOW, CLEAR, SINGLE };
typedef struct Job {
    struct Job *next;
    enum Action action;
    Song song;
    time_t start;
    LONG revision;
    HANDLE record;
    ULONGLONG due;
    DWORD backoff;
    WCHAR token[129];
} Job;

static HWND owner;
static SRWLOCK lock = SRWLOCK_INIT;
static SRWLOCK accountLock = SRWLOCK_INIT;
static HANDLE wake, shutdownEvent, thread;
static Job *head, *tail;
typedef struct {
    UiString key, suffix;
    const WCHAR *prefix;
    WCHAR argument[512];
    DWORD code;
} StatusText;
static WCHAR credential[129];
static StatusText message, validationNotice;
static BOOL enabled, checking;

static ULONGLONG noticeUntil;
static WCHAR accountName[128];
static LONG generation, presenceRevision, validationRevision;

static void record_submit(const Job *job, DWORD code)
{
    if (job->action != SINGLE && job->action != NOW) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    WCHAR host[MAX_COMPUTERNAME_LENGTH + 1], result[48], line[1400];
    DWORD size = ARRAYSIZE(host);
    if (!GetComputerNameW(host, &size)) StringCchCopyW(host, ARRAYSIZE(host), L"-");
    if (code) StringCchPrintfW(result, ARRAYSIZE(result), L"HTTP %lu", code);
    else StringCchCopyW(result, ARRAYSIZE(result), L"no HTTP response");
    StringCchPrintfW(line, ARRAYSIZE(line),
        L"%04u-%02u-%02u %02u:%02u:%02u %s MPCHC-Scrobbler[%lu]: %s submit-listens %s (%s) %s — %s",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, host, GetCurrentProcessId(),
        code == 200 ? L"INFO" : L"ERROR", job->action == NOW ? L"playing_now" : L"single",
        result, job->song.artist, job->song.title);
    BOOL saved = log_write(line);
    PostMessageW(owner, WM_LB_LOG, !saved, 0);
}

static void status(StatusText text)
{
    AcquireSRWLockExclusive(&lock);
    noticeUntil = 0;
    message = text;
    ReleaseSRWLockExclusive(&lock);
    PostMessageW(owner, WM_LB_STATUS, 0, 0);
}

static void append_job(Job *job)
{
    AcquireSRWLockExclusive(&lock);
    job->next = NULL;
    if (tail) tail->next = job;
    else head = job;
    tail = job;
    ReleaseSRWLockExclusive(&lock);
    SetEvent(wake);
}

static BOOL queue_job(enum Action action, const Song *song, time_t start, const WCHAR *specificToken, HANDLE record)
{
    Job *job = calloc(1, sizeof(*job));
    if (!job) { status((StatusText){.key=UI_network_out_of_memory}); return FALSE; }
    job->action = action;
    if (!specificToken && (action == CLEAR || action == NOW))
        job->revision = InterlockedIncrement(&presenceRevision);
    if (song) job->song = *song;
    job->start = start;
    AcquireSRWLockExclusive(&lock);
    StringCchCopyW(job->token, ARRAYSIZE(job->token), specificToken ? specificToken : credential);
    ReleaseSRWLockExclusive(&lock);
    if (action == VALIDATE) job->revision = InterlockedIncrement(&validationRevision);
    if (action == SINGLE) {
        job->record = record ? record : outbox_save(accountName, song, start);
        if (!job->record) {
            SecureZeroMemory(job->token, sizeof(job->token));
            free(job);
            status((StatusText){.key=UI_outbox_failed});
            return FALSE;
        }
    }
    job->backoff = 2;
    append_job(job);
    return TRUE;
}

static BOOL enqueue(enum Action action, const Song *song, time_t start)
{
    return queue_job(action, song, start, NULL, NULL);
}

static BOOL recover_job(HANDLE record, const Song *song, int64_t start, const WCHAR *token)
{
    return queue_job(SINGLE, song, (time_t)start, token, record);
}

static void free_job(Job *job)
{
    if (job->record) CloseHandle(job->record);
    SecureZeroMemory(job->token, sizeof(job->token));
    free(job);
}

// Called under the queue lock, between network requests or on account removal.
static void release_singles(void)
{
    Job **link = &head;
    tail = NULL;
    while (*link) {
        Job *j = *link;
        if (j->action == SINGLE) {
            *link = j->next;
            free_job(j);
        } else {
            tail = j;
            link = &j->next;
        }
    }
}

static void advance(ListenClock *c, ULONGLONG now)
{
    Song *last = &c->last;
    if (last->state == PLAYING && c->tick && now >= c->tick && now - c->tick <= 5000) {
        c->heard += now - c->tick;
        ULONGLONG threshold = listen_threshold(last->duration);
        if (!c->queued && c->heard >= threshold)
            c->queued = enqueue(SINGLE, last, (time_t)c->started);
    }
    c->tick = 0;
}

void lb_checkpoint(ListenClock *c, ResumeSession *session)
{
    ULONGLONG ticks;
    QueryUnbiasedInterruptTime(&ticks);
    AcquireSRWLockShared(&accountLock);
    if (generation && generation == c->account && c->started) {
        advance(c, ticks / 10000);
        session_save(session, c, accountName, TRUE);
    }
    ReleaseSRWLockShared(&accountLock);
}

// One clock per playback instance. Network presence belongs to the account.
static void track(ListenClock *c, const Song *song, ULONGLONG now, time_t utc)
{
    LONG account = InterlockedCompareExchange(&generation, 0, 0);
    if (!account || c->account != account) *c = (ListenClock){.account = account};
    if (!account) return;
    Song *last = &c->last;
    BOOL same = c->started && !wcscmp(last->title, song->title) && !wcscmp(last->artist, song->artist)
        && (!song->appleMusic || !wcscmp(last->album,song->album))
        && (!last->file[0] || !song->file[0] || !wcscmp(last->file, song->file));
    advance(c, now);
    if (song->state == UNCERTAIN) { c->tick = 0; return; }
    if (!same || song->state == INACTIVE) {
        c->heard = 0;
        c->started = 0;
        c->queued = FALSE;
    }
    if (!c->started && song->state == PLAYING) c->started = utc;
    c->last = *song;
    c->tick = now;
}

void lb_count(ListenClock *c, ResumeSession *session, const Song *song, BOOL nonMusic)
{
    ULONGLONG ticks;
    QueryUnbiasedInterruptTime(&ticks);
    AcquireSRWLockShared(&accountLock);
    if (!session) {
        // Streaming sessions have no local file identity for disk checkpoints.
        track(c, song, ticks / 10000, time(NULL));
        ReleaseSRWLockShared(&accountLock);
        return;
    }
    LONG account = generation;
    if (c->account != account) {
        session_close(session, FALSE);
        *c = (ListenClock){.account = account};
    }
    BOOL active = song->state == PLAYING || song->state == PAUSED;
    BOOL changed = _wcsicmp(c->last.file, song->file) != 0;
    if (c->started && c->tick && (changed || !active || song->state != c->last.state)) {
        advance(c, ticks / 10000);
        session_save(session, c, accountName, TRUE);
    }
    if (nonMusic) session_close(session, TRUE);
    else if (account && (song->state == PLAYING || (active && c->started)) && song->position >= 0 &&
             (!session->handle || changed || !c->started)) {
        if (session->handle && (changed || !c->started)) session_close(session, FALSE);
        session_open(session, c, song, accountName);
    }
    track(c, song, ticks / 10000, time(NULL));
    if (active) session_save(session, c, accountName, FALSE);
    else if (session->handle && GetTickCount64() - session->savedAt >= 86400000)
        session_close(session, TRUE);
    ReleaseSRWLockShared(&accountLock);
}

// A receipt belongs to this playback of this track and account. Each window
// retains its own heard time so splitting cannot add unobserved listening time.
void lb_share_receipt(const ListenClock *from, ListenClock *to, ResumeSession *session, const Song *song)
{
    AcquireSRWLockShared(&accountLock);
    if (generation && from->account == generation && to->account == generation &&
        from->started && to->started && from->queued && !to->queued &&
        !_wcsicmp(from->last.file,song->file) && !_wcsicmp(to->last.file,song->file) &&
        !_wcsicmp(from->last.title,song->title) && !_wcsicmp(to->last.title,song->title) &&
        !_wcsicmp(from->last.artist,song->artist) && !_wcsicmp(to->last.artist,song->artist)) {
        to->queued = TRUE;
        session_save(session,to,accountName,TRUE);
    }
    ReleaseSRWLockShared(&accountLock);
}

void lb_presence(const Song *song)
{
    static LONG previousAccount;
    static Song current;
    AcquireSRWLockShared(&accountLock);
    LONG account = InterlockedCompareExchange(&generation, 0, 0);
    if (account != previousAccount) {
        current = (Song){0};
        previousAccount = account;
    }
    if (account && song && song->state == PLAYING) {
        if (current.state != PLAYING || current.appleMusic != song->appleMusic ||
            (song->appleMusic && _wcsicmp(current.album,song->album)) ||
            _wcsicmp(current.title, song->title) || _wcsicmp(current.artist, song->artist) ||
            _wcsicmp(current.file, song->file)) {
            if (enqueue(NOW, song, 0)) current = *song;
        }
    } else if (account && current.state == PLAYING && enqueue(CLEAR, NULL, 0)) {
        current = (Song){0};
    }
    ReleaseSRWLockShared(&accountLock);
}

static BOOL add_text(cJSON *object, const char *name, const WCHAR *wide)
{
    char utf8[2048];
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, utf8, sizeof(utf8), NULL, NULL)
        && cJSON_AddStringToObject(object, name, utf8);
}

static char *payload(const Job *j)
{
    cJSON *root = cJSON_CreateObject();
    char *body = NULL;
    if (!root) return NULL;
    if (j->action == CLEAR) {
        if (!cJSON_AddStringToObject(root, "client", CLIENT)) goto done;
    } else {
        cJSON *array = cJSON_AddArrayToObject(root, "payload");
        cJSON *listen = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(array, listen)) { cJSON_Delete(listen); goto done; }
        cJSON *meta = cJSON_AddObjectToObject(listen, "track_metadata");
        cJSON *info = cJSON_AddObjectToObject(meta, "additional_info");
        if (!cJSON_AddStringToObject(root, "listen_type", j->action == NOW ? "playing_now" : "single")
            || !add_text(meta, "track_name", j->song.title) || !add_text(meta, "artist_name", j->song.artist)
            || !cJSON_AddStringToObject(info, "submission_client", CLIENT)
            || !cJSON_AddStringToObject(info, "media_player", j->song.appleMusic ? "Apple Music" : "MPC-HC")) goto done;
        if (j->song.album[0] && !add_text(meta, "release_name", j->song.album)) goto done;
        if (j->song.duration > 0 && !cJSON_AddNumberToObject(info, "duration_ms", j->song.duration * 1000.0)) goto done;
        if (j->action == SINGLE && !cJSON_AddNumberToObject(listen, "listened_at", (double)j->start)) goto done;
    }
    body = cJSON_PrintUnformatted(root);
done:
    cJSON_Delete(root);
    return body;
}

typedef struct { DWORD code, wait; char body[8192]; } Response;
static void request(HINTERNET conn, const Job *j, Response *res)
{
    BOOL validate = j->action == VALIDATE;
    const WCHAR *path = validate ? L"/1/validate-token" :
        j->action == CLEAR ? L"/1/playing-now/delete" : L"/1/submit-listens";
    HINTERNET req = WinHttpOpenRequest(conn, validate ? L"GET" : L"POST", path,
        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req) return;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
    WCHAR headers[256];
    HRESULT headerResult = StringCchPrintfW(headers, ARRAYSIZE(headers), L"Authorization: Token %s\r\nContent-Type: application/json\r\n", j->token);
    char *body = validate ? NULL : payload(j);
    DWORD length = body ? (DWORD)strlen(body) : 0;
    if (SUCCEEDED(headerResult) && (validate || body) && WinHttpSendRequest(req, headers, (DWORD)wcslen(headers), body, length, length, 0)
        && WinHttpReceiveResponse(req, NULL)) {
        DWORD size = sizeof(res->code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            NULL, &res->code, &size, NULL);
        DWORD remaining = 1;
        size = sizeof(remaining);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM | WINHTTP_QUERY_FLAG_NUMBER,
            L"X-RateLimit-Remaining", &remaining, &size, NULL);
        if (!remaining || res->code == 429) {
            // The header is untrusted and its unit is ambiguous. Treat it as
            // seconds and refuse anything outside a sane window.
            DWORD reset = 0;
            size = sizeof(reset);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM | WINHTTP_QUERY_FLAG_NUMBER,
                    L"X-RateLimit-Reset-In", &reset, &size, NULL) && size == sizeof(reset) &&
                reset >= 1 && reset <= 3600) res->wait = reset;
            else res->wait = 1;
        }
        if (validate && res->code == 200) {
            DWORD used = 0, got;
            while (used < sizeof(res->body)-1 && WinHttpReadData(req, res->body + used,
                (DWORD)sizeof(res->body)-1-used, &got) && got) used += got;
            res->body[used] = 0;
        }
    }
    SecureZeroMemory(headers, sizeof(headers));
    cJSON_free(body);
    WinHttpCloseHandle(req);
}

static void validated(Response *r, const WCHAR *candidate)
{
    cJSON *json = cJSON_Parse(r->body);
    BOOL valid = r->code == 200 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "valid"));
    StatusText text = {0};
    WCHAR name[128] = L"";
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "user_name"));
    if (user) {
        int written = MultiByteToWideChar(CP_UTF8, 0, user, -1, name, ARRAYSIZE(name));
        if (written <= 0) name[0] = 0;
    }
    valid = valid && name[0];
    text.key = valid ? UI_verified_mpc : UI_verification_failed;
    StringCchCopyW(text.argument, ARRAYSIZE(text.argument), name);
    text.code = r->code;
    cJSON_Delete(json);
    AcquireSRWLockExclusive(&accountLock);
    AcquireSRWLockExclusive(&lock);
    WCHAR previous[129] = L"";
    static LONG accountSequence;
    BOOL saveFailed = valid && token_save(candidate);
    if (saveFailed)
        text.suffix = UI_token_save_warning;
    checking = FALSE;
    if (valid && (!enabled || wcscmp(credential, candidate))) {
        release_singles();
        StringCchCopyW(accountName, ARRAYSIZE(accountName), name);

        StringCchCopyW(previous, ARRAYSIZE(previous), credential);
        StringCchCopyW(credential, ARRAYSIZE(credential), candidate);
        enabled = TRUE;
        InterlockedIncrement(&presenceRevision);
        InterlockedExchange(&generation, ++accountSequence);
    } else if (!valid && enabled) {
        text.suffix = UI_previous_account_active;
    }
    if (valid) {
        validationNotice = text;
        noticeUntil = GetTickCount64() + 5000;
        message = (StatusText){.key=UI_monitoring_mpc, .suffix=text.suffix};
    } else {
        noticeUntil = 0;
        message = text;
    }
    ReleaseSRWLockExclusive(&lock);
    if (previous[0]) queue_job(CLEAR, NULL, 0, previous, NULL);
    ReleaseSRWLockExclusive(&accountLock);
    if (valid && !outbox_recover(name, candidate, recover_job))
        status((StatusText){.key=UI_outbox_failed});
    SecureZeroMemory(previous, sizeof(previous));
    PostMessageW(owner, WM_LB_STATUS, 0, 0);
}

// A job's retry delay is private. Only the server rate limit and the
// minimum request interval apply to other jobs.
static Job *take_ready(ULONGLONG now, ULONGLONG nextCall, DWORD *timeout)
{
    Job *best = NULL, *before = NULL, *prev = NULL;
    ULONGLONG first = ULLONG_MAX;
    AcquireSRWLockExclusive(&lock);
    for (Job *j = head; j; prev = j, j = j->next) {
        ULONGLONG due = max(nextCall, j->due);
        first = min(first, due);
        if (due <= now && (!best || j->action == VALIDATE)) {
            best = j;
            before = prev;
            if (j->action == VALIDATE) break;
        }
    }
    if (best) {
        if (before) before->next = best->next;
        else head = best->next;
        if (tail == best) tail = before;
    }
    ReleaseSRWLockExclusive(&lock);
    *timeout = first == ULLONG_MAX ? INFINITE : first <= now ? 0 : (DWORD)min(first - now, MAXDWORD-1);
    return best;
}

static void retry_later(Job *j)
{
    j->due = GetTickCount64() + 1000ULL * j->backoff;
    j->backoff = min(j->backoff * 2, 60);
    append_job(j);
}

static DWORD WINAPI network(void *unused)
{
    (void)unused;
    HINTERNET http = NULL, conn = NULL;
    HANDLE events[] = {shutdownEvent, wake};
    ULONGLONG nextCall = 0;
    Response res;
    WCHAR remoteToken[129] = L"";
    for (;;) {
        if (WaitForSingleObject(shutdownEvent, 0) == WAIT_OBJECT_0) break;
        DWORD timeout;
        Job *j = take_ready(GetTickCount64(), nextCall, &timeout);
        if (!j) { WaitForMultipleObjects(2, events, FALSE, timeout); continue; }
        if (j->action == VALIDATE) {
            AcquireSRWLockExclusive(&lock);
            BOOL current = j->revision == validationRevision;
            if (current) checking = TRUE;
            ReleaseSRWLockExclusive(&lock);
            if (!current) { free_job(j); continue; }
        } else if (j->record) {
            // A logout can race a recovery scan or an in-flight retry. Releasing
            // the claim keeps the listen available for its account's next login.
            AcquireSRWLockShared(&lock);
            BOOL current = enabled && !wcscmp(credential, j->token);
            ReleaseSRWLockShared(&lock);
            if (!current) { free_job(j); continue; }
        } else if (j->revision && j->revision != InterlockedCompareExchange(&presenceRevision, 0, 0)) {
            free_job(j);
            continue;
        }
        if (!http) {
            http = WinHttpOpen(L"MPCHC-Scrobbler/" TEXT(APP_VERSION_TEXT), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
            if (http) WinHttpSetTimeouts(http, 4000, 4000, 5000, 5000);
        }
        if (http && !conn) conn = WinHttpConnect(http, L"api.listenbrainz.org", INTERNET_DEFAULT_HTTPS_PORT, 0);
        ZeroMemory(&res, sizeof(res));
        if (j->action == NOW) StringCchCopyW(remoteToken, ARRAYSIZE(remoteToken), j->token);
        if (conn) request(conn, j, &res);
        record_submit(j, res.code);
        DWORD delay = res.wait < 1 ? 1 : res.wait;
        nextCall = GetTickCount64() + delay * 1000ULL;
        BOOL retry = !res.code || res.code == 408 || res.code == 429 || res.code >= 500;
        if (j->action == VALIDATE) {
            validated(&res, j->token);
            if (retry) retry_later(j);
            else free_job(j);
            continue;
        }
        if (res.code == 200 || (j->action == CLEAR && res.code == 404)) {
            BOOL acknowledged = !j->record || outbox_ack(j->record);
            if (j->action == CLEAR && !wcscmp(remoteToken, j->token)) SecureZeroMemory(remoteToken, sizeof(remoteToken));
            AcquireSRWLockExclusive(&lock);
            if (enabled && !wcscmp(credential, j->token)) {
                if (j->action == SINGLE || j->revision == InterlockedCompareExchange(&presenceRevision, 0, 0)) {
                    message = (StatusText){.key=j->action == SINGLE ? UI_listen_submitted :
                        j->action == NOW ? UI_now_playing_submitted : UI_now_playing_cleared};
                    StringCchCopyW(message.argument, ARRAYSIZE(message.argument), j->song.title);
                }
            }
            ReleaseSRWLockExclusive(&lock);
            PostMessageW(owner, WM_LB_STATUS, 0, 0);
            if (!acknowledged) status((StatusText){.key=UI_outbox_failed});
            free_job(j);
            continue;
        }
        const WCHAR *kind = j->action == SINGLE ? L"single" : j->action == NOW ? L"playing_now" : L"playing-now/delete";
        status((StatusText){.key=retry ? UI_submission_retry : UI_submission_failed,
                            .prefix=kind, .code=res.code});
        if (retry) { retry_later(j); continue; }
        free_job(j);
    }
    if (remoteToken[0] && conn) {
        // Normal exit also ends this client's presence.
        ULONGLONG now = GetTickCount64();
        if (nextCall <= now + 1000) {
            if (nextCall > now) Sleep((DWORD)(nextCall - now));
            Job clear = { .action = CLEAR };
            StringCchCopyW(clear.token, ARRAYSIZE(clear.token), remoteToken);
            ZeroMemory(&res, sizeof(res));
            if (clear.token[0]) request(conn, &clear, &res);
            SecureZeroMemory(clear.token, sizeof(clear.token));
        }
    }
    SecureZeroMemory(remoteToken, sizeof(remoteToken));
    if (conn) WinHttpCloseHandle(conn);
    if (http) WinHttpCloseHandle(http);
    return 0;
}

BOOL lb_start(HWND window)
{
    owner = window;
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    shutdownEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (wake && shutdownEvent) thread = CreateThread(NULL, 0, network, NULL, 0, NULL);
    return thread != NULL;
}

void lb_validate(const WCHAR *token)
{
    if (!thread) return;
    size_t n = wcslen(token);
    if (!n || n >= ARRAYSIZE(credential) || wcsspn(token,
        L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != n) {
        status((StatusText){.key=UI_token_invalid}); return;
    }
    AcquireSRWLockExclusive(&lock);
    if (checking) { ReleaseSRWLockExclusive(&lock); return; }
    checking = TRUE;
    ReleaseSRWLockExclusive(&lock);
    status((StatusText){.key=UI_token_verifying});
    if (!queue_job(VALIDATE, NULL, 0, token, NULL)) {
        AcquireSRWLockExclusive(&lock);
        checking = FALSE;
        ReleaseSRWLockExclusive(&lock);
    }
}

void lb_token_cleared(void)
{
    WCHAR previous[129];
    AcquireSRWLockExclusive(&lock);
    if (checking) { ReleaseSRWLockExclusive(&lock); return; }
    InterlockedIncrement(&validationRevision);
    release_singles();
    DWORD err = token_forget();
    StringCchCopyW(previous, ARRAYSIZE(previous), credential);
    SecureZeroMemory(credential, sizeof(credential));
    enabled = FALSE;

    InterlockedExchange(&generation, 0);
    InterlockedIncrement(&presenceRevision);
    ReleaseSRWLockExclusive(&lock);
    if (previous[0]) queue_job(CLEAR, NULL, 0, previous, NULL);
    SecureZeroMemory(previous, sizeof(previous));
    status((StatusText){.key=err ? UI_token_delete_failed : UI_token_removed});
}

BOOL lb_has_status(void)
{
    AcquireSRWLockShared(&lock);
    BOOL present = message.key != UI_none;
    ReleaseSRWLockShared(&lock);
    return present;
}

BOOL lb_display(HWND label, HWND token, HWND button, BOOL appleEnabled)
{
    WCHAR text[1600];
    AcquireSRWLockShared(&lock);
    BOOL edit = !checking;
    BOOL connected = enabled;
    ULONGLONG now = GetTickCount64();
    UINT remaining = noticeUntil > now ? (UINT)(noticeUntil - now) : 0;
    StatusText current = remaining ? validationNotice : message;
    ReleaseSRWLockShared(&lock);
    WCHAR detail[1200];
    UiString key = current.key ? current.key : UI_account_disconnected;
    if (appleEnabled) {
        if (!current.key || key == UI_monitoring_mpc) key=UI_monitoring_smtc;
        else if (key == UI_verified_mpc) key=UI_verified_smtc;
    }
    if (key == UI_verified_mpc || key == UI_verified_smtc || key == UI_now_playing_submitted || key == UI_listen_submitted) StringCchPrintfW(detail,ARRAYSIZE(detail),tr(key),current.argument);
    else if (key == UI_verification_failed || key == UI_submission_retry || key == UI_submission_failed) StringCchPrintfW(detail,ARRAYSIZE(detail),tr(key),current.code);
    else StringCchCopyW(detail,ARRAYSIZE(detail),tr(key));
    StringCchPrintfW(text,ARRAYSIZE(text),L"%s%s%s%s",current.prefix ? current.prefix : L"",
                     current.prefix ? L" · " : L"",detail,current.suffix ? tr(current.suffix) : L"");
    if (remaining) SetTimer(owner, TIMER_LB_USERNAME, remaining, NULL);
    else KillTimer(owner, TIMER_LB_USERNAME);
    EnableWindow(token, edit);
    EnableWindow(button, edit);
    SetWindowTextW(label, text);
    return connected;
}

void lb_stop(void)
{
    if (shutdownEvent) SetEvent(shutdownEvent);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    while (head) { Job *next = head->next; free_job(head); head = next; }
    if (wake) CloseHandle(wake);
    if (shutdownEvent) CloseHandle(shutdownEvent);
    SecureZeroMemory(credential, sizeof(credential));
}

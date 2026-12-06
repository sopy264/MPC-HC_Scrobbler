#include "theme.h"
#include "storage.h"
#include "language.h"
// MPCHC-Scrobbler.c : 定义应用程序的入口点。
//

#include "framework.h"
#include "app_version.h"
#include <wchar.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include "media.h"
#include "MPCHC-Scrobbler.h"
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

#include "mpcapi.h"
#include "smtc.h"
static HWND apiLabel, appleLabel, mpcHeading, appleHeading;
static BOOL appleEnabled;
#include "listenbrainz.h"
#include "token_store.h"
#include "log_store.h"
#include "log_view.h"
static HWND mainWindow, account, setupButton;
#define WM_TRAY_ICON (WM_APP + 49)
static UINT taskbarCreated;
static BOOL trayEnabled, trayAvailable, probeNoticePending, autostartLaunch;
static HWND token, verify, lbStatus;

static HWND logList, logTitle, tokenTitle;
enum FontPart { TOKEN_LABEL, TOKEN_INPUT, VERIFY_BUTTON, STATUS_TEXT, PLAYING_TEXT, LOG_LABEL, LOG_TEXT, FONT_COUNT };
static HFONT fonts[FONT_COUNT];
static const int offsets[FONT_COUNT] = {1,1,1,1,2,0,0};
static int statusTop, playingTop, logHeader;
static DWORD showLog = TRUE;
static UINT uiDpi = 96;
#ifdef _DEBUG
static DWORD customPoints[FONT_COUNT], displayPoints[FONT_COUNT]; // tenths of a point
#endif

static int px(int logical)
{
    return MulDiv(logical, uiDpi, 96);
}

static void apply_fonts(HWND window, BOOL accountFonts)
{
    UINT dpi = GetDpiForWindow(window);
    NONCLIENTMETRICSW metrics = {.cbSize = sizeof(metrics)};
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
    HWND controls[] = {tokenTitle, token, verify, lbStatus, apiLabel, logTitle, logList};
    int logHeight = px(log_row_height());
    int statusHeight = px(14), titleHeight = px(20);
    for (int i = accountFonts ? TOKEN_LABEL : STATUS_TEXT; i < (accountFonts ? STATUS_TEXT : FONT_COUNT); ++i) {
        LOGFONTW face = metrics.lfMessageFont;
        int points = i == VERIFY_BUTTON ? 90 : i == STATUS_TEXT ? 90 : i == LOG_TEXT ? 80 : i == PLAYING_TEXT ? 105 :
                     10 * (MulDiv(abs(face.lfHeight), 72, dpi) + offsets[i]);
#ifdef _DEBUG
        if (customPoints[i]) points = customPoints[i];
        displayPoints[i] = points;
#endif
        face.lfHeight = -MulDiv(points, dpi, 720);
        HFONT font = CreateFontIndirectW(&face);
        if (!font) continue;
        SendMessageW(controls[i], WM_SETFONT, (WPARAM)font, TRUE);
        if (i == PLAYING_TEXT) SendMessageW(appleLabel, WM_SETFONT, (WPARAM)font, TRUE);
        if (i == LOG_LABEL) {
            SendMessageW(mpcHeading, WM_SETFONT, (WPARAM)font, TRUE);
            SendMessageW(appleHeading, WM_SETFONT, (WPARAM)font, TRUE);
        }
        if (fonts[i]) DeleteObject(fonts[i]);
        fonts[i] = font;
        if (accountFonts) continue;
        HDC dc = GetDC(controls[i]);
        if (dc) {
            HGDIOBJ old = SelectObject(dc, font);
            TEXTMETRICW tm;
            if (GetTextMetricsW(dc, &tm)) {
                
                if (i == STATUS_TEXT) statusHeight = max(statusHeight, tm.tmHeight);
                if (i == LOG_LABEL) titleHeight = max(titleHeight, tm.tmHeight);
                if (i == LOG_TEXT) logHeight = max(logHeight, tm.tmHeight);
            }
            SelectObject(dc, old);
            ReleaseDC(controls[i], dc);
        }
    }

    if (accountFonts) return;
    statusTop = px(10);
    playingTop = statusTop + max(px(26), statusHeight + px(8)) + px(8);
    logHeader = titleHeight + px(10);
    log_view_set_height(logList, logHeight);
}
// Share of the two panes' usable height, in basis points.
static DWORD playingShare[2] = {0, 7500};
static const WCHAR *const shareNames[] = {L"PlayingShareNormal", L"PlayingShareMaximized"};
static int dragOffset, dragMode;
static BOOL dragging, dragChanged;

// 全局变量:
HINSTANCE hInst;                                // 当前实例
WCHAR szTitle[MAX_LOADSTRING];                  // 标题栏文本
WCHAR szWindowClass[MAX_LOADSTRING];            // 主窗口类名

// 此代码模块中包含的函数的前向声明:
ATOM                MyRegisterClass(HINSTANCE hInstance);
BOOL                InitInstance(HINSTANCE, int);
INT_PTR CALLBACK    main_dialog(HWND, UINT, WPARAM, LPARAM);
INT_PTR CALLBACK    About(HWND, UINT, WPARAM, LPARAM);

static BOOL has_autostart_flag(void)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return FALSE;
    BOOL found = FALSE;
    for (int i = 1; i < argc; ++i) {
        if (!_wcsicmp(argv[i], L"--autostart")) {
            found = TRUE;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
                     _In_opt_ HINSTANCE hPrevInstance,
                     _In_ LPWSTR    lpCmdLine,
                     _In_ int       nCmdShow)
{
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    autostartLaunch = has_autostart_flag();



    INITCOMMONCONTROLSEX icc = {.dwSize = sizeof(icc), .dwICC = ICC_LINK_CLASS};
    InitCommonControlsEx(&icc);

    // 初始化全局字符串
    DWORD storageError = storage_init();
    if (storageError) {
        WCHAR detail[512] = {0};
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,NULL,storageError,0,
                       detail,ARRAYSIZE(detail),NULL);
        MessageBoxW(NULL,detail,L"MPCHC-Scrobbler · data",MB_OK | MB_ICONERROR);
        return 1;
    }
    theme_init();
    language_init();
    LoadStringW(hInstance, IDS_APP_TITLE, szTitle, MAX_LOADSTRING);
    LoadStringW(hInstance, IDC_MPCHCSCROBBLER, szWindowClass, MAX_LOADSTRING);
    if (!log_view_register(hInstance)) return FALSE;
    if (!MyRegisterClass(hInstance)) return 1;

    // 执行应用程序初始化:
    if (!InitInstance (hInstance, nCmdShow))
    {
        return FALSE;
    }

    HACCEL hAccelTable = LoadAccelerators(hInstance, MAKEINTRESOURCE(IDC_MPCHCSCROBBLER));

    MSG msg = {0};

    // 主消息循环:
    while (GetMessage(&msg, NULL, 0, 0) > 0)
    {
        if (mpc_dialog_message(&msg)) continue;
        if ((msg.hwnd == token || msg.hwnd == apiLabel || msg.hwnd == appleLabel) && msg.message == WM_KEYDOWN && msg.wParam == 'A' &&
            (GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) {
            SendMessageW(msg.hwnd, EM_SETSEL, 0, -1);
            continue;
        }
        if (IsWindowVisible(account) && IsDialogMessageW(account, &msg)) continue;
        if (!TranslateAccelerator(mainWindow, hAccelTable, &msg) && !IsDialogMessageW(mainWindow, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    lb_stop();
    log_close();
    language_close();
    return (int) msg.wParam;
}



//
//  函数: MyRegisterClass()
//
//  目标: 注册窗口类。
//
ATOM MyRegisterClass(HINSTANCE hInstance)
{
    WNDCLASSEXW wcex;

    wcex.cbSize = sizeof(WNDCLASSEX);

    wcex.style          = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc    = theme_main_proc;
    wcex.cbClsExtra     = 0;
    wcex.cbWndExtra     = DLGWINDOWEXTRA;
    wcex.hInstance      = hInstance;
    wcex.hIcon          = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_MPCHCSCROBBLER));
    wcex.hCursor        = LoadCursor(NULL, IDC_ARROW);
    wcex.hbrBackground  = GetSysColorBrush(COLOR_BTNFACE);
    wcex.lpszMenuName   = NULL;
    wcex.lpszClassName  = szWindowClass;
    wcex.hIconSm        = LoadIcon(wcex.hInstance, MAKEINTRESOURCE(IDI_SMALL));

    return RegisterClassExW(&wcex);
}

//
//   函数: InitInstance(HINSTANCE, int)
//
//   目标: 保存实例句柄并创建主窗口
//
//   注释:
//
//        在此函数中，我们在全局变量中保存实例句柄并
//        创建和显示主程序窗口。
//
static BOOL add_tray_icon(HWND window)
{
    NOTIFYICONDATAW icon = {.cbSize = sizeof(icon), .hWnd = window, .uID = 1,
        .uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP,
        .uCallbackMessage = WM_TRAY_ICON,
        .hIcon = (HICON)GetClassLongPtrW(window, GCLP_HICONSM)};
    wcscpy_s(icon.szTip, ARRAYSIZE(icon.szTip), szTitle);
    if (!Shell_NotifyIconW(NIM_ADD, &icon)) return FALSE;
    icon.uVersion = NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION, &icon)) return TRUE;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    return FALSE;
}

static void show_main_window(HWND window)
{
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    UpdateWindow(window);
    SetForegroundWindow(GetLastActivePopup(window));
    if (probeNoticePending) {
        probeNoticePending = FALSE;
        PostMessageW(window, WM_FFPROBE_NOTICE, UI_ffprobe_not_found, 0);
    }
}

static void remove_tray_icon(HWND window)
{
    NOTIFYICONDATAW icon = {.cbSize = sizeof(icon), .hWnd = window, .uID = 1};
    if (trayAvailable) Shell_NotifyIconW(NIM_DELETE, &icon);
    trayAvailable = FALSE;
}

static void check_tray_setting(HWND window)
{
    CheckMenuItem(GetMenu(window), IDM_RUN_IN_TRAY,
                  MF_BYCOMMAND | (trayEnabled ? MF_CHECKED : MF_UNCHECKED));
}

static void toggle_tray_setting(HWND window)
{
    DWORD enabled = !trayEnabled;
    if (enabled) {
        trayAvailable = add_tray_icon(window);
        if (!trayAvailable) {
            MessageBoxW(window, tr(UI_tray_unavailable), szTitle, MB_ICONERROR);
            return;
        }
    }
    if (setting_write(L"RunInTray", REG_DWORD, &enabled, sizeof(enabled)) != ERROR_SUCCESS) {
        if (enabled) remove_tray_icon(window);
        MessageBoxW(window, tr(UI_tray_save_failed), szTitle, MB_ICONERROR);
        return;
    }
    trayEnabled = enabled;
    if (!enabled) remove_tray_icon(window);
    check_tray_setting(window);
}

static const WCHAR startupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR startupApprovedKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static const WCHAR startupValueName[] = L"MPCHC-Scrobbler";

static BOOL startup_exe_path(WCHAR exe[MAX_PATH])
{
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    return n > 0 && n < MAX_PATH && !wcschr(exe, L'"');
}

static BOOL startup_command_matches(const WCHAR *command, const WCHAR *exe)
{
    while (*command == L' ' || *command == L'\t') ++command;
    const WCHAR *start = command, *end = NULL;
    if (*start == L'"') {
        ++start;
        end = wcschr(start, L'"');
        if (!end) return FALSE;
    } else {
        end = start;
        while (*end && *end != L' ' && *end != L'\t') ++end;
    }
    size_t len = (size_t)(end - start);
    return len == wcslen(exe) && !_wcsnicmp(start, exe, len);
}

static BOOL startup_approved_disabled(void)
{
    BYTE data[16] = {0};
    DWORD bytes = sizeof(data);
    LONG status = RegGetValueW(HKEY_CURRENT_USER, startupApprovedKey, startupValueName,
                               RRF_RT_REG_BINARY, NULL, data, &bytes);
    return status == ERROR_SUCCESS && bytes >= 1 && (data[0] & 1) != 0;
}

static BOOL startup_is_enabled(void)
{
    WCHAR exe[MAX_PATH], value[MAX_PATH + 64];
    if (!startup_exe_path(exe)) return FALSE;
    DWORD bytes = sizeof(value);
    LONG status = RegGetValueW(HKEY_CURRENT_USER, startupRunKey, startupValueName,
                               RRF_RT_REG_SZ, NULL, value, &bytes);
    return status == ERROR_SUCCESS && startup_command_matches(value, exe) && !startup_approved_disabled();
}

static BOOL startup_set_enabled(BOOL enabled)
{
    if (!enabled) {
        LONG status = RegDeleteKeyValueW(HKEY_CURRENT_USER, startupRunKey, startupValueName);
        return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
    }
    WCHAR exe[MAX_PATH], command[MAX_PATH + 32];
    if (!startup_exe_path(exe)) return FALSE;
    if (swprintf_s(command, ARRAYSIZE(command), L"\"%s\" --autostart", exe) < 0) return FALSE;
    HKEY key = NULL;
    LONG status = RegCreateKeyExW(HKEY_CURRENT_USER, startupRunKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
    if (status != ERROR_SUCCESS) return FALSE;
    status = RegSetValueExW(key, startupValueName, 0, REG_SZ,
                            (const BYTE *)command, (DWORD)((wcslen(command) + 1) * sizeof(WCHAR)));
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) return FALSE;
    RegDeleteKeyValueW(HKEY_CURRENT_USER, startupApprovedKey, startupValueName);
    return TRUE;
}

static void check_startup_setting(HWND window)
{
    CheckMenuItem(GetMenu(window), IDM_START_AT_LOGIN,
                  MF_BYCOMMAND | (startup_is_enabled() ? MF_CHECKED : MF_UNCHECKED));
}

static void toggle_startup_setting(HWND window)
{
    BOOL next = !startup_is_enabled();
    if (!startup_set_enabled(next)) {
        MessageBoxW(window, tr(UI_startup_save_failed), szTitle, MB_ICONERROR);
        return;
    }
    check_startup_setting(window);
}

static void tray_menu(HWND window, LPARAM position)
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, tr(UI_tray_show));
    AppendMenuW(menu, MF_STRING, IDM_EXIT, tr(UI_menu_exit));
    SetMenuDefaultItem(menu, IDM_TRAY_SHOW, FALSE);
    SetForegroundWindow(window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        GET_X_LPARAM(position), GET_Y_LPARAM(position), 0, window, NULL);
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (command) PostMessageW(window, WM_COMMAND, command, 0);
}

BOOL InitInstance(HINSTANCE hInstance, int nCmdShow)
{
   hInst = hInstance; // 将实例句柄存储在全局变量中

   HWND hWnd = CreateDialogW(hInstance, MAKEINTRESOURCEW(IDD_MPCHCSCROBBLER_DIALOG), NULL, main_dialog);
   mainWindow = hWnd;
   if (!hWnd)
   {
      return FALSE;
   }

   SetWindowPos(hWnd, NULL, 0, 0, px(780), px(440), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
   language_menu(hWnd);
   DrawMenuBar(hWnd);
   taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
   DWORD enabled = 0, bytes = sizeof(enabled);
   trayEnabled = setting_read(L"RunInTray", REG_DWORD, &enabled, &bytes) == ERROR_SUCCESS && enabled;
   if (trayEnabled) trayAvailable = add_tray_icon(hWnd);
   check_tray_setting(hWnd);
   check_startup_setting(hWnd);
   if (!(autostartLaunch && trayEnabled && trayAvailable)) {
      ShowWindow(hWnd, nCmdShow);
      UpdateWindow(hWnd);
   }

   return TRUE;
}

//
//  函数: WndProc(HWND, UINT, WPARAM, LPARAM)
//
//  目标: 处理主窗口的消息。
//
//  WM_COMMAND  - 处理应用程序菜单
//  WM_PAINT    - 绘制主窗口
//  WM_DESTROY  - 发送退出消息并返回
//
//
#ifdef _DEBUG
static INT_PTR CALLBACK font_dialog(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR color = theme_dialog(w,msg,wp,lp,9);
    if (color) return color;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        language_dialog(w);
        for (int i = 0; i < FONT_COUNT; ++i) {
            WCHAR value[16];
            if (displayPoints[i] % 10)
                swprintf_s(value, ARRAYSIZE(value), L"%u.%u", displayPoints[i]/10, displayPoints[i]%10);
            else swprintf_s(value, ARRAYSIZE(value), L"%u", displayPoints[i]/10);
            SetDlgItemTextW(w, IDC_FONT_FIRST + i, value);
        }
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDCANCEL) { EndDialog(w, IDCANCEL); return TRUE; }
    if (LOWORD(wp) != IDOK && LOWORD(wp) != IDC_APPLY_FONTS) return FALSE;
    DWORD points[FONT_COUNT];
    for (int i = 0; i < FONT_COUNT; ++i) {
        WCHAR value[32], *end;
        HWND input = GetDlgItem(w, IDC_FONT_FIRST + i);
        GetWindowTextW(input, value, ARRAYSIZE(value));
        unsigned long whole = wcstoul(value, &end, 10);
        BOOL valid = end != value && whole >= 7 && whole <= 18;
        points[i] = valid ? whole * 10 : 0;
        if ((*end == L'.' || *end == L',') && end[1] >= L'0' && end[1] <= L'9') {
            points[i] += end[1] - L'0';
            end += 2;
        }
        if (!valid || *end || points[i] > 180 || GetWindowTextLengthW(input) >= ARRAYSIZE(value)) {
            SetFocus(GetDlgItem(w, IDC_FONT_FIRST+i));
            MessageBoxW(w, tr(UI_font_size_invalid), tr(UI_fonts_title), MB_OK);
            return TRUE;
        }
    }
    if (setting_write(L"DebugFontTenths", REG_BINARY, points, sizeof(points)) != ERROR_SUCCESS) {
        MessageBoxW(w, tr(UI_font_save_failed), tr(UI_fonts_title), MB_OK);
        return TRUE;
    }
    memcpy(customPoints, points, sizeof(points));
    apply_fonts(account, TRUE);
    apply_fonts(mainWindow, FALSE);
    HWND owner = GetParent(w);
    RECT client;
    GetClientRect(owner, &client);
    SendMessageW(owner, WM_SIZE, 0, MAKELPARAM(client.right,client.bottom));
    if (LOWORD(wp) == IDOK) EndDialog(w, IDOK);
    return TRUE;
}

static INT_PTR CALLBACK height_dialog(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR color = theme_dialog(w,msg,wp,lp,9);
    if (color) return color;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        language_dialog(w);
        SetDlgItemInt(w, IDC_LOG_HEIGHT, log_row_height(), FALSE);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDOK) {
        BOOL valid;
        UINT height = GetDlgItemInt(w, IDC_LOG_HEIGHT, &valid, FALSE);
        if (!valid || height < 16 || height > 96) {
            MessageBoxW(w, tr(UI_row_height_invalid), tr(UI_row_height_title), MB_OK);
            return TRUE;
        }
        if (!log_set_row_height(height)) {
            MessageBoxW(w, tr(UI_row_height_save_failed), tr(UI_row_height_title), MB_OK);
            return TRUE;
        }
    } else if (LOWORD(wp) != IDCANCEL) return FALSE;
    EndDialog(w, LOWORD(wp));
    return TRUE;
}
#endif

static int pane_space(int clientHeight)
{
    return max(2, clientHeight - playingTop - logHeader - px(8));
}

static int playing_height(int available, int requested)
{
    int minimum = min(px(40), available / 2);
    return max(minimum, min(requested, available - minimum));
}

static int divider_position(HWND window, int clientHeight)
{
    int available = pane_space(clientHeight);
    DWORD share = playingShare[IsZoomed(window) != 0];
    int requested = !share && logList ? available - log_view_default_height(logList) : MulDiv(available, share, 10000);
    return playingTop + playing_height(available, requested);
}

static BOOL on_divider(HWND window, POINT pt)
{
    if (!showLog) return FALSE;
    RECT client;
    GetClientRect(window, &client);
    int y = divider_position(window, client.bottom);
    return pt.y >= y && pt.y < y + px(8);
}

static BOOL log_sink(unsigned long long sequence, const WCHAR *text, void *context)
{
    return log_view_insert((HWND)context, sequence, text);
}

// The store hands out rows; the view owns the presentation.
static BOOL refresh_log(void)
{
    if (!logList) return FALSE;
    unsigned long long latest = log_view_latest(logList);
    unsigned long long newest = latest;
    BOOL ok = log_read(log_sink, logList, &newest);
    if (latest != log_view_latest(logList)) log_view_refresh(logList);
    return ok;
}

static void refresh_account(void)
{
    BOOL connected = lb_display(lbStatus, token, verify, appleEnabled);
    WCHAR status[1600];
    GetWindowTextW(lbStatus, status, ARRAYSIZE(status));
    SetDlgItemTextW(account, IDC_ACCOUNT_STATUS, status);
    ShowWindow(setupButton, connected ? SW_HIDE : SW_SHOWNA);
    RECT client;
    GetClientRect(GetParent(account), &client);
    SendMessageW(GetParent(account), WM_SIZE, 0, MAKELPARAM(client.right, client.bottom));
}

static INT_PTR CALLBACK account_dialog(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR color = theme_dialog(w,msg,wp,lp,9);
    if (color) return color;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        language_dialog(w);
        tokenTitle = GetDlgItem(w, IDC_TOKEN_LABEL);
        token = GetDlgItem(w, IDC_TOKEN_EDIT);
        verify = GetDlgItem(w, IDC_TOKEN_VERIFY);
        apply_fonts(w, TRUE);
        SendMessageW(token, EM_SETLIMITTEXT, 128, 0);
        return TRUE;
    }
    if (msg == WM_UI_REFONT) {
        apply_fonts(w, TRUE);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        ShowWindow(w, SW_HIDE);
        SetActiveWindow(GetParent(w));
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDC_TOKEN_EDIT && HIWORD(wp) == EN_CHANGE && !GetWindowTextLengthW(token))
        lb_token_cleared();
    if (LOWORD(wp) == IDC_TOKEN_VERIFY) {
        WCHAR input[129];
        GetWindowTextW(token, input, ARRAYSIZE(input));
        lb_validate(input);
        SecureZeroMemory(input, sizeof(input));
        refresh_account();
        return TRUE;
    }
    return FALSE;
}

static void update_apple_display(void)
{
    DWORD start,end;
    SendMessageW(appleLabel,EM_GETSEL,(WPARAM)&start,(LPARAM)&end);
    if (start!=end || GetCapture()==appleLabel) return;
    Song song;
    WCHAR text[2048],previous[2048];
    if (smtc_apple_snapshot(&song)) {
        WCHAR position[32]=L"—",duration[32]=L"—";
        if (song.position>=0) swprintf_s(position,ARRAYSIZE(position),L"%d:%02d",song.position/60,song.position%60);
        if (song.duration>0) swprintf_s(duration,ARRAYSIZE(duration),L"%d:%02d",song.duration/60,song.duration%60);
        UiString state=song.state==PLAYING ? UI_playback_playing : song.state==PAUSED ? UI_playback_paused :
                           song.state==INACTIVE ? UI_playback_stopped : UI_playback_unknown;
        const WCHAR *missing=tr(UI_metadata_unavailable);
        swprintf_s(text,ARRAYSIZE(text),tr(UI_track_details),
                   song.title[0]?song.title:missing,song.artist[0]?song.artist:missing,
                   song.album[0]?song.album:missing,tr(state),position,duration,L"");
    } else wcscpy_s(text,ARRAYSIZE(text),tr(UI_waiting_apple_music));
    GetWindowTextW(appleLabel,previous,ARRAYSIZE(previous));
    if (wcscmp(text,previous)) SetWindowTextW(appleLabel,text);
}

static void probe_notice(HWND window, UiString message, BOOL explicitSelection)
{
    static DWORD shown;
    const DWORD bit = 1; // Bit for the album probe warning.
    DWORD muted = 0, bytes = sizeof(muted);
    setting_read(L"MutedProbeWarnings", REG_DWORD, &muted, &bytes);
    if ((muted & bit) || (!explicitSelection && (shown & bit))) return;
    shown |= bit;
    TASKDIALOGCONFIG config = {.cbSize=sizeof(config), .hwndParent=window,
        .dwFlags=TDF_POSITION_RELATIVE_TO_WINDOW, .dwCommonButtons=TDCBF_OK_BUTTON,
        .pszWindowTitle=szTitle,.pszMainIcon=TD_WARNING_ICON,.pszContent=tr(message),
        .pszVerificationText=tr(UI_ffprobe_mute)};
    BOOL checked=FALSE;
    if (FAILED(TaskDialogIndirect(&config,NULL,NULL,&checked)))
        MessageBoxW(window,tr(message),szTitle,MB_OK|MB_ICONWARNING);
    if (checked) {
        muted |= bit;
        setting_write(L"MutedProbeWarnings",REG_DWORD,&muted,sizeof(muted));
    }
}

INT_PTR CALLBACK main_dialog(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (trayEnabled && taskbarCreated && message == taskbarCreated) {
        trayAvailable = add_tray_icon(hWnd);
        if (!trayAvailable && !IsWindowVisible(hWnd)) show_main_window(hWnd);
        return TRUE;
    }
    INT_PTR color = theme_dialog(hWnd,message,wParam,lParam,9);
    if (color) return color;
    switch (message)
    {
    case WM_TRAY_ICON:
        if (!trayAvailable) return TRUE;
        if (!IsWindowEnabled(hWnd)) {
            SetForegroundWindow(GetLastActivePopup(hWnd));
        } else if (LOWORD(lParam) == WM_CONTEXTMENU) {
            tray_menu(hWnd, (LPARAM)wParam);
        } else if (LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == NIN_KEYSELECT) {
            show_main_window(hWnd);
        }
        return TRUE;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        theme_refresh();
        return FALSE;
    case WM_FFPROBE_NOTICE:
        if (wParam==UI_ffprobe_not_found) {
            if (IsWindowVisible(hWnd)) probe_notice(hWnd,(UiString)wParam,FALSE);
            else probeNoticePending = TRUE;
        }
        return TRUE;
    case WM_INITMENUPOPUP:
        if (HIWORD(lParam)) return FALSE;
        CheckMenuRadioItem((HMENU)wParam, IDM_THEME_SYSTEM, IDM_THEME_DARK,
                           IDM_THEME_SYSTEM + theme_current_mode(), MF_BYCOMMAND);
        if (GetMenuState((HMENU)wParam, IDM_START_AT_LOGIN, MF_BYCOMMAND) != (UINT)-1)
            check_startup_setting(hWnd);
        if (GetMenuState((HMENU)wParam,IDM_FFPROBE_CLEAR,MF_BYCOMMAND) != (UINT)-1) {
            WCHAR path[MAX_PATH];
            DWORD bytes=sizeof(path);
            LONG status=setting_read(L"FfprobePath",REG_SZ,path,&bytes);
            BOOL configured=status==ERROR_MORE_DATA || (status==ERROR_SUCCESS && path[0]);
            EnableMenuItem((HMENU)wParam,IDM_FFPROBE_CLEAR,MF_BYCOMMAND | (configured ? MF_ENABLED : MF_GRAYED));
        }
        language_list((HMENU)wParam);
        return FALSE;
    case WM_INITDIALOG:
        language_dialog(hWnd);
        setupButton = GetDlgItem(hWnd, IDM_ACCOUNT);
        lbStatus = GetDlgItem(hWnd, IDC_MAIN_STATUS);
        appleLabel = GetDlgItem(hWnd,IDC_APPLE_PLAYING);
        mpcHeading = GetDlgItem(hWnd,IDC_MPC_HEADING);
        appleHeading = GetDlgItem(hWnd,IDC_APPLE_HEADING);
        apiLabel = GetDlgItem(hWnd, IDC_NOW_PLAYING);
        logTitle = GetDlgItem(hWnd, IDC_LOG_TITLE);
        logList = GetDlgItem(hWnd, IDC_LOG_VIEW);
        uiDpi = GetDpiForWindow(hWnd);
        DWORD appleBytes = sizeof(appleEnabled);
        appleEnabled = setting_read(L"AppleMusic", REG_DWORD, &appleEnabled, &appleBytes) == ERROR_SUCCESS && appleEnabled;
        mpc_enable_apple(appleEnabled);
        CheckMenuItem(GetMenu(hWnd), IDM_APPLE_MUSIC, MF_BYCOMMAND | (appleEnabled ? MF_CHECKED : MF_UNCHECKED));
        ShowWindow(appleHeading, appleEnabled ? SW_SHOWNA : SW_HIDE);
        ShowWindow(appleLabel, appleEnabled ? SW_SHOWNA : SW_HIDE);
        DWORD logBytes = sizeof(showLog);
        if (setting_read(L"ShowLog", REG_DWORD, &showLog, &logBytes) != ERROR_SUCCESS) showLog = TRUE;
        CheckMenuItem(GetMenu(hWnd), IDM_SHOW_LOG, MF_BYCOMMAND | (showLog ? MF_CHECKED : MF_UNCHECKED));
#ifdef _DEBUG
        DWORD bytes = sizeof(customPoints);
        BOOL legacy = setting_read(L"DebugFontTenths", REG_BINARY, customPoints, &bytes) != ERROR_SUCCESS;
        if (legacy) {
            bytes = sizeof(customPoints);
            if (setting_read(L"DebugFontPoints", REG_BINARY, customPoints, &bytes) != ERROR_SUCCESS) bytes = 0;
        }
        if (bytes != sizeof(customPoints)) ZeroMemory(customPoints, sizeof(customPoints));
        for (int i = 0; i < FONT_COUNT; ++i) {
            if (legacy) customPoints[i] = customPoints[i] <= 18 && i != STATUS_TEXT && i != LOG_TEXT ?
                                           10 * customPoints[i] : 0;
            if (customPoints[i] < 70 || customPoints[i] > 180) customPoints[i] = 0;
        }
#endif
        for (unsigned i = 0; i < ARRAYSIZE(playingShare); ++i) {
            DWORD value, size = sizeof(value);
            if (setting_read(shareNames[i], REG_DWORD, &value, &size) == ERROR_SUCCESS && value > 0 && value < 10000)
                playingShare[i] = value;
        }
        account = CreateDialogW(hInst, MAKEINTRESOURCEW(IDD_ACCOUNT), hWnd, account_dialog);
        if (!account) {
            DestroyWindow(hWnd);
            return TRUE;
        }
        language_set(GetDlgItem(account, IDC_ACCOUNT_STATUS), UI_token_help);
        log_open();
        if (!lb_start(hWnd)) {
            EnableWindow(verify, FALSE);
            language_set(lbStatus, UI_network_thread_failed);
        } else {
            WCHAR saved[TOKEN_CAPACITY];
            DWORD err = token_load(saved);
            if (!err && saved[0]) {
                SetWindowTextW(token, saved);
                lb_validate(saved);
                refresh_account();
            } else if (err && err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                DWORD reset = token_forget();
                if (!reset) reset = token_save(L"");
                language_set(lbStatus, reset ? UI_token_rebuild_failed : UI_token_rebuilt);
            }
            SecureZeroMemory(saved, sizeof(saved));
        }
        ShowWindow(logList, showLog ? SW_SHOWNA : SW_HIDE);
        ShowWindow(logTitle, showLog ? SW_SHOWNA : SW_HIDE);
        apply_fonts(hWnd, FALSE);
        if (!refresh_log()) language_set(logTitle, UI_log_read_failed);
        if (appleEnabled && !lb_has_status()) refresh_account();
        mpc_init(hWnd, apiLabel);
        smtc_refresh();
        SetTimer(hWnd, 1, 1000, NULL);
        return TRUE;
    case WM_UI_REFONT: {
        uiDpi = GetDpiForWindow(hWnd);
        apply_fonts(hWnd, FALSE);
        RECT client;
        GetClientRect(hWnd, &client);
        SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(client.right, client.bottom));
        return TRUE;
    }
    case WM_SIZE: {
        if (wParam == SIZE_MINIMIZED) return TRUE;
        int split = showLog ? divider_position(hWnd, HIWORD(lParam)) : max(playingTop+1, HIWORD(lParam)-px(8));
        int logY = split + logHeader;
        RECT metrics = {7, 7, 50, 14};
        MapDialogRect(hWnd, &metrics);
        int margin = metrics.left;
        int width = max(1, (int)LOWORD(lParam) - margin * 2);
        int buttonWidth = min(width, metrics.right);
        int statusWidth = (GetWindowLongPtrW(setupButton, GWL_STYLE) & WS_VISIBLE)
            ? max(1, width - buttonWidth - px(8)) : width;
        int headerHeight = playingTop - statusTop - px(8);
        MoveWindow(setupButton, margin + width - buttonWidth, statusTop + (headerHeight - metrics.bottom)/2, buttonWidth, metrics.bottom, TRUE);
        MoveWindow(lbStatus, margin, statusTop, statusWidth, headerHeight, TRUE);
        int gap=appleEnabled ? min(width,px(12)) : 0, left=appleEnabled ? (width-gap)/2 : width, rightX=margin+left+gap;
        int right=width-gap-left, heading=min(logHeader-px(8),max(0,split-playingTop-1));
        int body=max(1,split-playingTop-heading);
        MoveWindow(mpcHeading,margin,playingTop,left,heading,TRUE);
        MoveWindow(appleHeading,rightX,playingTop,right,heading,TRUE);
        MoveWindow(apiLabel,margin,playingTop+heading,left,body,TRUE);
        MoveWindow(appleLabel,rightX,playingTop+heading,right,body,TRUE);
        MoveWindow(logTitle, margin, split+px(8), width, logHeader-px(10), TRUE);
        MoveWindow(logList, margin, logY, width, max(1, (int)HIWORD(lParam)-logY-px(8)), TRUE);
        InvalidateRect(hWnd, NULL, TRUE);
        return TRUE;
    }
    case WM_SETCURSOR: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hWnd, &pt);
        if ((HWND)wParam == hWnd && LOWORD(lParam) == HTCLIENT && on_divider(hWnd, pt)) {
            SetCursor(LoadCursor(NULL, IDC_SIZENS));
            return TRUE;
        }
        return FALSE;
    }
    case WM_LBUTTONDOWN: {
        POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
        if (on_divider(hWnd, pt)) {
            RECT r;
            GetClientRect(hWnd, &r);
            dragOffset = pt.y - divider_position(hWnd, r.bottom);
            dragMode = IsZoomed(hWnd) != 0;
            dragChanged = FALSE;
            dragging = TRUE;
            SetCapture(hWnd);
        }
        return TRUE;
    }
    case WM_MOUSEMOVE:
        if (dragging) {
            RECT r;
            GetClientRect(hWnd, &r);
            if (dragMode != (IsZoomed(hWnd) != 0)) {
                ReleaseCapture();
                return TRUE;
            }
            int space = pane_space(r.bottom);
            int height = playing_height(space, (short)HIWORD(lParam) - dragOffset - playingTop);
            if (height == divider_position(hWnd, r.bottom) - playingTop) return TRUE;
            playingShare[dragMode] = MulDiv(height, 10000, space);
            dragChanged = TRUE;
            SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(r.right, r.bottom));
        }
        return TRUE;
    case WM_LBUTTONUP:
        if (dragging) ReleaseCapture();
        return TRUE;
    case WM_CAPTURECHANGED:
        if (dragging && dragChanged &&
            setting_write(shareNames[dragMode], REG_DWORD,
                            &playingShare[dragMode], sizeof(DWORD)) != ERROR_SUCCESS)
            language_set(logTitle, UI_log_layout_save_failed);
        dragging = FALSE;
        return TRUE;
    case WM_LOG_BARS_CHANGED: {
        if (!logList || IsIconic(hWnd)) return TRUE;
        RECT r;
        GetClientRect(hWnd, &r);
        SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(r.right, r.bottom));
        return TRUE;
    }
    case WM_TIMER:
        if (wParam == 1) {
            smtc_refresh();
            if (appleEnabled) update_apple_display();
            mpc_tick();
        }
        if (wParam == TIMER_LB_USERNAME) refresh_account();
        return TRUE;
    case WM_COPYDATA:
        SetWindowLongPtrW(hWnd, DWLP_MSGRESULT, mpc_receive((HWND)wParam, (const COPYDATASTRUCT *)lParam));
        return TRUE;
    case WM_MPC_PAYLOAD:
        mpc_payload(wParam, lParam);
        return TRUE;
    case WM_MPC_CUE:
        mpc_cue(wParam, lParam);
        return TRUE;
    case WM_MPC_QUERY:
        mpc_query((HWND)lParam, (BOOL)wParam);
        return TRUE;
    case WM_LB_STATUS:
        refresh_account();
        return TRUE;
    case WM_LB_LOG: {
        BOOL shown = refresh_log();
        language_set(logTitle, wParam ? UI_log_write_failed :
            shown ? UI_log_title : UI_log_read_failed);
        return TRUE;
    }
    case WM_COMMAND:
        {
            int wmId = LOWORD(wParam);
            // 分析菜单选择:
            if (wmId >= LANGUAGE_FIRST && wmId < LANGUAGE_FIRST + LANGUAGE_LIMIT) {
                if (language_choose(hWnd, wmId)) {
                    HMENU old = GetMenu(hWnd);
                    HMENU menu = LoadMenuW(hInst, MAKEINTRESOURCEW(IDC_MPCHCSCROBBLER));
                    if (menu && SetMenu(hWnd,menu)) {
                        language_menu(hWnd);
                        check_tray_setting(hWnd);
                        check_startup_setting(hWnd);
                        CheckMenuItem(menu,IDM_SHOW_LOG,MF_BYCOMMAND | (showLog ? MF_CHECKED : MF_UNCHECKED));
                        CheckMenuItem(menu,IDM_APPLE_MUSIC,MF_BYCOMMAND | (appleEnabled ? MF_CHECKED : MF_UNCHECKED));
                        DrawMenuBar(hWnd);
                        DestroyMenu(old);
                    } else if (menu) DestroyMenu(menu);
                    if (lb_has_status() || appleEnabled) refresh_account();
                    mpc_refresh_language();
                    if (appleEnabled) update_apple_display();
                }
                return TRUE;
            }
            switch (wmId)
            {
            case IDOK:
            case IDCANCEL:
                return TRUE;
            case IDM_THEME_SYSTEM:
            case IDM_THEME_LIGHT:
            case IDM_THEME_DARK:
                if (!theme_choose((enum ThemeMode)(wmId - IDM_THEME_SYSTEM)))
                    MessageBoxW(hWnd,tr(UI_theme_save_failed),szTitle,MB_ICONERROR);
                break;
            case IDM_ACCOUNT:
                ShowWindow(account, SW_SHOWNORMAL);
                SetActiveWindow(account);
                SetFocus(token);
                break;
            case IDM_RUN_IN_TRAY:
                toggle_tray_setting(hWnd);
                break;
            case IDM_START_AT_LOGIN:
                toggle_startup_setting(hWnd);
                break;
            case IDM_APPLE_MUSIC: {
                BOOL enabled = !appleEnabled;
                if (setting_write(L"AppleMusic", REG_DWORD, &enabled, sizeof(enabled)) != ERROR_SUCCESS) {
                    MessageBoxW(hWnd,tr(UI_apple_settings_save_failed),szTitle,MB_ICONERROR);
                    break;
                }
                appleEnabled = enabled;
                mpc_enable_apple(enabled);
                refresh_account();
                CheckMenuItem(GetMenu(hWnd), wmId, MF_BYCOMMAND | (enabled ? MF_CHECKED : MF_UNCHECKED));
                SetWindowTextW(appleLabel,tr(UI_waiting_apple_music));
                ShowWindow(appleHeading, enabled ? SW_SHOWNA : SW_HIDE);
                ShowWindow(appleLabel, enabled ? SW_SHOWNA : SW_HIDE);
                SendMessageW(hWnd,WM_LOG_BARS_CHANGED,0,0);
                smtc_refresh();
                mpc_tick();
                break;
            }
            case IDM_FFPROBE_CLEAR:
                if (setting_delete(L"FfprobePath") == ERROR_SUCCESS) {
                    mpc_reprobe();
                } else MessageBoxW(hWnd,tr(UI_ffprobe_save_failed),szTitle,MB_ICONERROR);
                break;
            case IDM_FFPROBE_PATH: {
                WCHAR path[MAX_PATH] = L"";
                OPENFILENAMEW dlg = {.lStructSize = sizeof(dlg),
                                     .hwndOwner = hWnd,
                                     .lpstrFilter = L"ffprobe\0ffprobe.exe\0",
                                     .lpstrFile = path,
                                     .nMaxFile = MAX_PATH,
                                     .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                                              OFN_NOCHANGEDIR | OFN_EXPLORER};
                dlg.lpstrTitle=tr(UI_ffprobe_dialog_title);
                if (!GetOpenFileNameW(&dlg)) break;
                UiString error=media_check_path(path);
                if (error) {
                    language_set(lbStatus,error);
                    probe_notice(hWnd,error,TRUE);
                    break;
                }
                if (setting_write(L"FfprobePath", REG_SZ, path,
                                  (DWORD)((wcslen(path) + 1) * sizeof(WCHAR))) != ERROR_SUCCESS) {
                    MessageBoxW(hWnd, tr(UI_ffprobe_save_failed), szTitle, MB_ICONERROR);
                    break;
                }
                mpc_reprobe();
                MessageBoxW(hWnd, tr(UI_ffprobe_saved), szTitle, MB_OK);
                break;
            }
#ifdef _DEBUG
            case IDM_FONTS:
                DialogBoxW(hInst, MAKEINTRESOURCEW(IDD_FONTS), hWnd, font_dialog);
                break;
            case IDM_LOG_HEIGHT:
                if (DialogBoxW(hInst, MAKEINTRESOURCEW(IDD_LOG_HEIGHT), hWnd, height_dialog) == IDOK) {
                    apply_fonts(hWnd, FALSE);
                    RECT r;
                    GetClientRect(hWnd, &r);
                    SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(r.right, r.bottom));
                }
                break;
#endif
            case IDM_SHOW_LOG: {
                showLog = !showLog;
                setting_write(L"ShowLog", REG_DWORD, &showLog, sizeof(showLog));
                CheckMenuItem(GetMenu(hWnd), IDM_SHOW_LOG, MF_BYCOMMAND | (showLog ? MF_CHECKED : MF_UNCHECKED));
                if (dragging) ReleaseCapture();
                ShowWindow(logTitle, showLog ? SW_SHOWNA : SW_HIDE);
                ShowWindow(logList, showLog ? SW_SHOWNA : SW_HIDE);
                RECT r;
                GetClientRect(hWnd, &r);
                SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(r.right,r.bottom));
                break;
            }
            case IDM_VIEW_MPC_API:
                mpc_details();
                break;
            case IDM_ABOUT:
                DialogBox(hInst, MAKEINTRESOURCE(IDD_ABOUTBOX), hWnd, About);
                break;
            case IDM_TRAY_SHOW:
                show_main_window(hWnd);
                break;
            case IDM_EXIT:
                DestroyWindow(hWnd);
                break;
            default:
                return FALSE;
            }
        }
        break;
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            RECT r;
            GetClientRect(hWnd, &r);
            int y = divider_position(hWnd, r.bottom);
            RECT column;
            GetWindowRect(appleHeading,&column);
            MapWindowPoints(NULL,hWnd,(POINT*)&column,2);
            RECT vertical={column.left-px(6),playingTop,column.left-px(6)+1,
                           showLog ? y : r.bottom-px(8)};
            if (appleEnabled) FillRect(hdc,&vertical,GetSysColorBrush(COLOR_3DSHADOW));
            RECT line = {px(12), y+px(4), r.right-px(12), y+px(4)+1};
            if (showLog) FillRect(hdc, &line, GetSysColorBrush(COLOR_3DSHADOW));
            EndPaint(hWnd, &ps);
        }
        break;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) != SC_MINIMIZE || !trayEnabled || !trayAvailable) return FALSE;
        ShowWindow(hWnd, SW_HIDE);
        return TRUE;
    case WM_CLOSE:
        if (!trayEnabled) DestroyWindow(hWnd);
        else {
            if (!trayAvailable) trayAvailable = add_tray_icon(hWnd);
            if (trayAvailable) ShowWindow(hWnd, SW_HIDE);
            else MessageBoxW(hWnd, tr(UI_tray_unavailable), szTitle, MB_ICONERROR);
        }
        return TRUE;
    case WM_DESTROY: {
        remove_tray_icon(hWnd);
        mpc_shutdown();
        PostQuitMessage(0);
        break;
    }
    case WM_NCDESTROY:
        for (int i = 0; i < FONT_COUNT; ++i) DeleteObject(fonts[i]);
        return FALSE;
    default:
        return FALSE;
    }
    return TRUE;
}

static void draw_about_icon(const DRAWITEMSTRUCT *item)
{
    RECT r=item->rcItem;
    int size=min(r.right-r.left,r.bottom-r.top);
    if (size<1) return;
    COLORREF bg=theme_is_dark() ? RGB(32,32,32) : GetSysColor(COLOR_BTNFACE);
    SetDCBrushColor(item->hDC,bg);
    FillRect(item->hDC,&r,GetStockObject(DC_BRUSH));
    HICON icon=LoadImageW(hInst,MAKEINTRESOURCEW(IDI_MPCHCSCROBBLER),IMAGE_ICON,size,size,0);
    if (!icon) return;
    int x=(r.left+r.right-size)/2, y=(r.top+r.bottom-size)/2;
    if (theme_is_dark()) {
        // Map the light artwork's white matte to the window surface and its ink to light gray.
        BITMAPINFO info={.bmiHeader={sizeof(BITMAPINFOHEADER),size,-size,1,32,BI_RGB}};
        DWORD *pixels=NULL;
        HDC memory=CreateCompatibleDC(item->hDC);
        HBITMAP bitmap=CreateDIBSection(item->hDC,&info,DIB_RGB_COLORS,(void**)&pixels,NULL,0);
        if (memory && bitmap && pixels) {
            HGDIOBJ old=SelectObject(memory,bitmap);
            PatBlt(memory,0,0,size,size,WHITENESS);
            DrawIconEx(memory,0,0,icon,size,size,0,NULL,DI_NORMAL);
            GdiFlush();
            for (int i=0;i<size*size;++i) {
                int ink=max(0,246-(int)(pixels[i]&255));
                int gray=min(242,32+ink);
                pixels[i]=RGB(gray,gray,gray);
            }
            BitBlt(item->hDC,x,y,size,size,memory,0,0,SRCCOPY);
            SelectObject(memory,old);
        }
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
    } else DrawIconEx(item->hDC,x,y,icon,size,size,0,NULL,DI_NORMAL);
    DestroyIcon(icon);
}

// “关于”框的消息处理程序。
INT_PTR CALLBACK About(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    INT_PTR color = theme_dialog(hDlg,message,wParam,lParam,9);
    if (color) return color;
    UNREFERENCED_PARAMETER(lParam);
    switch (message)
    {
    case WM_DRAWITEM:
        if (wParam == IDC_ABOUT_ICON) {
            draw_about_icon((const DRAWITEMSTRUCT*)lParam);
            return TRUE;
        }
        return FALSE;
    case WM_INITDIALOG: {
        language_dialog(hDlg);
        WCHAR version[256];
        _snwprintf_s(version, ARRAYSIZE(version), _TRUNCATE, tr(UI_about_version), TEXT(APP_VERSION_TEXT));
        SetDlgItemTextW(hDlg, IDC_ABOUT_VERSION, version);
        WCHAR author[256];
        _snwprintf_s(author, ARRAYSIZE(author), _TRUNCATE, tr(UI_about_author),
                     L"<a href=\"https://github.com/sopy264\">sopy264</a> · "
                     L"<a href=\"https://github.com/sopy264/MPC-HC_scrobbler\">GitHub</a>");
        SetDlgItemTextW(hDlg, IDC_ABOUT_AUTHOR, author);
        SetDlgItemTextW(hDlg, IDC_ABOUT_LICENSES,
                        L"<a href=\"https://github.com/DaveGamble/cJSON/blob/master/LICENSE\">cJSON (MIT)</a> · "
                        L"<a href=\"https://github.com/facebook/zstd/blob/dev/LICENSE\">Zstandard (BSD)</a> · "
                        L"<a href=\"https://github.com/lipnitsk/libcue/blob/master/LICENSE\">libcue (GPL-2.0)</a>\r\n"
                        L"<a href=\"https://github.com/clsid2/mpc-hc/blob/develop/COPYING.txt\">MPC-HC (GPL-3.0)</a> · "
                        L"<a href=\"https://ffmpeg.org/legal.html\">FFmpeg / ffprobe</a>");
        return (INT_PTR)TRUE;
    }

    case WM_NOTIFY: {
        const NMHDR *hdr = (const NMHDR *)lParam;
        if (hdr && (hdr->idFrom == IDC_ABOUT_AUTHOR || hdr->idFrom == IDC_ABOUT_LICENSES)) {
            if (hdr->code == NM_CLICK || hdr->code == NM_RETURN) {
                const NMLINK *link = (const NMLINK *)lParam;
                if (!wcsncmp(link->item.szUrl, L"https://", 8))
                    ShellExecuteW(hDlg, L"open", link->item.szUrl, NULL, NULL, SW_SHOWNORMAL);
                return (INT_PTR)TRUE;
            }
            if (hdr->code == NM_CUSTOMDRAW && theme_is_dark()) {
                NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)lParam;
                if (cd->dwDrawStage == CDDS_PREPAINT) {
                    SetWindowLongPtrW(hDlg, DWLP_MSGRESULT, CDRF_NOTIFYITEMDRAW);
                    return (INT_PTR)TRUE;
                }
                if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                    SetTextColor(cd->hdc, RGB(117, 190, 255));
                    SetWindowLongPtrW(hDlg, DWLP_MSGRESULT, CDRF_DODEFAULT);
                    return (INT_PTR)TRUE;
                }
            }
        }
        break;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL)
        {
            EndDialog(hDlg, LOWORD(wParam));
            return (INT_PTR)TRUE;
        }
        break;
    }
    return (INT_PTR)FALSE;
}



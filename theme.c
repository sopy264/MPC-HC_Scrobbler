#include "theme.h"
#include "storage.h"
#include <dwmapi.h>
#include <commctrl.h>
#pragma comment(lib,"comctl32.lib")
#include <uxtheme.h>
#pragma comment(lib,"dwmapi.lib")
#pragma comment(lib,"uxtheme.lib")

static enum ThemeMode theme_mode;
static BOOL theme_dark, theme_contrast;
static const WCHAR themedWindow[] = L"MPCHC.ThemeDialog";

BOOL theme_is_dark(void) { return theme_dark; }
BOOL theme_is_contrast(void) { return theme_contrast; }
enum ThemeMode theme_current_mode(void) { return theme_mode; }

// Windows passes these prefixes with its nonclient menu-bar paint messages.
// Leave measurement, popup windows and input handling to the dialog manager.
typedef struct { HMENU menu; HDC dc; DWORD flags; } MenuBarPaint;
typedef struct { DRAWITEMSTRUCT draw; MenuBarPaint bar; int position; } MenuBarItemPaint;

LRESULT CALLBACK theme_main_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (theme_dark && lp && msg == 0x0091) { // WM_UAHDRAWMENU
        const MenuBarPaint *bar = (const MenuBarPaint *)lp;
        MENUBARINFO info = {sizeof(info)};
        RECT frame;
        if (bar->menu == GetMenu(w) && GetMenuBarInfo(w, OBJID_MENU, 0, &info) && GetWindowRect(w, &frame)) {
            OffsetRect(&info.rcBar, -frame.left, -frame.top);
            COLORREF old = SetDCBrushColor(bar->dc, RGB(32,32,32));
            FillRect(bar->dc, &info.rcBar, GetStockObject(DC_BRUSH));
            SetDCBrushColor(bar->dc, old);
            return 0;
        }
    }
    if (theme_dark && lp && msg == 0x0092) { // WM_UAHDRAWMENUITEM
        const MenuBarItemPaint *item = (const MenuBarItemPaint *)lp;
        WCHAR caption[256];
        if (item->bar.menu == GetMenu(w) &&
            GetMenuStringW(item->bar.menu, item->position, caption, ARRAYSIZE(caption), MF_BYPOSITION)) {
            UINT state = item->draw.itemState;
            HDC dc = item->bar.dc;
            RECT rect = item->draw.rcItem;
            int saved = SaveDC(dc);
            SetDCBrushColor(dc, state & (ODS_SELECTED | ODS_HOTLIGHT) ? RGB(60,60,60) : RGB(32,32,32));
            FillRect(dc, &rect, GetStockObject(DC_BRUSH));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, state & (ODS_GRAYED | ODS_DISABLED) ? RGB(155,155,155) : RGB(242,242,242));
            NONCLIENTMETRICSW metrics = {sizeof(metrics)};
            HFONT font = NULL;
            if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS,sizeof(metrics),&metrics,0,GetDpiForWindow(w)))
                font = CreateFontIndirectW(&metrics.lfMenuFont);
            if (font) SelectObject(dc,font);
            DrawTextW(dc,caption,-1,&rect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|
                      ((state & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
            RestoreDC(dc,saved);
            if (font) DeleteObject(font);
            return 0;
        }
    }
    return DefDlgProcW(w,msg,wp,lp);
}

static LRESULT CALLBACK combo_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
    (void)data;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w,combo_proc,id);
    if (theme_dark && (msg == WM_PAINT || msg == WM_PRINTCLIENT)) {
        PAINTSTRUCT ps;
        HDC dc = msg == WM_PAINT ? BeginPaint(w,&ps) : (HDC)wp;
        int saved = SaveDC(dc);
        RECT r;
        GetClientRect(w,&r);
        BOOL focused = GetFocus()==w;
        COLORREF ink = IsWindowEnabled(w) ? RGB(242,242,242) : RGB(155,155,155);
        SetDCBrushColor(dc,RGB(44,44,44));
        FillRect(dc,&r,GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc,focused ? RGB(77,166,234) : RGB(110,110,110));
        FrameRect(dc,&r,GetStockObject(DC_BRUSH));
        COMBOBOXINFO info = {.cbSize=sizeof(info)};
        GetComboBoxInfo(w,&info);
        int x=(info.rcButton.left+info.rcButton.right)/2, y=r.bottom/2;
        int radius=max(3,MulDiv(4,GetDpiForWindow(w),96));
        POINT arrow[]={{x-radius,y-radius/2},{x,y+radius/2},{x+radius,y-radius/2}};
        SelectObject(dc,GetStockObject(DC_PEN));
        SetDCPenColor(dc,ink);
        Polyline(dc,arrow,3);
        WCHAR text[512];
        GetWindowTextW(w,text,ARRAYSIZE(text));
        r.left=info.rcItem.left+MulDiv(3,GetDpiForWindow(w),96);
        r.right=info.rcButton.left;
        SelectObject(dc,(HFONT)SendMessageW(w,WM_GETFONT,0,0));
        SetTextColor(dc,ink);
        SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,text,-1,&r,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
        RestoreDC(dc,saved);
        if (msg==WM_PAINT) EndPaint(w,&ps);
        return 0;
    }
    LRESULT result=DefSubclassProc(w,msg,wp,lp);
    if (msg==CB_SETCURSEL || msg==WM_SETFOCUS || msg==WM_KILLFOCUS || msg==WM_ENABLE)
        InvalidateRect(w,NULL,FALSE);
    return result;
}

static BOOL CALLBACK theme_child(HWND w, LPARAM unused)
{
    (void)unused;
    SetWindowTheme(w, theme_dark ? L"DarkMode_Explorer" : NULL, NULL);
    WCHAR className[32];
    GetClassNameW(w,className,ARRAYSIZE(className));
    if (!_wcsicmp(className,L"ComboBox")) {
        COMBOBOXINFO info={.cbSize=sizeof(info)};
        if (GetComboBoxInfo(w,&info) && info.hwndList)
            SetWindowTheme(info.hwndList,theme_dark ? L"DarkMode_Explorer" : NULL,NULL);
        if (theme_dark) SetWindowSubclass(w,combo_proc,1,0);
        else RemoveWindowSubclass(w,combo_proc,1);
    }
    return TRUE;
}

static BOOL CALLBACK apply_dialog(HWND w, LPARAM unused)
{
    (void)unused;
    if (!GetPropW(w, themedWindow)) return TRUE;
    DwmSetWindowAttribute(w, DWMWA_USE_IMMERSIVE_DARK_MODE, &theme_dark, sizeof(theme_dark));
    if (GetMenu(w)) DrawMenuBar(w);
    EnumChildWindows(w, theme_child, 0);
    RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    return TRUE;
}

// Dark mode for popups. user32 exports SetPreferredAppMode by name, which is
// far more stable than the uxtheme ordinals, so that is tried first. The
// ordinals remain as a fallback for builds that predate the named export.
static void set_popup_theme(BOOL dark, BOOL contrast)
{
    enum { APP_DEFAULT=0, APP_FORCE_DARK=2, APP_FORCE_LIGHT=3 };
    int mode_value = contrast ? APP_DEFAULT : dark ? APP_FORCE_DARK : APP_FORCE_LIGHT;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef int (WINAPI *AppModeProc)(int);
        AppModeProc set_mode = (AppModeProc)GetProcAddress(user32, "SetPreferredAppMode");
        if (set_mode) {
            set_mode(mode_value);
            return;
        }
    }
    // Fallback: uxtheme ordinals. Windows 10 1903 changed their signature.
    typedef void (WINAPI *VersionProc)(DWORD*,DWORD*,DWORD*);
    typedef int (WINAPI *ModeProc)(int);
    typedef void (WINAPI *FlushProc)(void);
    HMODULE ntdll=GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    VersionProc version=(VersionProc)GetProcAddress(ntdll,"RtlGetNtVersionNumbers");
    DWORD major=0, minor=0, build=0;
    if (version) version(&major,&minor,&build);
    if (major!=10 || (build & 0xfffffff)<18362) return;
    HMODULE ux=GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    ModeProc mode=(ModeProc)GetProcAddress(ux,MAKEINTRESOURCEA(135));
    FlushProc flush=(FlushProc)GetProcAddress(ux,MAKEINTRESOURCEA(136));
    if (mode && flush) {
        mode(mode_value);
        flush();
    }
}

void theme_refresh(void)
{
    HIGHCONTRASTW hc = {sizeof(hc)};
    BOOL contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0)
                    && (hc.dwFlags & HCF_HIGHCONTRASTON);
    DWORD light = 1, bytes = sizeof(light);
    if (theme_mode == THEME_SYSTEM)
        RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme",RRF_RT_REG_DWORD,NULL,&light,&bytes);
    BOOL dark = !contrast && (theme_mode == THEME_DARK || (theme_mode == THEME_SYSTEM && !light));
    static BOOL initialized;
    if (initialized && dark == theme_dark && contrast == theme_contrast) return;
    initialized = TRUE;
    set_popup_theme(dark,contrast);
    theme_dark = dark;
    theme_contrast = contrast;
    EnumThreadWindows(GetCurrentThreadId(),apply_dialog,0);
}

void theme_init(void)
{
    DWORD value, bytes = sizeof(value);
    if (setting_read(L"Theme",REG_DWORD,&value,&bytes)==ERROR_SUCCESS && value<=THEME_DARK)
        theme_mode = (enum ThemeMode)value;
    theme_refresh();
}

BOOL theme_choose(enum ThemeMode mode)
{
    DWORD value = mode;
    if (setting_write(L"Theme",REG_DWORD,&value,sizeof(value)) != ERROR_SUCCESS) return FALSE;
    theme_mode = mode;
    theme_refresh();
    return TRUE;
}

static const WCHAR dialogFontProperty[] = L"MPCHC.DialogFont";

static BOOL CALLBACK assign_dialog_font(HWND child, LPARAM font)
{
    SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);
    return TRUE;
}

static void apply_dialog_font(HWND w, int points)
{
    UINT dpi = GetDpiForWindow(w);
    NONCLIENTMETRICSW metrics = {.cbSize = sizeof(metrics)};
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
    metrics.lfMessageFont.lfHeight = -MulDiv(points, dpi, 72);
    HFONT fresh = CreateFontIndirectW(&metrics.lfMessageFont);
    if (!fresh) return;
    HFONT previous = (HFONT)GetPropW(w, dialogFontProperty);
    if (!SetPropW(w, dialogFontProperty, fresh)) {
        DeleteObject(fresh);
        return;
    }
    EnumChildWindows(w, assign_dialog_font, (LPARAM)fresh);
    if (previous) DeleteObject(previous);
}

INT_PTR theme_dialog(HWND w, UINT msg, WPARAM wp, LPARAM lp, int points)
{
    if (msg == WM_INITDIALOG) {
        apply_dialog_font(w, points);
        SetPropW(w,themedWindow,(HANDLE)1);
        apply_dialog(w,0);
    } else if (msg == WM_DPICHANGED || (msg == WM_SETTINGCHANGE && wp == SPI_SETNONCLIENTMETRICS)) {
        // Apply after PMv2 has finished resizing the controls and replacing fonts.
        PostMessageW(w, WM_UI_REFONT, 0, 0);
    } else if (msg == WM_UI_REFONT) {
        apply_dialog_font(w, points);
    } else if (msg == WM_NCDESTROY) {
        HFONT font = (HFONT)RemovePropW(w, dialogFontProperty);
        if (font) DeleteObject(font);
        RemovePropW(w,themedWindow);
    } else if (theme_dark && (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC ||
               msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORBTN)) {
        HDC dc = (HDC)wp;
        COLORREF bg = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX ? RGB(44,44,44) : RGB(32,32,32);
        SetTextColor(dc,lp && !IsWindowEnabled((HWND)lp) ? RGB(170,170,170) : RGB(242,242,242));
        SetBkColor(dc,bg);
        SetDCBrushColor(dc,bg);
        return (INT_PTR)GetStockObject(DC_BRUSH);
    }
    return 0;
}

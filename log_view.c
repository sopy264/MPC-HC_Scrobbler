#include "log_view.h"
#include "language.h"
#include <windowsx.h>
#include "theme.h"
#pragma comment(lib,"msimg32.lib")
#include <stdlib.h>
#include <wchar.h>

#define CAPACITY 1000
typedef struct {
    WCHAR *text;
    int width;
    BOOL selected, beforeDrag;
} Row;

typedef struct {
    Row rows[CAPACITY];
    unsigned long long latest;
    int first, count, height, x, y, target, focus, anchor, hot, maxWidth, textHeight;
    BOOL dragging, keyboardFocus;
    POINT origin, pointer;
    HFONT font;
    BOOL layout, followLatest;
    double wheelRemainder;
} View;

static View *state(HWND window)
{
    return (View *)GetWindowLongPtrW(window, GWLP_USERDATA);
}

static int bounded(int value, int limit)
{
    return max(0, min(value, limit));
}

static Row *row_at(View *v, int index)
{
    return &v->rows[(v->first + index) % CAPACITY];
}

// The hit test and all item states use these same content coordinates.
static RECT item_rect(View *v, int index)
{
    int pad = max(1,MulDiv(v->textHeight,5,100));
    int height = min(v->height,v->textHeight + 2*pad);
    int top = index*v->height + (v->height-height)/2;
    RECT rect = {3-pad,top,3+row_at(v,index)->width-8+pad,top+height};
    return rect;
}

static int hit_test(View *v, POINT client)
{
    POINT pt = {client.x+v->x,client.y+v->y};
    int index = pt.y/v->height;
    if (pt.y < 0 || index >= v->count) return -1;
    RECT rect = item_rect(v,index);
    return PtInRect(&rect,pt) ? index : -1;
}

static void update_pointer(HWND w, View *v)
{
    if (v->dragging) return;
    POINT pt;
    RECT client;
    GetClientRect(w,&client);
    if (GetCursorPos(&pt) && WindowFromPoint(pt)==w && ScreenToClient(w,&pt) && PtInRect(&client,pt))
        v->hot = hit_test(v,pt);
    else v->hot = -1;
}

static void select_item(View *v, int index, BOOL ctrl, BOOL shift)
{
    if (shift && v->anchor < 0) v->anchor = v->focus >= 0 ? v->focus : index;
    if (!shift) v->anchor = index;
    for (int i=0;i<v->count;++i) {
        Row *row = row_at(v,i);
        if (shift && i>=min(v->anchor,index) && i<=max(v->anchor,index)) row->selected = TRUE;
        else if (!shift && i==index) row->selected = !ctrl || !row->selected;
        else if (!ctrl) row->selected = FALSE;
    }
    v->focus = index;
}

static RECT drag_rect(View *v)
{
    POINT end = {v->pointer.x+v->x,v->pointer.y+v->y};
    RECT box = {min(v->origin.x,end.x),min(v->origin.y,end.y),
                max(v->origin.x,end.x)+1,max(v->origin.y,end.y)+1};
    return box;
}

static void drag_select(View *v)
{
    RECT box = drag_rect(v);
    for (int i=0;i<v->count;++i) {
        Row *row = row_at(v,i);
        RECT rect = item_rect(v,i), overlap;
        row->selected = row->beforeDrag || IntersectRect(&overlap,&box,&rect);
    }
}

static HGLOBAL selection_text(View *v)
{
    size_t length = 0;
    for (int i=0;i<v->count;++i) {
        Row *row = row_at(v,i);
        if (row->selected) length += wcslen(row->text)+2;
    }
    if (!length) return NULL;
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE,(length+1)*sizeof(WCHAR));
    WCHAR *out = block ? GlobalLock(block) : NULL;
    if (!out) { if (block) GlobalFree(block); return NULL; }
    WCHAR *cursor = out;
    for (int i=0;i<v->count;++i) {
        Row *row = row_at(v,i);
        if (!row->selected) continue;
        if (cursor != out) { *cursor++ = L'\r'; *cursor++ = L'\n'; }
        size_t chars = wcslen(row->text);
        memcpy(cursor,row->text,chars*sizeof(WCHAR));
        cursor += chars;
    }
    *cursor = 0;
    GlobalUnlock(block);
    return block;
}

static void copy_rows(HWND w, View *v)
{
    HGLOBAL block = selection_text(v);
    if (!block) return;
    if (OpenClipboard(w)) {
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,block)) block = NULL;
        CloseClipboard();
    }
    if (block) { GlobalFree(block); MessageBeep(MB_ICONWARNING); }
}

static void measure(HWND window, View *v, Row *row)
{
    HDC dc = GetDC(window);
    HFONT old = SelectObject(dc, v->font);
    SIZE size = {0};
    GetTextExtentPoint32W(dc, row->text, (int)wcslen(row->text), &size);
    SelectObject(dc, old);
    ReleaseDC(window, dc);
    row->width = size.cx + 8;
    v->textHeight = max(1,size.cy);
}

unsigned long long log_view_latest(HWND w) { return state(w)->latest; }

BOOL log_view_insert(HWND w, unsigned long long sequence, const WCHAR *text)
{
    View *v = state(w);
    WCHAR *copy = _wcsdup(text);
    if (!copy) return FALSE;
    if (v->count == CAPACITY) {
        free(row_at(v,0)->text);
        v->first = (v->first + 1) % CAPACITY;
        --v->count;
        if (v->focus >= 0) --v->focus;
        if (v->anchor >= 0) --v->anchor;
        if (v->hot >= 0) --v->hot;
        if (v->dragging) v->origin.y -= v->height;
        v->y = max(0,v->y-v->height);
        v->target = max(0,v->target-v->height);
    }
    Row *row = row_at(v,v->count++);
    *row = (Row){.text=copy};
    measure(w, v, row);
    v->latest = sequence;
    return TRUE;
}

void log_view_refresh(HWND w)
{
    View *v = state(w);
    if (!v || v->layout) return;
    v->layout = TRUE;
    int width = 0;
    for (int i = 0; i < v->count; ++i) width = max(width, row_at(v,i)->width);
    v->maxWidth = width;
    RECT r;
    GetClientRect(w, &r);
    LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    int dpi = GetDpiForWindow(w);
    int barW = GetSystemMetricsForDpi(SM_CXVSCROLL,dpi), barH = GetSystemMetricsForDpi(SM_CYHSCROLL,dpi);
    int fullW = r.right + ((style & WS_VSCROLL) ? barW : 0);
    int fullH = r.bottom + ((style & WS_HSCROLL) ? barH : 0);
    int contentH = v->count * v->height;
    BOOL vertical = contentH > fullH, horizontal = width > fullW;
    horizontal |= width > fullW - (vertical ? barW : 0);
    vertical |= contentH > fullH - (horizontal ? barH : 0);
    horizontal |= width > fullW - (vertical ? barW : 0);
    int pageW = max(1, fullW - (vertical ? barW : 0));
    int pageH = max(1, fullH - (horizontal ? barH : 0));
    v->x = bounded(v->x, width-pageW);
    int bottom = max(0,contentH-pageH);
    if (v->followLatest) v->y = v->target = bottom;
    else {
        v->y = bounded(v->y,bottom);
        v->target = bounded(v->target,bottom);
        v->followLatest = v->target == bottom;
    }
    SCROLLINFO si = {sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, max(0,width-1), pageW, v->x};
    SetScrollInfo(w, SB_HORZ, &si, TRUE);
    si.nMax = max(0,contentH-1); si.nPage = pageH; si.nPos = v->y;
    SetScrollInfo(w, SB_VERT, &si, TRUE);
    if (v->dragging) drag_select(v);
    else update_pointer(w,v);
    v->layout = FALSE;
    if (!!(style & WS_HSCROLL) != !!(GetWindowLongPtrW(w,GWL_STYLE) & WS_HSCROLL))
        PostMessageW(GetParent(w), WM_LOG_BARS_CHANGED, 0, 0);
    InvalidateRect(w,NULL,FALSE);
}

void log_view_set_height(HWND w, int height)
{
    View *v = state(w);
    if (height <= 0 || height == v->height) return;
    v->y = MulDiv(v->y,height,v->height);
    v->target = MulDiv(v->target,height,v->height);
    v->height = height;
    log_view_refresh(w);
}

int log_view_default_height(HWND w)
{
    View *v = state(w);
    int dpi = GetDpiForWindow(w);
    RECT frame = {0};
    LONG_PTR style = GetWindowLongPtrW(w,GWL_STYLE);
    AdjustWindowRectExForDpi(&frame,(DWORD)style,FALSE,(DWORD)GetWindowLongPtrW(w,GWL_EXSTYLE),dpi);
    return MulDiv(v->height,11,2) + frame.bottom-frame.top +
           ((style & WS_HSCROLL) ? GetSystemMetricsForDpi(SM_CYHSCROLL,dpi) : 0);
}

static void scroll_y(HWND w, View *v, int target, BOOL smooth)
{
    RECT r; GetClientRect(w,&r);
    int bottom = max(0,v->count*v->height-r.bottom);
    v->target = bounded(target,bottom);
    v->followLatest = v->target == bottom;
    if (smooth && v->target != v->y && SetTimer(w,1,15,NULL)) return;
    v->y = v->target;
    KillTimer(w,1);
    SetScrollPos(w,SB_VERT,v->y,TRUE);
    if (v->dragging) drag_select(v);
    else update_pointer(w,v);
    InvalidateRect(w,NULL,FALSE);
}

static void draw_marquee(HDC dc, RECT box)
{
    if (IsRectEmpty(&box)) return;
    BOOL contrast = theme_is_contrast(), dark = theme_is_dark();
    if (!contrast) {
        HDC source = CreateCompatibleDC(dc);
        HBITMAP pixel = CreateCompatibleBitmap(dc, 1, 1);
        HGDIOBJ old = source && pixel ? SelectObject(source, pixel) : NULL;
        if (old) {
            BLENDFUNCTION blend = {AC_SRC_OVER, 0, dark ? 64 : 51, 0};
            SetPixelV(source, 0, 0, RGB(0,120,215));
            AlphaBlend(dc, box.left, box.top, box.right-box.left, box.bottom-box.top,
                       source, 0, 0, 1, 1, blend);
            SelectObject(source, old);
        }
        if (pixel) DeleteObject(pixel);
        if (source) DeleteDC(source);
    }
    SetDCBrushColor(dc,contrast ? GetSysColor(COLOR_HIGHLIGHT) :
                       dark ? RGB(77,166,234) : RGB(0,120,215));
    FrameRect(dc, &box, GetStockObject(DC_BRUSH));
}

static void paint(HWND w, View *v)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w,&ps);
    RECT r; GetClientRect(w,&r);
    HDC buffer = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc,max(1,r.right),max(1,r.bottom));
    HGDIOBJ oldBitmap = buffer && bitmap ? SelectObject(buffer,bitmap) : NULL;
    HDC out = oldBitmap ? buffer : dc;
    HFONT oldFont = SelectObject(out,v->font);
    SetBkMode(out,TRANSPARENT);
    BOOL dark = theme_is_dark(), contrast = theme_is_contrast();
    SetDCBrushColor(out, dark ? RGB(32,32,32) : GetSysColor(COLOR_WINDOW));
    FillRect(out,&r,GetStockObject(DC_BRUSH));
    for (int i=v->y/v->height, y=-(v->y%v->height); i<v->count && y<r.bottom; ++i,y+=v->height) {
        RECT box = {0,y,r.right,y+v->height};
        Row *row = row_at(v,i);
        RECT highlight = item_rect(v,i);
        OffsetRect(&highlight,-v->x,-v->y);
        COLORREF ink = dark ? RGB(242,242,242) : GetSysColor(COLOR_WINDOWTEXT);
        BOOL hot = i == v->hot;
        if (row->selected || hot) {
            COLORREF fill;
            if (contrast) {
                fill = GetSysColor(row->selected ? COLOR_HIGHLIGHT : COLOR_BTNFACE);
                ink = GetSysColor(row->selected ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);
            } else if (dark) {
                fill = !row->selected ? RGB(44,44,44) : hot ? RGB(65,65,65) : RGB(56,56,56);
            } else {
                fill = !row->selected ? RGB(240,247,252) : hot ? RGB(203,228,247) :
                       GetFocus()==w ? RGB(214,235,250) : GetSysColor(COLOR_BTNFACE);
            }
            SetDCBrushColor(out,fill);
            FillRect(out,&highlight,GetStockObject(DC_BRUSH));
        }
        SetTextColor(out,ink);
        box.left = 3-v->x;
        DrawTextW(out,row_at(v,i)->text,-1,&box,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);
        if (i==v->focus && v->keyboardFocus && GetFocus()==w) {
            SetDCBrushColor(out, contrast ? ink : dark ? RGB(180,180,180) : RGB(72,108,137));
            FrameRect(out,&highlight,GetStockObject(DC_BRUSH));
        }
    }
    if (v->dragging) {
        RECT region = drag_rect(v);
        OffsetRect(&region,-v->x,-v->y);
        draw_marquee(out, region);
    }
    SelectObject(out,oldFont);
    if (oldBitmap) {
        BitBlt(dc,0,0,r.right,r.bottom,buffer,0,0,SRCCOPY);
        SelectObject(buffer,oldBitmap);
    }
    if (bitmap) DeleteObject(bitmap);
    if (buffer) DeleteDC(buffer);
    EndPaint(w,&ps);
}

static LRESULT CALLBACK view_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    View *v = state(w);
    if (msg == WM_NCCREATE) {
        v = calloc(1,sizeof(*v));
        if (!v) return FALSE;
        v->height=20; v->followLatest=TRUE; v->focus=v->anchor=v->hot=-1; v->font=GetStockObject(DEFAULT_GUI_FONT);
        SetWindowLongPtrW(w,GWLP_USERDATA,(LONG_PTR)v);
    }
    if (!v) return DefWindowProcW(w,msg,wp,lp);
    switch (msg) {
    case WM_SETFOCUS:
        if (v->focus < 0 && v->count) v->focus = min(v->count-1,v->y/v->height);
        v->keyboardFocus = TRUE;
        InvalidateRect(w,NULL,FALSE); return 0;
    case WM_KILLFOCUS:
        InvalidateRect(w,NULL,FALSE); return 0;
    case WM_SIZE: log_view_refresh(w); return 0;
    case WM_SETFONT:
        v->font = wp ? (HFONT)wp : GetStockObject(DEFAULT_GUI_FONT);
        for (int i=0;i<v->count;++i) measure(w,v,row_at(v,i));
        log_view_refresh(w); return 0;
    case WM_GETFONT: return (LRESULT)v->font;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: paint(w,v); return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(w);
        POINT pt = {GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        int hit = hit_test(v,pt);
        v->keyboardFocus = FALSE;
        if (hit >= 0) select_item(v,hit,wp & MK_CONTROL,wp & MK_SHIFT);
        else {
            v->pointer = pt;
            v->origin = (POINT){pt.x+v->x,pt.y+v->y};
            for (int i=0;i<v->count;++i) {
                Row *row = row_at(v,i);
                row->beforeDrag = (wp & MK_CONTROL) && row->selected;
                row->selected = row->beforeDrag;
            }
            if (!(wp & MK_CONTROL)) v->focus = v->anchor = -1;
            v->hot = -1;
            v->dragging = TRUE;
            SetCapture(w);
            SetTimer(w,2,60,NULL);
        }
        InvalidateRect(w,NULL,FALSE); return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = {GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if (v->dragging) {
            v->pointer = pt;
            drag_select(v);
        } else {
            TRACKMOUSEEVENT tracking = {sizeof(tracking),TME_LEAVE,w,0};
            TrackMouseEvent(&tracking);
            int hit = hit_test(v,pt);
            if (v->hot == hit) return 0;
            v->hot = hit;
        }
        InvalidateRect(w,NULL,FALSE); return 0;
    }
    case WM_MOUSELEAVE:
        v->hot = -1;
        InvalidateRect(w,NULL,FALSE); return 0;
    case WM_LBUTTONUP:
        if (v->dragging) {
            v->pointer = (POINT){GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            drag_select(v);
            if (v->focus < 0) {
                for (int i=0;i<v->count;++i) {
                    if (row_at(v,i)->selected) { v->focus = v->anchor = i; break; }
                }
            }
            ReleaseCapture();
        }
        return 0;
    case WM_CAPTURECHANGED:
        v->dragging = FALSE;
        KillTimer(w,2);
        InvalidateRect(w,NULL,FALSE); return 0;
    case WM_COPY: copy_rows(w,v); return 0;
    case WM_CONTEXTMENU: {
        POINT pt = {GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if (pt.x == -1 && pt.y == -1) {
            RECT item = v->focus >= 0 ? item_rect(v,v->focus) : (RECT){0};
            RECT client; GetClientRect(w,&client);
            pt = (POINT){bounded(item.left-v->x,client.right-1),bounded(item.bottom-v->y,client.bottom-1)};
            ClientToScreen(w,&pt);
        } else {
            POINT client = pt;
            ScreenToClient(w,&client);
            int hit = hit_test(v,client);
            SetFocus(w);
            if (hit>=0 && !row_at(v,hit)->selected) select_item(v,hit,FALSE,FALSE);
        }
        InvalidateRect(w,NULL,FALSE);
        BOOL any = FALSE;
        for (int i=0;i<v->count && !any;++i) any = row_at(v,i)->selected;
        HMENU menu = CreatePopupMenu();
        if (menu) {
            AppendMenuW(menu,MF_STRING | (any ? MF_ENABLED : MF_GRAYED),1,tr(UI_menu_copy));
            UINT command = TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,GetParent(w),NULL);
            DestroyMenu(menu);
            if (command==1) copy_rows(w,v);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        UINT lines=3; SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&lines,0);
        RECT r; GetClientRect(w,&r);
        int step = lines == WHEEL_PAGESCROLL ? r.bottom : (int)min(lines,1000)*v->height;
        v->wheelRemainder -= (double)GET_WHEEL_DELTA_WPARAM(wp)*step/WHEEL_DELTA;
        int pixels=(int)v->wheelRemainder;
        v->wheelRemainder-=pixels;
        scroll_y(w,v,v->target+pixels,TRUE); return 0;
    }
    case WM_TIMER: {
        if (wp==2 && v->dragging) {
            RECT r; GetClientRect(w,&r);
            int step = v->pointer.y<0 ? -v->height : v->pointer.y>=r.bottom ? v->height : 0;
            if (step) scroll_y(w,v,v->y+step,FALSE);
            return 0;
        }
        if (wp!=1) return 0;
        int delta=v->target-v->y;
        int step=(abs(delta)+3)/4;
        v->y += delta<0 ? -step : step;
        if (v->y==v->target) KillTimer(w,1);
        SetScrollPos(w,SB_VERT,v->y,TRUE);
        if (v->dragging) drag_select(v);
        else update_pointer(w,v);
        InvalidateRect(w,NULL,FALSE); return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
        RECT r; GetClientRect(w,&r);
        BOOL ctrl = GetKeyState(VK_CONTROL)<0, shift = GetKeyState(VK_SHIFT)<0;
        if (ctrl && wp=='C') { copy_rows(w,v); return 0; }
        if (ctrl && wp=='A') {
            for (int i=0;i<v->count;++i) row_at(v,i)->selected = TRUE;
            InvalidateRect(w,NULL,FALSE); return 0;
        }
        int next=max(0,v->focus), page=max(1,r.bottom/v->height);
        switch (wp) {
        case VK_SPACE:
            if (v->count) {
                v->keyboardFocus = TRUE;
                select_item(v,next,ctrl,shift);
                InvalidateRect(w,NULL,FALSE);
            }
            return 0;
        case VK_UP: --next; break;
        case VK_DOWN: next=v->focus+1; break;
        case VK_PRIOR: next-=page; break;
        case VK_NEXT: next+=page; break;
        case VK_HOME: next=0; break;
        case VK_END: next=v->count-1; break;
        default: return DefWindowProcW(w,msg,wp,lp);
        }
        if (!v->count) return 0;
        next=bounded(next,v->count-1);
        v->keyboardFocus = TRUE;
        if (ctrl && !shift) v->focus = next;
        else select_item(v,next,ctrl,shift);
        int top=next*v->height;
        scroll_y(w,v,min(top,max(v->target,top+v->height-r.bottom)),TRUE);
        InvalidateRect(w,NULL,FALSE); return 0;
    }
    case WM_HSCROLL:
    case WM_VSCROLL: {
        BOOL vertical=msg==WM_VSCROLL;
        int bar=vertical?SB_VERT:SB_HORZ;
        SCROLLINFO si={sizeof(si),SIF_ALL}; GetScrollInfo(w,bar,&si);
        int pos=vertical?v->target:v->x;
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos-=v->height; break;
        case SB_LINEDOWN: pos+=v->height; break;
        case SB_PAGEUP: pos-=(int)si.nPage; break;
        case SB_PAGEDOWN: pos+=(int)si.nPage; break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK: pos=si.nTrackPos; break;
        case SB_TOP: pos=0; break;
        case SB_BOTTOM: pos=si.nMax; break;
        default: return 0;
        }
        if (vertical) scroll_y(w,v,pos,LOWORD(wp)!=SB_THUMBTRACK && LOWORD(wp)!=SB_THUMBPOSITION);
        else { v->x=bounded(pos,si.nMax+1-(int)si.nPage); SetScrollPos(w,bar,v->x,TRUE); update_pointer(w,v); InvalidateRect(w,NULL,FALSE); }
        return 0;
    }
    case WM_NCDESTROY:
        for (int i=0;i<v->count;++i) free(row_at(v,i)->text);
        free(v); SetWindowLongPtrW(w,GWLP_USERDATA,0); break;
    }
    return DefWindowProcW(w,msg,wp,lp);
}

BOOL log_view_register(HINSTANCE instance)
{
    WNDCLASSW wc={.hInstance=instance,.lpszClassName=LOG_VIEW_CLASS,.lpfnWndProc=view_proc,
                  .hCursor=LoadCursorW(NULL,IDC_ARROW)};
    return RegisterClassW(&wc)!=0;
}

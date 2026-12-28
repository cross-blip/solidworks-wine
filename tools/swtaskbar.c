/* swtaskbar.dll: one taskbar entry per open document, as on Windows.
 *
 * SOLIDWORKS (like MFC's MDI frames) creates a hidden proxy window per document (class
 * swThumbnailWnd, titled with the file name) and hands it to ITaskbarList3::RegisterTab.
 * The Windows taskbar then lists the proxy under the program's button and, when the user
 * picks it, activates it; the proxy's WM_ACTIVATE handler switches SOLIDWORKS to that
 * document. Wine's RegisterTab is a stub, so the Linux taskbar only ever saw the frame.
 *
 * Registered (HKLM\Software\Classes\CLSID, see bin/sw-wine) as the server for
 * CLSID_TaskbarList. Each object wraps Wine's own (explorerframe.dll) and forwards every call
 * to it except these:
 *   RegisterTab   puts the proxy in the taskbar (Wine's AddTab, which overrides its tool-window
 *                 style) and shows it minimized, so it gets a taskbar entry but never a place on
 *                 screen. patch-winex11-focus.py keeps such windows out of Alt+Tab and the pager.
 *   SetTabActive  hides the active document's proxy: SOLIDWORKS' own taskbar entry, with its live
 *                 preview, stands for that document, so it is not listed twice. The previously
 *                 active document gets its minimized entry back.
 *   UnregisterTab hides the proxy again.
 * The frame's title as the desktop sees it starts with the document ("bolt.sldprt - SOLIDWORKS ..."
 * instead of "SOLIDWORKS ... - [bolt.sldprt]"): Plasma cuts long titles off, and the frame's entry
 * stands for the active document. A subclass on the frame stores the reordered title (that is what
 * Wine hands to X11) but answers WM_GETTEXT with the program's own title, so SOLIDWORKS and its
 * add-ins still read the title they set; other processes see the reordered one.
 * Picking the entry makes the window manager restore the proxy; Wine turns that into
 * WM_SYSCOMMAND SC_RESTORE, which the proxy's subclass answers by bringing the frame forward
 * and sending the proxy WM_ACTIVATE instead of restoring it. Wine takes the window manager's
 * restore as the state it wants from then on, so the subclass also re-applies the (unchanged)
 * minimized state, which makes Wine ask the window manager to minimize the proxy again;
 * otherwise Wine sent SC_RESTORE over and over and SOLIDWORKS spun.
 *
 * Previews. Plasma's preview of a minimized window is what that window last drew, and a proxy that
 * only ever existed minimized showed black. So each time an entry comes (back), its proxy draws a
 * picture first: the program is asked for one as the Windows taskbar would ask
 * (WM_DWMSENDICONICTHUMBNAIL; its DwmSetIconicThumbnail import, a stub in Wine, is pointed here),
 * then the proxy is shown, made all but transparent, painted, minimized and made opaque again. Two
 * details matter (found under a headless KWin): the window must be shown before it is made layered,
 * or Wine never draws it, and its alpha must be 1, not 0, or KWin asks it for no frame. Without a
 * usable picture the preview is a card with the document's name. If the file C:\swtaskbar.log
 * exists, what happened to the pictures is appended to it. Test: tools/debug/thumbharness.py.
 *
 * Recent documents. The Recent list (the R key, the Welcome dialog) opens a document by posting
 * the frame MFC's WM_COMMAND ID_FILE_MRU_FILE1 + n, and SOLIDWORKS ignored it under Wine: the
 * dialog closed and nothing opened, even with the command posted by hand. A WH_GETMESSAGE hook on
 * the thread that created the taskbar object takes that command, looks up entry n+1 of the
 * program's "Recent File List" (the SOLIDWORKS version key written most recently) and opens the
 * file the way Explorer would (ShellExecute, which reaches the running SOLIDWORKS through its
 * file association), then drops the command. The same hook subclasses the main frame as soon as it
 * sees it (before any document is open) for the display handling described at fit_to_monitor.
 *
 * Built by build-pe.sh with MinGW. Exports DllGetClassObject, DllCanUnloadNow. */
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winternl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include "swguard.h"
#include "swregcache.h"

static const WCHAR prop_frame[] = L"swtaskbar.frame", prop_proc[] = L"swtaskbar.proc";
static const WCHAR prop_active[] = L"swtaskbar.active";    /* on the frame: the active document's proxy */
static const WCHAR prop_title[] = L"swtaskbar.title";      /* on the frame: its own title, when reordered */
static const WCHAR prop_monitor[] = L"swtaskbar.monitor";  /* on the frame: the monitor it last settled on */
static const WCHAR prop_wasmax[] = L"swtaskbar.wasmax";    /* on the frame: maximized before this drag */

struct taskbar
{
    ITaskbarList4 ITaskbarList4_iface;
    LONG ref;
    ITaskbarList4 *inner;
};

static struct taskbar *impl(ITaskbarList4 *iface) { return CONTAINING_RECORD(iface, struct taskbar, ITaskbarList4_iface); }

#define PREVIEW_TIMER 0x5357          /* on the program's proxy window */
#define PREVIEW_W 400
#define PREVIEW_H 250

static const WCHAR prop_preview[] = L"swtaskbar.preview";
struct preview { HBITMAP picture; int stage; };   /* stage 0: idle */
static ITaskbarList4 *wine_taskbar;   /* Wine's own, to make an entry anew */

static void note(const char *what, int a, int b)
{
    HANDLE f = CreateFileW(L"C:\\swtaskbar.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char line[128];
    DWORD n;

    if (f == INVALID_HANDLE_VALUE) return;
    n = wsprintfA(line, "%s %d %d\r\n", what, a, b);
    WriteFile(f, line, n, &n, NULL);
    CloseHandle(f);
}

typedef HRESULT (WINAPI *set_thumbnail_t)(HWND, HBITMAP, DWORD);
static set_thumbnail_t real_set_thumbnail;

static HRESULT WINAPI keep_thumbnail(HWND hwnd, HBITMAP bitmap, DWORD flags)
{
    struct preview *pv = GetPropW(hwnd, prop_preview);
    HBITMAP copy;
    BITMAP bm = {0};

    if (!pv) return real_set_thumbnail ? real_set_thumbnail(hwnd, bitmap, flags) : S_OK;
    if ((copy = CopyImage(bitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION)))
    {
        if (pv->picture) DeleteObject(pv->picture);
        pv->picture = copy;
        GetObjectW(copy, sizeof(bm), &bm);
    }
    note("picture received", bm.bmWidth, bm.bmHeight);
    return S_OK;
}

/* point the module's import of dll!function at ours; *real gets what was there */
static BOOL hook_import(HMODULE module, const char *dll, const char *function, void *ours, void **real)
{
    BYTE *base = (BYTE *)module;
    IMAGE_NT_HEADERS *nt;
    IMAGE_DATA_DIRECTORY dir;
    IMAGE_IMPORT_DESCRIPTOR *d;

    if (!base) return FALSE;
    nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return FALSE;
    for (d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++)
    {
        IMAGE_THUNK_DATA *name, *func;
        if (lstrcmpiA((char *)(base + d->Name), dll) || !d->OriginalFirstThunk) continue;
        name = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        func = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; name->u1.AddressOfData; name++, func++)
        {
            DWORD old;
            if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal) ||
                lstrcmpA((char *)((IMAGE_IMPORT_BY_NAME *)(base + name->u1.AddressOfData))->Name, function))
                continue;
            if (func->u1.Function == (ULONG_PTR)ours) return TRUE;
            if (!VirtualProtect(&func->u1.Function, sizeof(func->u1.Function), PAGE_READWRITE, &old)) return FALSE;
            *real = (void *)func->u1.Function;
            func->u1.Function = (ULONG_PTR)ours;
            VirtualProtect(&func->u1.Function, sizeof(func->u1.Function), old, &old);
            return TRUE;
        }
    }
    return FALSE;
}

typedef BOOL (WINAPI *print_window_t)(HWND, HDC, UINT);
static print_window_t real_print_window;

static BOOL CALLBACK paint_pending(HWND hwnd, LPARAM lp)
{
    if (GetWindowThreadProcessId(hwnd, NULL) == GetCurrentThreadId() && IsWindowVisible(hwnd))
        RedrawWindow(hwnd, NULL, 0, RDW_UPDATENOW | RDW_NOCHILDREN);
    return TRUE;
}

/* PrintWindow that can't wait for anybody. SOLIDWORKS takes its taskbar pictures with it, in idle time after
   a document opens. Wine's makes every window below the one asked for paint itself anew, in turn, also those
   of other threads, and has no time limit: the task pane holds a browser (Chromium) window, and when its
   thread was stuck, SOLIDWORKS froze for good. Then it copies what is on the window. Do the same copy, but
   have only our own windows paint, and only what they still had to. */
static BOOL WINAPI print_window(HWND hwnd, HDC hdc, UINT flags)
{
    RECT r;
    HDC dc;
    BOOL ok;

    if (!IsWindowVisible(hwnd) || (flags & ~3u))
        return real_print_window ? real_print_window(hwnd, hdc, flags) : FALSE;     /* draws no window then */
    paint_pending(hwnd, 0);
    EnumChildWindows(hwnd, paint_pending, 0);
    if (!((flags & PW_CLIENTONLY) ? GetClientRect(hwnd, &r) : GetWindowRect(hwnd, &r))) return FALSE;
    if (!(dc = (flags & PW_CLIENTONLY) ? GetDC(hwnd) : GetWindowDC(hwnd))) return FALSE;
    ok = BitBlt(hdc, 0, 0, r.right - r.left, r.bottom - r.top, dc, 0, 0, SRCCOPY);
    ReleaseDC(hwnd, dc);
    return ok;
}

/* the module that makes SOLIDWORKS' taskbar pictures (sldwin7helperu.dll); sldappu.dll prints windows too */
static BOOL hook_thumbnails(HMODULE module)
{
    if (!hook_import(module, "dwmapi.dll", "DwmSetIconicThumbnail", keep_thumbnail, (void **)&real_set_thumbnail)) return FALSE;
    if (!hook_import(module, "user32.dll", "PrintWindow", print_window, (void **)&real_print_window))
        note("no PrintWindow import found", 0, 0);
    hook_import(GetModuleHandleW(L"sldappu.dll"), "user32.dll", "PrintWindow", print_window, (void **)&real_print_window);
    return TRUE;
}

/* SOLIDWORKS' built-in browser (SWCEFComWrapper.dll around Chromium) sizes the browser's window from the main
   thread with SetWindowPos. The window belongs to a thread of the browser, so Wine sends it the new position and
   waits for the answer, with no time limit: when that thread was stuck, SOLIDWORKS froze for good (Hans, Makers
   2027). The same call is now made on a thread of its own, and the main thread waits for that, answering sent
   messages as it did, but not for ever. While a call is still stuck, the next ones only leave the position for
   the browser (SWP_ASYNCWINDOWPOS), which takes it when it goes on. */
#define PANEL_WAIT 2000     /* ms; a healthy browser answers in a few */

struct panel_pos { HWND hwnd, after; int x, y, cx, cy; UINT flags; DPI_AWARENESS_CONTEXT dpi; };

static DWORD WINAPI panel_pos_thread(void *arg)
{
    struct panel_pos p = *(struct panel_pos *)arg;

    HeapFree(GetProcessHeap(), 0, arg);
    SetThreadDpiAwarenessContext(p.dpi);
    return SetWindowPos(p.hwnd, p.after, p.x, p.y, p.cx, p.cy, p.flags);
}

static BOOL WINAPI panel_set_window_pos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    static HANDLE stuck;        /* the call that didn't come back, and the thread it waits for */
    static DWORD stuck_on;
    DWORD owner = GetWindowThreadProcessId(hwnd, NULL), start, waited, ret = FALSE;
    struct panel_pos *p;
    HANDLE thread;
    MSG msg;

    if (!owner || owner == GetCurrentThreadId() || (flags & SWP_ASYNCWINDOWPOS))
        return SetWindowPos(hwnd, after, x, y, cx, cy, flags);
    if (stuck && WaitForSingleObject(stuck, 0) == WAIT_OBJECT_0)
    {
        CloseHandle(stuck);
        stuck = NULL;
        note("browser panel answers again", stuck_on, 0);
    }
    if ((stuck && stuck_on == owner) || !(p = HeapAlloc(GetProcessHeap(), 0, sizeof(*p))))
        return SetWindowPos(hwnd, after, x, y, cx, cy, flags | SWP_ASYNCWINDOWPOS);
    *p = (struct panel_pos){ hwnd, after, x, y, cx, cy, flags, GetThreadDpiAwarenessContext() };
    if (!(thread = CreateThread(NULL, 0, panel_pos_thread, p, 0, NULL)))
    {
        HeapFree(GetProcessHeap(), 0, p);
        return SetWindowPos(hwnd, after, x, y, cx, cy, flags | SWP_ASYNCWINDOWPOS);
    }
    for (start = GetTickCount(); (waited = GetTickCount() - start) < PANEL_WAIT;)
    {
        DWORD r = MsgWaitForMultipleObjects(1, &thread, FALSE, PANEL_WAIT - waited, QS_SENDMESSAGE);
        if (r == WAIT_OBJECT_0)
        {
            GetExitCodeThread(thread, &ret);
            CloseHandle(thread);
            return ret;
        }
        if (r != WAIT_OBJECT_0 + 1) break;
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);     /* the browser may ask us something first */
    }
    note("browser panel does not answer, not waiting for it", owner, 0);
    if (stuck) CloseHandle(stuck);
    stuck = thread;
    stuck_on = owner;
    return TRUE;
}

struct dll_notification { ULONG flags; const UNICODE_STRING *full, *base; void *module; ULONG size; };

static void hook_panel(HMODULE module)
{
    void *real;
    if (module && !hook_import(module, "user32.dll", "SetWindowPos", panel_set_window_pos, &real))
        note("no SetWindowPos import found in the browser wrapper", 0, 0);
}

/* called with the loader's lock held, before the DLL runs */
static void CALLBACK dll_loaded(ULONG reason, const struct dll_notification *dll, void *arg)
{
    static const WCHAR name[] = L"SWCEFComWrapper.dll";
    if (reason == 1 && dll->base->Length == sizeof(name) - sizeof(WCHAR) &&
        !_wcsnicmp(dll->base->Buffer, name, ARRAYSIZE(name) - 1))
        hook_panel(dll->module);
}

/* the wrapper is loaded with the first browser panel, before or after this DLL */
static void watch_panel(void)
{
    LONG (NTAPI *reg)(ULONG, void *, void *, void **) =
        (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification");
    static LONG once;
    static void *cookie;

    if (InterlockedExchange(&once, 1)) return;
    if (!reg || reg(0, dll_loaded, NULL, &cookie)) note("can't watch for the browser wrapper", 0, 0);
    hook_panel(GetModuleHandleW(L"SWCEFComWrapper.dll"));
}

/* a picture that is black all over says nothing: show the name instead */
static BOOL blank(HBITMAP bitmap)
{
    DIBSECTION ds;
    const DWORD *pixel;
    int i, n;

    if (GetObjectW(bitmap, sizeof(ds), &ds) != sizeof(ds) || ds.dsBm.bmBitsPixel != 32 || !ds.dsBm.bmBits) return FALSE;
    pixel = ds.dsBm.bmBits;
    n = ds.dsBm.bmWidth * ds.dsBm.bmHeight;
    for (i = 0; i < n; i += 17)
        if (pixel[i] & 0x00ffffff) return FALSE;
    return TRUE;
}

static void paint_preview(HWND hwnd, struct preview *pv)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps), mem;
    HBRUSH back = CreateSolidBrush(RGB(43, 45, 49));
    HGDIOBJ old;
    BITMAP bm;
    RECT r;

    GetClientRect(hwnd, &r);
    FillRect(dc, &r, back);
    DeleteObject(back);
    if (pv->picture && !blank(pv->picture) && GetObjectW(pv->picture, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0)
    {
        int w = r.right, h = MulDiv(bm.bmHeight, r.right, bm.bmWidth);
        if (h > r.bottom) { h = r.bottom; w = MulDiv(bm.bmWidth, r.bottom, bm.bmHeight); }
        mem = CreateCompatibleDC(dc);
        old = SelectObject(mem, pv->picture);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, (r.right - w) / 2, (r.bottom - h) / 2, w, h, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    else
    {
        WCHAR title[MAX_PATH] = L"";
        HFONT font = CreateFontW(-28, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        GetWindowTextW(hwnd, title, MAX_PATH);
        old = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(235, 235, 235));
        InflateRect(&r, -16, -16);
        DrawTextW(dc, title, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, old);
        DeleteObject(font);
    }
    EndPaint(hwnd, &ps);
}

/* cancel a picture being drawn and leave the proxy hidden */
static void stop_preview(HWND tab)
{
    struct preview *pv = GetPropW(tab, prop_preview);

    if (!pv || !pv->stage) return;
    KillTimer(tab, PREVIEW_TIMER);
    pv->stage = 0;
    ShowWindow(tab, SW_HIDE);
}

/* give a hidden proxy its minimized entry, with a picture; in steps, from a timer */
static void start_preview(HWND tab)
{
    struct preview *pv = GetPropW(tab, prop_preview);

    if (!pv) { ShowWindow(tab, SW_SHOWMINNOACTIVE); return; }
    pv->stage = 1;
    SetTimer(tab, PREVIEW_TIMER, 1000, NULL);
}

/* A proxy that was picked has an X11 window the desktop remembers as minimized, and nothing Wine draws on
   it afterwards shows: give it a new one, as a first-time proxy has. Wine drops the X11 window of a
   message-only window. */
static void renew_window(HWND tab)
{
    MSG msg;

    SetWindowLongPtrW(tab, GWL_STYLE, GetWindowLongPtrW(tab, GWL_STYLE) & ~(LONG_PTR)WS_MINIMIZE);
    SetParent(tab, HWND_MESSAGE);
    SetParent(tab, GetDesktopWindow());
    SetWindowPos(tab, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (wine_taskbar) ITaskbarList4_AddTab(wine_taskbar, tab);
    PeekMessageW(&msg, 0, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

static void preview_step(HWND tab, HWND frame, struct preview *pv)
{
    if (pv->stage == 1)
    {
        MONITORINFO mi = { sizeof(mi) };
        RECT r = { 0, 0, PREVIEW_W, PREVIEW_H };
        LONG_PTR ex;

        SendMessageW(tab, WM_DWMSENDICONICTHUMBNAIL, 0, MAKELPARAM(PREVIEW_H, PREVIEW_W));
        if (IsIconic(tab)) renew_window(tab);     /* it was picked: hidden but still flagged minimized */
        ex = GetWindowLongPtrW(tab, GWL_EXSTYLE) & ~(WS_EX_LAYERED | WS_EX_TRANSPARENT);
        SetWindowLongPtrW(tab, GWL_EXSTYLE, ex);
        AdjustWindowRectEx(&r, GetWindowLongW(tab, GWL_STYLE), FALSE, ex);
        GetMonitorInfoW(MonitorFromWindow(frame, MONITOR_DEFAULTTOPRIMARY), &mi);
        pv->stage = 2;      /* before showing: the show itself can send WM_ACTIVATE, which must not switch documents */
        /* SetWindowPos, not ShowWindow: it never asks the desktop to focus the proxy */
        SetWindowPos(tab, 0, (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2,
                     (mi.rcWork.top + mi.rcWork.bottom - (r.bottom - r.top)) / 2, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (pv->stage != 2) return;
        SetWindowLongPtrW(tab, GWL_EXSTYLE, ex | WS_EX_LAYERED | WS_EX_TRANSPARENT);
        SetLayeredWindowAttributes(tab, 0, 1, LWA_ALPHA);
        InvalidateRect(tab, NULL, TRUE);
        UpdateWindow(tab);
        SetTimer(tab, PREVIEW_TIMER, 800, NULL);
    }
    else if (pv->stage == 2)
    {
        ShowWindow(tab, SW_SHOWMINNOACTIVE);
        pv->stage = 3;
        SetTimer(tab, PREVIEW_TIMER, 800, NULL);
    }
    else
    {
        FLASHWINFO quiet = { sizeof(quiet), tab, FLASHW_STOP, 0, 0 };
        if (pv->stage == 3) SetLayeredWindowAttributes(tab, 0, 255, LWA_ALPHA);
        FlashWindowEx(&quiet);      /* drop a "wants attention" mark the desktop may have put on the entry */
        KillTimer(tab, PREVIEW_TIMER);
        pv->stage = 0;
        note("entry ready", pv->picture != NULL, pv->picture ? !blank(pv->picture) : 0);
    }
}

/* The active document has no entry of its own; the one that was active gets its entry back. */
static void set_active(HWND frame, HWND tab)
{
    HWND old = GetPropW(frame, prop_active);

    if (old == tab) return;
    SetPropW(frame, prop_active, tab);
    if (old && GetPropW(old, prop_frame) == frame && !IsWindowVisible(old)) start_preview(old);
    if (tab) stop_preview(tab);
    if (tab && IsIconic(tab)) ShowWindow(tab, SW_HIDE);
}

/* The user picked the document's taskbar entry: show SOLIDWORKS with that document. */
static void activate_tab(HWND tab, HWND frame, WNDPROC proc)
{
    /* still minimized on the Win32 side: a frame change makes Wine request that from the window manager */
    SetWindowPos(tab, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (IsIconic(frame)) ShowWindow(frame, SW_RESTORE);
    SetForegroundWindow(frame);
    CallWindowProcW(proc, tab, WM_ACTIVATE, WA_CLICKACTIVE, 0);
    set_active(frame, tab);     /* in case the program does not call SetTabActive for it */
}

static LRESULT CALLBACK tab_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC proc = GetPropW(hwnd, prop_proc);
    HWND frame = GetPropW(hwnd, prop_frame);
    struct preview *pv = GetPropW(hwnd, prop_preview);

    if (pv && frame)
    {
        if (msg == WM_TIMER && wp == PREVIEW_TIMER) { preview_step(hwnd, frame, pv); return 0; }
        if (msg == WM_PAINT) { paint_preview(hwnd, pv); return 0; }
        if (msg == WM_ERASEBKGND) return 1;
        /* minimizing must leave the picture as it is: Wine would shrink the window to its minimized box and
           paint that over the top left corner */
        if (pv->stage && msg == WM_NCPAINT && IsIconic(hwnd)) return 0;
        if (pv->stage == 2 && msg == WM_WINDOWPOSCHANGING && IsIconic(hwnd))
        {
            ((WINDOWPOS *)lp)->flags |= SWP_NOSIZE | SWP_NOMOVE | SWP_NOREDRAW;
            return 0;
        }
        /* while the proxy is on screen to be drawn (stage 2), it must not switch documents */
        if (pv->stage == 2 && msg == WM_ACTIVATE && LOWORD(wp) != WA_INACTIVE) return 0;
        if (pv->stage == 2 && msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    }
    if (msg == WM_SYSCOMMAND && frame && ((wp & 0xfff0) == SC_RESTORE || (wp & 0xfff0) == SC_MAXIMIZE))
    {
        activate_tab(hwnd, frame, proc);
        return 0;   /* stay minimized */
    }
    if (msg == WM_NCDESTROY)
    {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)proc);
        RemovePropW(hwnd, prop_proc);
        RemovePropW(hwnd, prop_frame);
        if ((pv = RemovePropW(hwnd, prop_preview)))
        {
            KillTimer(hwnd, PREVIEW_TIMER);
            if (pv->picture) DeleteObject(pv->picture);
            HeapFree(GetProcessHeap(), 0, pv);
        }
    }
    return CallWindowProcW(proc, hwnd, msg, wp, lp);
}

/* "App - [Document]" -> "Document - App"; FALSE for any other title */
static BOOL document_first(const WCHAR *text, WCHAR *out, size_t size)
{
    const WCHAR *sep = wcsstr(text, L" - [");
    size_t len = wcslen(text), app, doc;

    if (!sep || text[len - 1] != L']') return FALSE;
    app = sep - text;
    doc = len - 1 - (app + 4);
    if (!doc || doc + 3 + app + 1 > size) return FALSE;
    memcpy(out, sep + 4, doc * sizeof(WCHAR));
    memcpy(out + doc, L" - ", 3 * sizeof(WCHAR));
    memcpy(out + doc + 3, text, app * sizeof(WCHAR));
    out[doc + 3 + app] = 0;
    return TRUE;
}

/* After the program set its title: store the reordered one, keep the program's for WM_GETTEXT */
static void reorder_title(HWND frame)
{
    WCHAR text[512], shown[512], *copy;

    /* the title as stored: SOLIDWORKS' frame stores its own "SOLIDWORKS ... - [doc]", not the text it was sent */
    if (!InternalGetWindowText(frame, text, ARRAYSIZE(text)) || !document_first(text, shown, ARRAYSIZE(shown))) return;
    if (!(copy = HeapAlloc(GetProcessHeap(), 0, (wcslen(text) + 1) * sizeof(WCHAR)))) return;
    wcscpy(copy, text);
    DefWindowProcW(frame, WM_SETTEXT, 0, (LPARAM)shown);   /* stores it and updates the X11 title */
    SetPropW(frame, prop_title, copy);
}

/* Dragging the title bar of a maximized window: Windows restores it under the mouse and moves it on; Wine does
   neither move nor resize a maximized window (X11DRV_SysCommand and its own move loop both give up), so a maximized
   SOLIDWORKS, which draws its own title bar, could not be dragged at all. Wait until the mouse really moves with the
   button held (a click or double-click stays as it was), then restore the window with the same spot of its title
   bar under the mouse; the caller then starts an ordinary move. TRUE when restored, with *pt the mouse position. */
static BOOL drag_restore(HWND hwnd, POINT *pt)
{
    WINDOWPLACEMENT place = { sizeof(place) };
    int cx = GetSystemMetrics(SM_CXDRAG), cy = GetSystemMetrics(SM_CYDRAG), w, h, left, top;
    DWORD end = GetTickCount() + 15000;
    POINT start;
    RECT r;
    MSG msg;

    GetCursorPos(&start);
    for (;;)
    {
        /* let Wine read the X events (it does so in this thread) without taking messages off the queue */
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);
        if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return FALSE;
        GetCursorPos(pt);
        if (abs(pt->x - start.x) > cx || abs(pt->y - start.y) > cy) break;
        if ((int)(GetTickCount() - end) > 0) return FALSE;
        Sleep(10);
    }
    if (!GetWindowRect(hwnd, &r) || r.right <= r.left || !GetWindowPlacement(hwnd, &place)) return FALSE;
    w = place.rcNormalPosition.right - place.rcNormalPosition.left;
    h = place.rcNormalPosition.bottom - place.rcNormalPosition.top;
    /* a stored normal size can be useless (SOLIDWORKS had 1920 x 233): then use 2/3 of the maximized size */
    if (w * 5 < (r.right - r.left) * 2 || h * 5 < (r.bottom - r.top) * 2 || w >= r.right - r.left)
        w = (r.right - r.left) * 2 / 3, h = (r.bottom - r.top) * 2 / 3;
    left = pt->x - MulDiv(start.x - r.left, w, r.right - r.left);
    top = pt->y - (start.y - r.top);
    SetRect(&place.rcNormalPosition, left, top, left + w, top + h);
    place.showCmd = SW_SHOWNORMAL;
    place.flags = 0;
    SetWindowPlacement(hwnd, &place);
    return !IsZoomed(hwnd);
}

/* Moving between displays. Wine leaves the window as it was: a maximized window dragged from the
   3440 px display kept a 2/3 size wider than the 1920 px one. Once a move has settled (no button held)
   on another monitor, the frame is fitted to the monitor it is on: maximized again if it was maximized,
   otherwise shrunk to fit and centred if it no longer fits, or pulled back on screen. A display being
   plugged in or unplugged is left to the window manager (tools/sw-displays.js, a KWin script): Wine
   keeps its old idea of the screens after such a change, so placement from in here would be wrong. */
#define FIT_TIMER 0x5357f17   /* timer ids on the frame; SOLIDWORKS' own are small numbers */

/* the monitor's work area; Wine takes it from _NET_WORKAREA, which KWin gives as one rectangle over all
   monitors, so a monitor outside that rectangle (the laptop below the large display's panel) lost most
   of its height. shortcut: with two or more monitors, a work area that cuts more than 15 % of its monitor
   is taken as wrong and the whole monitor is used; upgrade if Wine gets per-monitor work areas
   (_GTK_WORKAREAS_D0) from KWin. With one monitor the work area is right: after a display is unplugged
   Wine can keep the old monitor size for a while, but the work area follows the remaining display. */
static RECT monitor_work_area(HMONITOR mon)
{
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    if (GetSystemMetrics(SM_CMONITORS) < 2) return mi.rcWork;
    if ((mi.rcWork.bottom - mi.rcWork.top) * 100 < (mi.rcMonitor.bottom - mi.rcMonitor.top) * 85 ||
        (mi.rcWork.right - mi.rcWork.left) * 100 < (mi.rcMonitor.right - mi.rcMonitor.left) * 85)
        return mi.rcMonitor;
    return mi.rcWork;
}

static void fit_to_monitor(HWND hwnd, HMONITOR mon, BOOL maximize)
{
    WINDOWPLACEMENT place = { sizeof(place) };
    RECT work = monitor_work_area(mon), r;
    int ww = work.right - work.left, wh = work.bottom - work.top, w, h;

    if (!GetWindowRect(hwnd, &r) || !GetWindowPlacement(hwnd, &place)) return;
    if (maximize)
    {
        /* normal size 2/3 of this monitor, centred, then maximized on it */
        w = ww * 2 / 3, h = wh * 2 / 3;
        SetRect(&place.rcNormalPosition, work.left + (ww - w) / 2, work.top + (wh - h) / 2, 0, 0);
        place.rcNormalPosition.right = place.rcNormalPosition.left + w;
        place.rcNormalPosition.bottom = place.rcNormalPosition.top + h;
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);   /* Wine maximizes on the normal position's monitor */
        place.showCmd = SW_SHOWMAXIMIZED;
        place.flags = 0;
        SetWindowPlacement(hwnd, &place);
        return;
    }
    w = min(r.right - r.left, ww), h = min(r.bottom - r.top, wh);
    if (w < r.right - r.left || h < r.bottom - r.top)
    {
        /* too large for this monitor: 90 % of it at most, centred */
        w = min(w, ww * 9 / 10), h = min(h, wh * 9 / 10);
        SetWindowPos(hwnd, NULL, work.left + (ww - w) / 2, work.top + (wh - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (r.left < work.left || r.top < work.top || r.right > work.right || r.bottom > work.bottom)
        SetWindowPos(hwnd, NULL, min(max(r.left, work.left), work.right - w), min(max(r.top, work.top), work.bottom - h),
                     0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
}

/* Maximizing uses the work area too: SOLIDWORKS answers WM_GETMINMAXINFO with its monitor's work area
   (and Wine's default would be the same), so on the laptop it maximized to 1920 x 719. When that work
   area looks wrong (see monitor_work_area), the answer is changed to the right one. */
static void fix_max_info(HWND hwnd, MINMAXINFO *mm)
{
    MONITORINFO mi = { sizeof(mi) };
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    RECT work;
    int b;

    if (!GetMonitorInfoW(mon, &mi)) return;
    work = monitor_work_area(mon);
    if (EqualRect(&work, &mi.rcWork)) return;   /* Wine has it right */
    if (mm->ptMaxPosition.x == mi.rcWork.left - (b = mi.rcWork.left - mm->ptMaxPosition.x) && b >= 0 &&
        mm->ptMaxPosition.y == mi.rcWork.top - b && mm->ptMaxSize.x == mi.rcWork.right - mi.rcWork.left + 2 * b &&
        mm->ptMaxSize.y == mi.rcWork.bottom - mi.rcWork.top + 2 * b)
        ;   /* SOLIDWORKS asked for exactly that work area (plus b px of border): use the right one */
    else if ((b = mm->ptMaxSize.x - GetSystemMetrics(SM_CXSCREEN)) >= 0 && b == mm->ptMaxSize.y - GetSystemMetrics(SM_CYSCREEN) &&
             mm->ptMaxPosition.x == -b / 2 && mm->ptMaxPosition.y == -b / 2)
        b /= 2;   /* Wine's untouched default (primary monitor plus borders), which Wine would map to that work area */
    else return;  /* the program wants something else */
    mm->ptMaxPosition.x = work.left - b;
    mm->ptMaxPosition.y = work.top - b;
    mm->ptMaxSize.x = work.right - work.left + 2 * b;
    mm->ptMaxSize.y = work.bottom - work.top + 2 * b;
}

/* SOLIDWORKS also sizes its maximized frame to the work area itself: a frame being placed exactly over a
   monitor's wrong work area is placed over the right one instead */
static void fix_window_pos(WINDOWPOS *pos)
{
    MONITORINFO mi = { sizeof(mi) };
    RECT r, work;
    HMONITOR mon;

    if ((pos->flags & (SWP_NOSIZE | SWP_NOMOVE)) || pos->cx <= 0 || pos->cy <= 0) return;
    SetRect(&r, pos->x, pos->y, pos->x + pos->cx, pos->y + pos->cy);
    mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &mi) || !EqualRect(&r, &mi.rcWork)) return;
    work = monitor_work_area(mon);
    pos->x = work.left, pos->y = work.top, pos->cx = work.right - work.left, pos->cy = work.bottom - work.top;
}

/* a move or size change has settled: fit the frame if it now sits on another monitor */
static DWORD display_changed;   /* tick count of the last WM_DISPLAYCHANGE */

static void settle(HWND hwnd)
{
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), last = GetPropW(hwnd, prop_monitor);
    BOOL wasmax = RemovePropW(hwnd, prop_wasmax) != NULL;

    /* right after a display change Wine's screens can be stale and the window manager is placing the
       window (tools/sw-displays.js): only note where it is */
    if (display_changed && GetTickCount() - display_changed < 8000) last = NULL;
    if (last && mon != last && !IsIconic(hwnd)) fit_to_monitor(hwnd, mon, wasmax || IsZoomed(hwnd));
    SetPropW(hwnd, prop_monitor, MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
}

static LRESULT CALLBACK frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    POINT pt;

    WNDPROC proc = GetPropW(hwnd, prop_proc);
    WCHAR *title = GetPropW(hwnd, prop_title);
    LRESULT ret;

    switch (msg)
    {
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_MOVE && (wp & 0x0f) && IsZoomed(hwnd) && drag_restore(hwnd, &pt))
        {
            SetPropW(hwnd, prop_wasmax, (HANDLE)1);
            return CallWindowProcW(proc, hwnd, msg, wp, MAKELPARAM(pt.x, pt.y));
        }
        break;
    case WM_WINDOWPOSCHANGED:
        if (!(((WINDOWPOS *)lp)->flags & SWP_NOMOVE) || !(((WINDOWPOS *)lp)->flags & SWP_NOSIZE))
            SetTimer(hwnd, FIT_TIMER, 400, NULL);
        break;
    case WM_WINDOWPOSCHANGING:
        ret = CallWindowProcW(proc, hwnd, msg, wp, lp);
        fix_window_pos((WINDOWPOS *)lp);
        return ret;
    case WM_DISPLAYCHANGE:
        display_changed = GetTickCount() | 1;
        break;
    case WM_GETMINMAXINFO:
        ret = CallWindowProcW(proc, hwnd, msg, wp, lp);
        fix_max_info(hwnd, (MINMAXINFO *)lp);
        return ret;
    case WM_TIMER:
        if (wp == FIT_TIMER)
        {
            if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) return 0;   /* still dragging: the timer fires again */
            KillTimer(hwnd, FIT_TIMER);
            settle(hwnd);
            return 0;
        }
        break;
    case WM_SETTEXT:    /* the program sees and stores its own title first */
        HeapFree(GetProcessHeap(), 0, RemovePropW(hwnd, prop_title));
        ret = CallWindowProcW(proc, hwnd, msg, wp, lp);
        reorder_title(hwnd);
        return ret;
    case WM_GETTEXT:
        if (!title) break;
        if (!wp) return 0;
        lstrcpynW((WCHAR *)lp, title, wp);
        return wcslen((WCHAR *)lp);
    case WM_GETTEXTLENGTH:
        if (title) return wcslen(title);
        break;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)proc);
        RemovePropW(hwnd, prop_proc);
        RemovePropW(hwnd, prop_monitor);
        RemovePropW(hwnd, prop_wasmax);
        HeapFree(GetProcessHeap(), 0, RemovePropW(hwnd, prop_title));
        break;
    }
    return CallWindowProcW(proc, hwnd, msg, wp, lp);
}

static void subclass_frame(HWND frame)
{
    if (GetPropW(frame, prop_proc)) return;
    SetPropW(frame, prop_proc, (HANDLE)SetWindowLongPtrW(frame, GWLP_WNDPROC, (LONG_PTR)frame_proc));
    SetPropW(frame, prop_monitor, MonitorFromWindow(frame, MONITOR_DEFAULTTONEAREST));
    reorder_title(frame);
}

static HRESULT WINAPI taskbar_QueryInterface(ITaskbarList4 *iface, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_ITaskbarList) || IsEqualIID(riid, &IID_ITaskbarList2) ||
        IsEqualIID(riid, &IID_ITaskbarList3) || IsEqualIID(riid, &IID_ITaskbarList4))
    {
        *ppv = iface;
        ITaskbarList4_AddRef(iface);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI taskbar_AddRef(ITaskbarList4 *iface)
{
    return InterlockedIncrement(&impl(iface)->ref);
}

static ULONG WINAPI taskbar_Release(ITaskbarList4 *iface)
{
    struct taskbar *t = impl(iface);
    ULONG ref = InterlockedDecrement(&t->ref);
    if (!ref)
    {
        ITaskbarList4_Release(t->inner);
        HeapFree(GetProcessHeap(), 0, t);
    }
    return ref;
}

static HRESULT WINAPI taskbar_HrInit(ITaskbarList4 *iface)
{
    return ITaskbarList4_HrInit(impl(iface)->inner);
}

static HRESULT WINAPI taskbar_AddTab(ITaskbarList4 *iface, HWND hwnd)
{
    return ITaskbarList4_AddTab(impl(iface)->inner, hwnd);
}

static HRESULT WINAPI taskbar_DeleteTab(ITaskbarList4 *iface, HWND hwnd)
{
    return ITaskbarList4_DeleteTab(impl(iface)->inner, hwnd);
}

static HRESULT WINAPI taskbar_ActivateTab(ITaskbarList4 *iface, HWND hwnd)
{
    return ITaskbarList4_ActivateTab(impl(iface)->inner, hwnd);
}

static HRESULT WINAPI taskbar_SetActiveAlt(ITaskbarList4 *iface, HWND hwnd)
{
    return ITaskbarList4_SetActiveAlt(impl(iface)->inner, hwnd);
}

static HRESULT WINAPI taskbar_MarkFullscreenWindow(ITaskbarList4 *iface, HWND hwnd, BOOL fullscreen)
{
    return ITaskbarList4_MarkFullscreenWindow(impl(iface)->inner, hwnd, fullscreen);
}

static HRESULT WINAPI taskbar_SetProgressValue(ITaskbarList4 *iface, HWND hwnd, ULONGLONG done, ULONGLONG total)
{
    return ITaskbarList4_SetProgressValue(impl(iface)->inner, hwnd, done, total);
}

static HRESULT WINAPI taskbar_SetProgressState(ITaskbarList4 *iface, HWND hwnd, TBPFLAG flags)
{
    return ITaskbarList4_SetProgressState(impl(iface)->inner, hwnd, flags);
}

static HRESULT WINAPI taskbar_RegisterTab(ITaskbarList4 *iface, HWND tab, HWND frame)
{
    if (!IsWindow(tab) || !IsWindow(frame)) return E_INVALIDARG;
    if (GetWindowThreadProcessId(frame, NULL) == GetCurrentThreadId()) subclass_frame(frame);
    SetPropW(tab, prop_frame, frame);
    if (!GetPropW(tab, prop_proc))
        SetPropW(tab, prop_proc, (HANDLE)SetWindowLongPtrW(tab, GWLP_WNDPROC, (LONG_PTR)tab_proc));
    if (!wine_taskbar)
    {
        wine_taskbar = impl(iface)->inner;
        ITaskbarList4_AddRef(wine_taskbar);
    }
    if (!GetPropW(tab, prop_preview))
        SetPropW(tab, prop_preview, HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct preview)));
    /* the code that answers the thumbnail request is in the module of the proxy's class (SOLIDWORKS: sldwin7helperu.dll) */
    if (!hook_thumbnails((HMODULE)GetClassLongPtrW(tab, GCLP_HMODULE)) &&
        !hook_thumbnails(GetModuleHandleW(L"sldwin7helperu.dll")))
        note("no thumbnail import found", 0, 0);
    /* A proxy is a hidden window; never minimize one the program shows itself. Wine leaves a minimized
       window's taskbar state alone, so mark it first: AddTab needs the (still unmapped) X11 window that
       SetWindowPos creates, and reaches it as a message sent back to this thread through explorer.exe. */
    if (!IsWindowVisible(tab))
    {
        MSG msg;
        SetWindowPos(tab, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        ITaskbarList4_AddTab(impl(iface)->inner, tab);
        PeekMessageW(&msg, 0, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        if (GetPropW(frame, prop_active) != tab) start_preview(tab);
    }
    else ITaskbarList4_AddTab(impl(iface)->inner, tab);
    return S_OK;
}

static HRESULT WINAPI taskbar_UnregisterTab(ITaskbarList4 *iface, HWND tab)
{
    HWND frame;

    if (!IsWindow(tab)) return E_INVALIDARG;
    if (!(frame = RemovePropW(tab, prop_frame))) return S_OK;
    if (GetPropW(frame, prop_active) == tab) RemovePropW(frame, prop_active);
    stop_preview(tab);
    if (IsIconic(tab)) ShowWindow(tab, SW_HIDE);
    return S_OK;
}

static HRESULT WINAPI taskbar_SetTabOrder(ITaskbarList4 *iface, HWND tab, HWND before)
{
    return ITaskbarList4_SetTabOrder(impl(iface)->inner, tab, before);
}

static HRESULT WINAPI taskbar_SetTabActive(ITaskbarList4 *iface, HWND tab, HWND frame, DWORD reserved)
{
    if (tab && GetPropW(tab, prop_frame) == frame) set_active(frame, tab);
    return ITaskbarList4_SetTabActive(impl(iface)->inner, tab, frame, reserved);
}

static HRESULT WINAPI taskbar_ThumbBarAddButtons(ITaskbarList4 *iface, HWND hwnd, UINT count, LPTHUMBBUTTON buttons)
{
    return ITaskbarList4_ThumbBarAddButtons(impl(iface)->inner, hwnd, count, buttons);
}

static HRESULT WINAPI taskbar_ThumbBarUpdateButtons(ITaskbarList4 *iface, HWND hwnd, UINT count, LPTHUMBBUTTON buttons)
{
    return ITaskbarList4_ThumbBarUpdateButtons(impl(iface)->inner, hwnd, count, buttons);
}

static HRESULT WINAPI taskbar_ThumbBarSetImageList(ITaskbarList4 *iface, HWND hwnd, HIMAGELIST himl)
{
    return ITaskbarList4_ThumbBarSetImageList(impl(iface)->inner, hwnd, himl);
}

static HRESULT WINAPI taskbar_SetOverlayIcon(ITaskbarList4 *iface, HWND hwnd, HICON icon, LPCWSTR text)
{
    return ITaskbarList4_SetOverlayIcon(impl(iface)->inner, hwnd, icon, text);
}

static HRESULT WINAPI taskbar_SetThumbnailTooltip(ITaskbarList4 *iface, HWND hwnd, LPCWSTR tip)
{
    return ITaskbarList4_SetThumbnailTooltip(impl(iface)->inner, hwnd, tip);
}

static HRESULT WINAPI taskbar_SetThumbnailClip(ITaskbarList4 *iface, HWND hwnd, RECT *clip)
{
    return ITaskbarList4_SetThumbnailClip(impl(iface)->inner, hwnd, clip);
}

static HRESULT WINAPI taskbar_SetTabProperties(ITaskbarList4 *iface, HWND tab, STPFLAG flags)
{
    return ITaskbarList4_SetTabProperties(impl(iface)->inner, tab, flags);
}

static const ITaskbarList4Vtbl taskbar_vtbl =
{
    taskbar_QueryInterface, taskbar_AddRef, taskbar_Release, taskbar_HrInit, taskbar_AddTab, taskbar_DeleteTab,
    taskbar_ActivateTab, taskbar_SetActiveAlt, taskbar_MarkFullscreenWindow, taskbar_SetProgressValue,
    taskbar_SetProgressState, taskbar_RegisterTab, taskbar_UnregisterTab, taskbar_SetTabOrder, taskbar_SetTabActive,
    taskbar_ThumbBarAddButtons, taskbar_ThumbBarUpdateButtons, taskbar_ThumbBarSetImageList, taskbar_SetOverlayIcon,
    taskbar_SetThumbnailTooltip, taskbar_SetThumbnailClip, taskbar_SetTabProperties
};

static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory))
    {
        *ppv = iface;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef(IClassFactory *iface) { return 2; }
static ULONG WINAPI factory_Release(IClassFactory *iface) { return 1; }


/* ---- Recent documents: open MFC's "recent file n" command ourselves ---- */
#define MRU_FIRST 0xe110   /* ID_FILE_MRU_FILE1 */
#define MRU_LAST  0xe12f   /* ID_FILE_MRU_LAST */
static HHOOK mru_hook_handle;

/* entry n (1-based) of the most recently written HKCU\Software\SolidWorks\<version>\Recent File List */
static BOOL recent_file(UINT n, WCHAR *path, DWORD size)
{
    WCHAR name[256], value[16], best[256] = L"";
    FILETIME newest = {0}, ft;
    HKEY root, key;
    DWORD i, len, bytes;
    BOOL ok = FALSE;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\SolidWorks", 0, KEY_READ, &root)) return FALSE;
    for (i = 0; len = ARRAYSIZE(name), !RegEnumKeyExW(root, i, name, &len, NULL, NULL, NULL, NULL); i++)
    {
        if (len + 18 >= ARRAYSIZE(name)) continue;
        lstrcatW(name, L"\\Recent File List");
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &key)) continue;
        if (!RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &ft) &&
            CompareFileTime(&ft, &newest) > 0)
        {
            newest = ft;
            lstrcpyW(best, name);
        }
        RegCloseKey(key);
    }
    if (best[0] && !RegOpenKeyExW(root, best, 0, KEY_READ, &key))
    {
        wsprintfW(value, L"File%u", n);
        bytes = size * sizeof(WCHAR);
        ok = !RegGetValueW(key, NULL, value, RRF_RT_REG_SZ, NULL, path, &bytes) && path[0];
        RegCloseKey(key);
    }
    RegCloseKey(root);
    return ok;
}

/* the program's main frame: top-level MFC window titled "... SOLIDWORKS ..." */
static BOOL is_main_frame(HWND hwnd)
{
    WCHAR cls[8], title[256];
    return hwnd && !GetParent(hwnd) && !GetWindow(hwnd, GW_OWNER) && GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) &&
           !wcsncmp(cls, L"Afx:", 4) && InternalGetWindowText(hwnd, title, ARRAYSIZE(title)) && wcsstr(title, L"SOLIDWORKS");
}

/* SOLIDWORKS' small floating tool windows (Measure, ...) are MFC mini frames whose layout puts the top
   toolbars at client y = -12 (directly above the selection list, whose position comes from the dialog
   template), so under Wine the toolbar's buttons were cut off at the top. SOLIDWORKS also sizes these
   windows for a tool-window (small) caption, as MFC mini frames normally have, but they have a normal
   one, so the bottom was cut off too (the selection box when collapsed, the last results line when
   expanded). After SOLIDWORKS lays the window out, the controls are moved down and a control that
   reached the bottom is shortened by the same amount; whenever SOLIDWORKS sizes the window, it is made
   taller by the shift plus the caption difference. A resize the user makes is left alone. The extra
   height is taken back before the window closes, so SOLIDWORKS saves and restores its own size and the
   window does not grow on each open. */
static const WCHAR prop_mini[] = L"swtaskbar.mini", prop_mini_dy[] = L"swtaskbar.mini.dy",
                   prop_mini_grown[] = L"swtaskbar.mini.grown", prop_mini_own[] = L"swtaskbar.mini.own",
                   prop_mini_y[] = L"swtaskbar.mini.y", prop_mini_sw[] = L"swtaskbar.mini.sw", prop_tb[] = L"swtaskbar.tb";
/* The last height this code gave the window when resizable (expanded). SOLIDWORKS reads the expanded
   height when the window collapses, asks for it again when it expands, and saves it at exit when the
   window is collapsed; that height already includes the extra and must not be made taller once more.
   Kept in the registry (per window name, such as "Measure") because it outlives the window and the session. */
static const WCHAR mini_key[] = L"Software\\swtaskbar\\MiniFrameHeights";

static void mini_name(HWND hwnd, WCHAR *name, int len)
{
    WCHAR *dash;
    if (!InternalGetWindowText(hwnd, name, len)) name[0] = 0;
    if ((dash = wcsstr(name, L" - "))) *dash = 0;
}

static int mini_total(HWND hwnd)
{
    WCHAR name[128];
    DWORD v = 0, size = sizeof(v);
    mini_name(hwnd, name, ARRAYSIZE(name));
    return name[0] && !RegGetValueW(HKEY_CURRENT_USER, mini_key, name, RRF_RT_REG_DWORD, NULL, &v, &size) ? (int)v : 0;
}

static void set_mini_total(HWND hwnd, int height)
{
    WCHAR name[128];
    DWORD v = height;
    mini_name(hwnd, name, ARRAYSIZE(name));
    if (name[0] && v != (DWORD)mini_total(hwnd)) RegSetKeyValueW(HKEY_CURRENT_USER, mini_key, name, REG_DWORD, &v, sizeof(v));
}

/* how much taller the window's normal caption is than the tool-window caption SOLIDWORKS sized it for */
static int caption_extra(HWND hwnd)
{
    LONG style = GetWindowLongW(hwnd, GWL_STYLE), ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    RECT normal = { 0, 0, 0, 0 }, tool = { 0, 0, 0, 0 };
    if (ex & WS_EX_TOOLWINDOW) return 0;
    AdjustWindowRectEx(&normal, style, FALSE, ex);
    AdjustWindowRectEx(&tool, style, FALSE, ex | WS_EX_TOOLWINDOW);
    return max(0, (int)((normal.bottom - normal.top) - (tool.bottom - tool.top)));
}

/* the controls sit in a dialog (#32770) that fills the frame: look at children of the frame and of
   its direct children, and shift the children of the one container that has controls above its top */
struct shift { HWND root, container; int dy, min_y, bottom; };

static BOOL CALLBACK find_top_child(HWND child, LPARAM lp)
{
    struct shift *sh = (struct shift *)lp;
    HWND parent = GetParent(child);
    RECT r;
    POINT pt;
    if ((parent != sh->root && GetParent(parent) != sh->root) || !IsWindowVisible(child) || !GetWindowRect(child, &r)) return TRUE;
    pt.x = r.left, pt.y = r.top;
    ScreenToClient(parent, &pt);
    if (pt.y < sh->min_y) sh->min_y = pt.y, sh->container = parent;
    return TRUE;
}

/* moves a child down, unless it is still where this code put it last time (SOLIDWORKS did not place it
   again); a visible child that reached the bottom of a resizable window is shortened instead of pushed out */
static BOOL CALLBACK move_child(HWND child, LPARAM lp)
{
    struct shift *sh = (struct shift *)lp;
    RECT r;
    POINT pt;
    int h, cut = 0;
    if (GetParent(child) != sh->container || !GetWindowRect(child, &r)) return TRUE;
    pt.x = r.left, pt.y = r.top;
    ScreenToClient(sh->container, &pt);
    if ((INT_PTR)GetPropW(child, prop_mini_y) == pt.y + 0x8000) return TRUE;
    h = r.bottom - r.top;
    if (sh->bottom && IsWindowVisible(child) && pt.y + h <= sh->bottom && pt.y + h + sh->dy > sh->bottom)
        cut = min(pt.y + h + sh->dy - sh->bottom, h);
    SetWindowPos(child, NULL, pt.x, pt.y + sh->dy, r.right - r.left, h - cut, SWP_NOZORDER | SWP_NOACTIVATE | (cut ? 0 : SWP_NOSIZE));
    SetPropW(child, prop_mini_y, (HANDLE)(INT_PTR)(pt.y + sh->dy + 0x8000));
    return TRUE;
}

/* resizes the frame by delta without the WM_WINDOWPOSCHANGING adjustment below */
static void mini_resize(HWND hwnd, int delta)
{
    RECT r;
    if (!delta || !GetWindowRect(hwnd, &r)) return;
    SetPropW(hwnd, prop_mini_own, (HANDLE)1);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top + delta, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RemovePropW(hwnd, prop_mini_own);
    if (delta > 0 && (GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME) && GetWindowRect(hwnd, &r)) set_mini_total(hwnd, r.bottom - r.top);
}

static LRESULT CALLBACK mini_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC proc = GetPropW(hwnd, prop_mini);
    int grown = (int)(INT_PTR)GetPropW(hwnd, prop_mini_grown), need;
    BOOL fixed = !(GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME), first = !GetPropW(hwnd, prop_mini_dy);
    struct shift sh = { hwnd, NULL, 0, 0, 0 };
    WINDOWPOS *pos;
    LRESULT ret;
    RECT r;

    switch (msg)
    {
    case WM_STYLECHANGED:   /* SOLIDWORKS collapsing or expanding the window: it sizes it next */
        if (wp == GWL_STYLE) SetPropW(hwnd, prop_mini_sw, (HANDLE)1);
        break;
    case WM_WINDOWPOSCHANGING:   /* the window being resized */
        pos = (WINDOWPOS *)lp;
        if (pos->flags & SWP_NOSIZE || GetPropW(hwnd, prop_mini_own) || !GetWindowRect(hwnd, &r) || pos->cy == r.bottom - r.top) break;
        /* the user can only resize a resizable window, and SOLIDWORKS changes the style before it sizes one */
        need = (int)(INT_PTR)GetPropW(hwnd, prop_mini_dy) + caption_extra(hwnd);
        if (!(fixed || RemovePropW(hwnd, prop_mini_sw))) grown = 0;
        else if (!fixed && pos->cy == mini_total(hwnd)) grown = need;   /* already includes it */
        else
        {
            grown = need;
            pos->cy += grown;
            if (!fixed) set_mini_total(hwnd, pos->cy);
        }
        SetPropW(hwnd, prop_mini_grown, (HANDLE)(INT_PTR)grown);
        break;
    case WM_SIZE:
        ret = CallWindowProcW(proc, hwnd, msg, wp, lp);   /* SOLIDWORKS lays the children out */
        EnumChildWindows(hwnd, find_top_child, (LPARAM)&sh);
        if (sh.min_y >= 0) return ret;
        sh.dy = -sh.min_y;
        if (GetClientRect(sh.container, &r)) sh.bottom = r.bottom;
        EnumChildWindows(hwnd, move_child, (LPARAM)&sh);
        SetPropW(hwnd, prop_mini_dy, (HANDLE)(INT_PTR)sh.dy);
        need = sh.dy + caption_extra(hwnd);
        if (grown < need && (fixed || first))   /* first layout (or SOLIDWORKS sized it before the shift was known) */
        {
            SetPropW(hwnd, prop_mini_grown, (HANDLE)(INT_PTR)need);
            mini_resize(hwnd, need - grown);
        }
        return ret;
    case WM_SHOWWINDOW:
        if (wp) break;
        /* fall through */
    case WM_CLOSE:
    case WM_DESTROY:   /* SOLIDWORKS saves the window's size: give it back its own */
        if (!grown) break;
        RemovePropW(hwnd, prop_mini_grown);
        mini_resize(hwnd, -grown);
        break;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)proc);
        RemovePropW(hwnd, prop_mini);
        RemovePropW(hwnd, prop_mini_dy);
        RemovePropW(hwnd, prop_mini_grown);
        RemovePropW(hwnd, prop_mini_sw);
        break;
    }
    return CallWindowProcW(proc, hwnd, msg, wp, lp);
}

/* The top-right toolbar of Measure (pin, collapse/expand) never drew under Wine, so the arrow that
   expands the window could not be seen: when the toolbar asks its parent before painting
   (NM_CUSTOMDRAW, CDDS_PREPAINT), SOLIDWORKS leaves the toolbar's DC clipped to nothing. That clip is
   removed again, so the toolbar draws its buttons. */
static LRESULT CALLBACK container_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC proc = GetPropW(hwnd, prop_tb);
    NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)lp;
    WCHAR cls[32];
    LRESULT ret;
    RECT r;

    switch (msg)
    {
    case WM_NOTIFY:
        if (cd->hdr.code != NM_CUSTOMDRAW || cd->dwDrawStage != CDDS_PREPAINT) break;
        ret = CallWindowProcW(proc, hwnd, msg, wp, lp);
        if (GetClipBox(cd->hdc, &r) == NULLREGION && GetClassNameW(cd->hdr.hwndFrom, cls, ARRAYSIZE(cls)) &&
            !wcscmp(cls, L"ToolbarWindow32"))
            SelectClipRgn(cd->hdc, NULL);
        return ret;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)proc);
        RemovePropW(hwnd, prop_tb);
        break;
    }
    return CallWindowProcW(proc, hwnd, msg, wp, lp);
}

static BOOL CALLBACK subclass_container(HWND child, LPARAM lp)
{
    WCHAR cls[32];
    HWND parent = GetParent(child);
    if (parent && parent != (HWND)lp && !GetPropW(parent, prop_tb) && GetClassNameW(child, cls, ARRAYSIZE(cls)) &&
        !wcscmp(cls, L"ToolbarWindow32"))
    {
        SetPropW(parent, prop_tb, (HANDLE)SetWindowLongPtrW(parent, GWLP_WNDPROC, (LONG_PTR)container_proc));
        RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    return TRUE;
}

/* an MFC mini frame of the program: owned by the main frame, with a caption */
static BOOL is_mini_frame(HWND hwnd, HWND main)
{
    WCHAR cls[8];
    LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    return hwnd && hwnd != main && !GetParent(hwnd) && GetWindow(hwnd, GW_OWNER) == main &&
           (style & WS_CAPTION) == WS_CAPTION && GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) && !wcsncmp(cls, L"Afx:", 4);
}

static void subclass_mini_frame(HWND hwnd)
{
    RECT r;
    if (GetPropW(hwnd, prop_mini)) return;
    SetPropW(hwnd, prop_mini, (HANDLE)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)mini_proc));
    EnumChildWindows(hwnd, subclass_container, (LPARAM)hwnd);
    /* lay it out once more now, through the subclass */
    if (GetClientRect(hwnd, &r)) SendMessageW(hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
}

static LRESULT CALLBACK mru_hook(int code, WPARAM removed, LPARAM lp)
{
    static HWND frame;
    MSG *msg = (MSG *)lp;
    WCHAR path[2 * MAX_PATH];
    HWND root;
    UINT id;

    /* the display fitting needs the frame subclassed before any document is open */
    if (code == HC_ACTION && (!frame || !IsWindow(frame)) && msg->hwnd &&
        is_main_frame(root = GetAncestor(msg->hwnd, GA_ROOT)))
        subclass_frame(frame = root);
    if (code == HC_ACTION && frame && msg->hwnd && (root = GetAncestor(msg->hwnd, GA_ROOT)) != frame &&
        is_mini_frame(root, frame) && !GetPropW(root, prop_mini))   /* in this order: GetProp asks the wineserver */
        subclass_mini_frame(root);

    if (code == HC_ACTION && removed == PM_REMOVE && msg->message == WM_COMMAND && !msg->lParam &&
        !HIWORD(msg->wParam) && (id = LOWORD(msg->wParam)) >= MRU_FIRST && id <= MRU_LAST &&
        msg->hwnd && !GetParent(msg->hwnd) && recent_file(id - MRU_FIRST + 1, path, ARRAYSIZE(path)) &&
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES &&
        (INT_PTR)ShellExecuteW(msg->hwnd, NULL, path, NULL, NULL, SW_SHOWNORMAL) > 32)
        msg->message = WM_NULL;   /* opened: SOLIDWORKS must not see the command too */
    return CallNextHookEx(NULL, code, removed, lp);
}

static void install_mru_hook(void)
{
    if (!mru_hook_handle) mru_hook_handle = SetWindowsHookExW(WH_GETMESSAGE, mru_hook, NULL, GetCurrentThreadId());
}

static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **ppv)
{
    HRESULT (WINAPI *get_class)(REFCLSID, REFIID, void **);
    IClassFactory *cf;
    struct taskbar *t;
    HMODULE wine;
    HRESULT hr;

    *ppv = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    install_mru_hook();   /* SOLIDWORKS creates the taskbar object on its GUI thread */
    hook_thumbnails(GetModuleHandleW(L"sldwin7helperu.dll"));   /* before its first picture; RegisterTab tries again */
    watch_panel();        /* a stuck browser panel must not freeze SOLIDWORKS */
    guard_install();      /* a fault ends the command, not SOLIDWORKS (swguard.c); SW_GUARD=0 leaves it out */
    {
        static LONG once;
        char fast[4];
        if (!InterlockedExchange(&once, 1) && (GetEnvironmentVariableA("SWFAST", fast, sizeof(fast)) != 1 || fast[0] != '0'))
            regcache_install();   /* pictures load faster (swregcache.c); SW_FAST=0 leaves it out */
    }
    if (!(wine = LoadLibraryW(L"explorerframe.dll")) ||
        !(get_class = (void *)GetProcAddress(wine, "DllGetClassObject"))) return CLASS_E_CLASSNOTAVAILABLE;
    if (FAILED(hr = get_class(&CLSID_TaskbarList, &IID_IClassFactory, (void **)&cf))) return hr;
    if (!(t = HeapAlloc(GetProcessHeap(), 0, sizeof(*t))))
    {
        IClassFactory_Release(cf);
        return E_OUTOFMEMORY;
    }
    hr = IClassFactory_CreateInstance(cf, NULL, &IID_ITaskbarList4, (void **)&t->inner);
    IClassFactory_Release(cf);
    if (FAILED(hr))
    {
        HeapFree(GetProcessHeap(), 0, t);
        return hr;
    }
    t->ITaskbarList4_iface.lpVtbl = (ITaskbarList4Vtbl *)&taskbar_vtbl;
    t->ref = 1;
    hr = ITaskbarList4_QueryInterface(&t->ITaskbarList4_iface, riid, ppv);
    ITaskbarList4_Release(&t->ITaskbarList4_iface);
    return hr;
}

static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock) { return S_OK; }

static const IClassFactoryVtbl factory_vtbl =
{
    factory_QueryInterface, factory_AddRef, factory_Release, factory_CreateInstance, factory_LockServer
};
static IClassFactory factory = { (IClassFactoryVtbl *)&factory_vtbl };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **ppv)
{
    *ppv = NULL;
    if (!IsEqualCLSID(clsid, &CLSID_TaskbarList)) return CLASS_E_CLASSNOTAVAILABLE;
    return IClassFactory_QueryInterface(&factory, riid, ppv);
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;   /* subclassed proxy windows point into this DLL */
}

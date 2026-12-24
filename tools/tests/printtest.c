/* printtest: the PrintWindow that swtaskbar.dll gives SOLIDWORKS' taskbar pictures must not wait for a window
   of a stuck thread (a browser panel in the task pane froze SOLIDWORKS that way), and must draw what Wine's
   draws. This program stands in for sldwin7helperu.dll: it imports DwmSetIconicThumbnail and PrintWindow.
   Run in a scratch prefix, with a display: printtest.exe path\to\swtaskbar.dll   ("none": Wine's own, which hangs)
   Build: x86_64-w64-mingw32-gcc -O2 -s -o printtest.exe printtest.c -lole32 -luuid -luser32 -lgdi32 -ldwmapi */
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define W 400
#define H 300
static HWND frame, own, panel;
static HANDLE stuck, let_go;
static COLORREF own_color = RGB(200, 30, 30);
static int fails;

static void check(const char *what, BOOL ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); fflush(stdout); fails += !ok; }

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_APP) { SetEvent(stuck); WaitForSingleObject(let_go, INFINITE); return 0; }
    if (m == WM_PAINT)
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HBRUSH b = CreateSolidBrush(h == own ? own_color : h == panel ? RGB(20, 160, 60) : RGB(20, 60, 160));
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI panel_thread(void *ready)
{
    MSG msg;
    panel = CreateWindowW(L"printtest", L"", WS_CHILD | WS_VISIBLE, 200, 20, 100, 200, frame, 0, 0, 0);
    UpdateWindow(panel);
    SetEvent(ready);
    while (GetMessageW(&msg, 0, 0, 0)) DispatchMessageW(&msg);
    return 0;
}

static DWORD WINAPI watchdog(void *arg)
{
    Sleep(20000);
    puts("FAIL hangs: PrintWindow waits for the stuck thread");
    fflush(stdout);
    ExitProcess(9);
}

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;
    while ((int)(end - GetTickCount()) > 0)
    {
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(5);
    }
}

struct shot { HDC dc; DWORD *bits; BOOL ok; };
static struct shot shoot(BOOL (WINAPI *print)(HWND, HDC, UINT), HWND h, UINT flags)
{
    struct shot s;
    BITMAPINFO bi = {{ sizeof(bi.bmiHeader), W, -H, 1, 32, BI_RGB }};
    HBITMAP bm = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&s.bits, 0, 0);
    s.dc = CreateCompatibleDC(0);
    SelectObject(s.dc, bm);
    s.ok = print(h, s.dc, flags);
    GdiFlush();
    return s;
}
static BOOL same(struct shot a, struct shot b)
{
    for (int i = 0; i < W * H; i++) if ((a.bits[i] ^ b.bits[i]) & 0xffffff) return FALSE;
    return TRUE;
}

int main(int argc, char **argv)
{
    WNDCLASSW wc = {0};
    HANDLE ready = CreateEventW(0, TRUE, FALSE, 0);
    BOOL (WINAPI *wines)(HWND, HDC, UINT) = (void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "PrintWindow");
    BOOL (WINAPI *volatile mine)(HWND, HDC, UINT);
    struct shot a, b;
    LARGE_INTEGER t0, t1, f;
    BOOL hooked = argc > 1 && strcmp(argv[1], "none");

    stuck = CreateEventW(0, TRUE, FALSE, 0);
    let_go = CreateEventW(0, TRUE, FALSE, 0);
    wc.lpfnWndProc = proc; wc.lpszClassName = L"printtest"; wc.hInstance = GetModuleHandleW(0);
    RegisterClassW(&wc);
    frame = CreateWindowW(L"printtest", L"frame", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, W, H, 0, 0, wc.hInstance, 0);
    own = CreateWindowW(L"printtest", L"", WS_CHILD | WS_VISIBLE, 10, 20, 150, 200, frame, 0, wc.hInstance, 0);
    CloseHandle(CreateThread(0, 0, panel_thread, ready, 0, 0));
    while (MsgWaitForMultipleObjects(1, &ready, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) pump(10);
    pump(500);
    CoInitialize(0);
    if (hooked)
    {
        HRESULT (WINAPI *get)(REFCLSID, REFIID, void **) = (void *)GetProcAddress(LoadLibraryA(argv[1]), "DllGetClassObject");
        IClassFactory *cf;
        ITaskbarList3 *tb;
        HWND proxy = CreateWindowExW(WS_EX_TOOLWINDOW, L"printtest", L"Doc1", WS_POPUP | WS_CAPTION, 0, 0, 0, 0, 0, 0, wc.hInstance, 0);
        if (!get || get(&CLSID_TaskbarList, &IID_IClassFactory, (void **)&cf) ||
            IClassFactory_CreateInstance(cf, 0, &IID_ITaskbarList3, (void **)&tb)) { puts("FAIL no taskbar object"); return 1; }
        ITaskbarList3_HrInit(tb);
        ITaskbarList3_RegisterTab(tb, proxy, frame);
        ITaskbarList3_SetTabActive(tb, proxy, frame, 0);
        if (argc > 99) DwmSetIconicThumbnail(frame, 0, 0);     /* the import the DLL looks for */
    }
    mine = PrintWindow;
    check("the import is replaced", !hooked || mine != wines);

    shoot(wines, frame, 0);
    pump(500);      /* the title bar settles */
    for (UINT flags = 0; flags < 4; flags++)
    {
        char what[64];
        a = shoot(wines, frame, flags);
        b = shoot(mine, frame, flags);
        sprintf(what, "same picture as Wine's, flags %u", flags);
        check(what, a.ok && b.ok && same(a, b) && b.bits[100 * W + 100]);
    }
    a = shoot(wines, own, 0); b = shoot(mine, own, 0);
    check("same picture of a child window", a.ok && b.ok && same(a, b));
    own_color = RGB(240, 200, 0);
    InvalidateRect(own, 0, FALSE);
    b = shoot(mine, frame, PW_CLIENTONLY);
    check("what was still to paint is in the picture", (b.bits[100 * W + 100] & 0xffffff) == 0xf0c800);
    check("a window that is gone fails", !mine((HWND)0x7ffe, b.dc, 0));

    CloseHandle(CreateThread(0, 0, watchdog, 0, 0, 0));
    PostMessageW(panel, WM_APP, 0, 0);
    WaitForSingleObject(stuck, INFINITE);
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    a = shoot(mine, frame, PW_CLIENTONLY);
    QueryPerformanceCounter(&t1);
    check("panel's thread stuck: comes back", a.ok);
    check("... with the panel as it last looked", same(a, b));
    b = shoot(mine, panel, 0);
    check("... also when asked for the panel itself", b.ok);
    printf("     took %.2f ms\n", (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
    ShowWindow(frame, SW_HIDE);
    check("... and when the window is hidden", shoot(mine, frame, 0).ok);
    SetEvent(let_go);
    printf("%d failures\n", fails);
    fflush(stdout);
    ExitProcess(fails != 0);
}

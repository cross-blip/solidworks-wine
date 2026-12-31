/* paneltest: SOLIDWORKS sizes its built-in browser's window, which belongs to another thread, and must not wait
   for ever when that thread is stuck. swtaskbar.dll replaces SetWindowPos in SWCEFComWrapper.dll for that.
   One source, two files: SWCEFComWrapper.dll (a stand-in that only calls SetWindowPos) and the test program.
   Run in a scratch prefix, with a display, both files in one folder:
     paneltest.exe path\to\swtaskbar.dll          the DLL is loaded before the wrapper
     paneltest.exe path\to\swtaskbar.dll late     ... after it
     paneltest.exe none                           Wine's own SetWindowPos, which hangs (exit code 9)
   Build: x86_64-w64-mingw32-gcc -O2 -s -DDLL -shared -o SWCEFComWrapper.dll paneltest.c -luser32
          x86_64-w64-mingw32-gcc -O2 -s -o paneltest.exe paneltest.c -lole32 -luuid -luser32 */
#define COBJMACROS
#include <windows.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>

#ifdef DLL
__declspec(dllexport) BOOL place(HWND h, int x, int y, int w, int ht) { return SetWindowPos(h, 0, x, y, w, ht, SWP_NOZORDER); }
#else
static HWND frame, panel;
static HANDLE stuck, let_go;
static int fails, asked;
static BOOL slow, calls_back;

static void check(const char *what, BOOL ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); fflush(stdout); fails += !ok; }

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_APP) { SetEvent(stuck); WaitForSingleObject(let_go, INFINITE); return 0; }
    if (m == WM_APP + 1) { asked++; return 0; }
    if (m == WM_SIZE && h == panel)
    {
        if (slow) Sleep(300);
        if (calls_back) SendMessageW(frame, WM_APP + 1, 0, 0);      /* the main thread has to answer while it waits */
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI panel_thread(void *ready)
{
    MSG msg;
    panel = CreateWindowW(L"paneltest", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, frame, 0, 0, 0);
    SetEvent(ready);
    while (GetMessageW(&msg, 0, 0, 0)) DispatchMessageW(&msg);
    return 0;
}

static DWORD WINAPI watchdog(void *arg)
{
    Sleep(20000);
    puts("FAIL hangs: SetWindowPos waits for the stuck thread");
    fflush(stdout);
    ExitProcess(9);
}

static BOOL is_at(int x, int y, int w, int h)
{
    RECT r;
    GetWindowRect(panel, &r);
    MapWindowPoints(0, frame, (POINT *)&r, 2);
    return r.left == x && r.top == y && r.right == x + w && r.bottom == y + h;
}

/* the panel may ask the main thread something before it is done, as in SOLIDWORKS */
static void pump(DWORD ms)
{
    DWORD start = GetTickCount();
    MSG msg;
    while (GetTickCount() - start < ms)
    {
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(2);
    }
}

int main(int argc, char **argv)
{
    WNDCLASSW wc = {0};
    HANDLE ready = CreateEventW(0, TRUE, FALSE, 0);
    BOOL (*place)(HWND, int, int, int, int) = 0;
    BOOL hook = argc > 1 && strcmp(argv[1], "none"), late = argc > 2;
    DWORD t;
    int i, ok;

    stuck = CreateEventW(0, TRUE, FALSE, 0);
    let_go = CreateEventW(0, TRUE, FALSE, 0);
    wc.lpfnWndProc = proc; wc.lpszClassName = L"paneltest"; wc.hInstance = GetModuleHandleW(0);
    RegisterClassW(&wc);
    frame = CreateWindowW(L"paneltest", L"frame", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 600, 400, 0, 0, wc.hInstance, 0);
    CoInitialize(0);
    if (late) place = (void *)GetProcAddress(LoadLibraryA("SWCEFComWrapper.dll"), "place");
    if (hook)
    {
        HRESULT (WINAPI *get)(REFCLSID, REFIID, void **) = (void *)GetProcAddress(LoadLibraryA(argv[1]), "DllGetClassObject");
        IClassFactory *cf;
        ITaskbarList3 *tb;
        if (!get || get(&CLSID_TaskbarList, &IID_IClassFactory, (void **)&cf) ||
            IClassFactory_CreateInstance(cf, 0, &IID_ITaskbarList3, (void **)&tb)) { puts("FAIL no taskbar object"); return 1; }
    }
    if (!late) place = (void *)GetProcAddress(LoadLibraryA("SWCEFComWrapper.dll"), "place");
    if (!place) { puts("FAIL no SWCEFComWrapper.dll beside the test"); return 1; }
    CloseHandle(CreateThread(0, 0, panel_thread, ready, 0, 0));
    while (MsgWaitForMultipleObjects(1, &ready, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0)
    {
        MSG msg;
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }

    check("position is set when the call returns", place(panel, 10, 20, 200, 150) && is_at(10, 20, 200, 150));
    slow = calls_back = TRUE;
    check("... also when the panel is slow and asks the main thread something", place(panel, 11, 21, 210, 160) && is_at(11, 21, 210, 160) && asked);
    slow = FALSE;
    for (i = ok = 0; i < 500; i++) { int n = asked; ok += place(panel, i % 7, 5, 200 + i, 100) && is_at(i % 7, 5, 200 + i, 100) && asked > n; }
    check("500 times: size set and the panel done with it when the call returns", ok == 500);
    calls_back = FALSE;
    check("a window of this thread is placed as before", place(frame, 60, 60, 620, 420));
    check("a window that is gone fails", !place((HWND)0x7ffe, 0, 0, 10, 10));

    CloseHandle(CreateThread(0, 0, watchdog, 0, 0, 0));
    PostMessageW(panel, WM_APP, 0, 0);
    WaitForSingleObject(stuck, INFINITE);
    t = GetTickCount();
    place(panel, 12, 22, 220, 170);
    t = GetTickCount() - t;
    printf("     first call took %lu ms\n", t);
    check("panel's thread stuck: comes back", t < 4000);
    t = GetTickCount();
    for (i = 0; i < 20; i++) place(panel, 13, 23, 230 + i, 180);
    t = GetTickCount() - t;
    printf("     20 more took %lu ms\n", t);
    check("... and the next calls are quick", t < 2000);
    SetEvent(let_go);
    place(panel, 14, 24, 240, 190);
    for (i = 0; i < 100 && !is_at(14, 24, 240, 190); i++) pump(10);
    check("panel answers again: the last position is set", is_at(14, 24, 240, 190));
    pump(500);        /* the call that was stuck ends */
    slow = TRUE;
    t = GetTickCount();
    check("... and calls wait for it again", place(panel, 15, 25, 250, 200) && is_at(15, 25, 250, 200) && GetTickCount() - t >= 250);
    printf("%d failures\n", fails);
    fflush(stdout);
    ExitProcess(fails != 0);
}
#endif

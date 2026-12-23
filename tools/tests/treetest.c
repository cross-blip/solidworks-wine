/* treetest: checks tools/swfast.c. Walks a window tree like SOLIDWORKS' idle processing, times it, and
 * compares every answer of GetWindow with EnumChildWindows (which always asks the wineserver) while
 * windows are created, destroyed, re-ordered and re-parented by this thread, another thread and
 * another process. Prints the time of one walk and "ok", or the first difference (exit 1).
 *   treetest.exe [rounds]
 * Build: x86_64-w64-mingw32-gcc -O2 treetest.c -o treetest.exe -luser32 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX 4096
static HWND got[MAX], want[MAX], win[MAX];
static int ngot, nwant, nwin, fails;
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) { return m == WM_USER ? 1 : DefWindowProcW(w, m, a, b); }

static void walk(HWND p)            /* MFC's CWnd::SendMessageToDescendants */
{
    for (HWND c = GetTopWindow(p); c && ngot < MAX; c = GetWindow(c, GW_HWNDNEXT)) { got[ngot++] = c; walk(c); }
}
static BOOL CALLBACK add(HWND w, LPARAM l) { (void)l; if (nwant < MAX) want[nwant++] = w; return TRUE; }
static int check(HWND root, const char *what)
{
    ngot = nwant = 0; walk(root); EnumChildWindows(root, add, 0);
    if (ngot != nwant || memcmp(got, want, ngot * sizeof(*got))) { printf("FAIL %s: walk saw %d windows, server has %d\n", what, ngot, nwant); fails++; return 0; }
    for (int i = rand() % 40; i < ngot; i += 40) {
        HWND w = got[i], p = GetAncestor(w, GA_PARENT), n = GetWindow(w, GW_HWNDNEXT), b = GetWindow(w, GW_HWNDPREV), f = w, l = w, x;
        while ((x = GetWindow(f, GW_HWNDPREV))) f = x;
        while ((x = GetWindow(l, GW_HWNDNEXT))) l = x;
        if ((n && GetWindow(n, GW_HWNDPREV) != w) || (b && GetWindow(b, GW_HWNDNEXT) != w) || GetWindow(w, GW_HWNDFIRST) != f ||
            GetWindow(w, GW_HWNDLAST) != l || GetTopWindow(p) != f) { printf("FAIL %s: neighbours of %p\n", what, w); fails++; return 0; }
    }
    return 1;
}
static HWND make(HWND p, int show) { HWND w = CreateWindowExW(0, L"treetest", L"", WS_CHILD | (show ? WS_VISIBLE : 0), 0, 0, 20, 20, p, 0, 0, 0); if (w && nwin < MAX) win[nwin++] = w; return w; }
static HWND any(void) { for (int i = 0; i < 50; i++) { HWND w = win[rand() % nwin]; if (IsWindow(w)) return w; } return 0; }
static void mutate(HWND root, HWND *frames, int nf)
{
    HWND w = any(), v = any();
    switch (rand() % 8) {
    case 0: make(frames[rand() % nf], rand() & 1); break;
    case 1: if (w && GetWindow(w, GW_CHILD) == 0) DestroyWindow(w); break;
    case 2: if (w) SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); break;
    case 3: if (w) SetWindowPos(w, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); break;
    case 4: if (w && v && GetParent(w) == GetParent(v) && w != v) SetWindowPos(w, v, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); break;
    case 5: if (w && !GetWindow(w, GW_CHILD)) SetParent(w, frames[rand() % nf]); break;
    case 6: if (w) ShowWindow(w, rand() & 1 ? SW_HIDE : SW_SHOWNA); break;
    case 7: if (w) SetWindowPos(w, 0, rand() % 9, 0, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE); break;
    }
    (void)root;
}
static volatile LONG stop; static HWND g_root;
static DWORD WINAPI reader(void *a) { (void)a; while (!stop) { int n = 0; for (HWND c = GetTopWindow(g_root); c && n < MAX; c = GetWindow(c, GW_HWNDNEXT)) n++; } return 0; }
static DWORD WINAPI other_thread(void *a) { HWND *f = a, w[20]; MSG m; for (int r = 0; r < 60; r++) { for (int i = 0; i < 20; i++) w[i] = CreateWindowExW(0, L"treetest", L"", WS_CHILD | WS_VISIBLE | WS_EX_NOPARENTNOTIFY, 0, 0, 5, 5, f[i % 4], 0, 0, 0);
    while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); for (int i = 0; i < 20; i++) DestroyWindow(w[i]); } return 0; }
/* the other process: puts windows into this one's tree, tells it by event or by message */
static int guest(HWND p, HWND root) {
    HANDLE a = OpenEventW(EVENT_ALL_ACCESS, 0, L"treetest-a"), b = OpenEventW(EVENT_ALL_ACCESS, 0, L"treetest-b"); MSG m; HWND w[6];
    for (int i = 0; i < 6; i++)
        w[i] = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"treetest", L"", WS_CHILD | WS_VISIBLE, 0, 0, 9, 9, p, 0, 0, 0);
    for (int r = 0; r < 20; r++) {
        while (MsgWaitForMultipleObjects(1, &a, 0, 10000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
            while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        SetWindowPos(w[rand() % 6], r & 1 ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); if (r == 10) { DestroyWindow(w[5]); w[5] = w[4]; }
        if (r & 2) PostMessageW(root, WM_USER, r, 0); else SetEvent(b); }
    Sleep(20000);           /* its windows must not vanish during the last check; it is terminated */
    return 0;
}
int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 2000; WNDCLASSW wc = { 0 }; HWND root, frames[30]; int nf = 0; MSG m; LARGE_INTEGER f, t0, t1;
    wc.lpfnWndProc = proc; wc.lpszClassName = L"treetest"; RegisterClassW(&wc);
    if (argc == 4 && !strcmp(argv[1], "guest")) return guest((HWND)(INT_PTR)strtoll(argv[2], 0, 0), (HWND)(INT_PTR)strtoll(argv[3], 0, 0));
    g_root = root = CreateWindowExW(0, L"treetest", L"treetest", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 600, 400, 0, 0, 0, 0);
    if (!root) { puts("FAIL no window"); return 1; }
    for (int i = 0; i < 30; i++) frames[nf++] = make(i < 6 ? root : frames[i % 6], 1);          /* 545 children, 3 levels */
    while (nwin < 545)
        make(frames[nwin % 30], 1);
    while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
    setvbuf(stdout, 0, _IONBF, 0); QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    for (int i = 0; i < 50; i++) { ngot = 0; walk(root); PostMessageW(root, WM_USER, 0, 0); while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
    QueryPerformanceCounter(&t1); printf("one walk over %d windows: %.0f us\n", ngot, (t1.QuadPart - t0.QuadPart) * 1e6 / f.QuadPart / 50);
    check(root, "start");
    /* as in SOLIDWORKS: many other top-level windows, and popups that come and go (they must not fill the table) */
    for (int i = 0; i < 1500; i++) { HWND w = CreateWindowExW(0, L"treetest", L"", WS_POPUP, 0, 0, 5, 5, root, 0, 0, 0); GetWindow(w, GW_OWNER); GetWindow(w, GW_HWNDNEXT); if (i < 1380) DestroyWindow(w); }
    LARGE_INTEGER t2, t3;
    while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); 
    HWND late = CreateWindowExW(0, L"treetest", L"", WS_OVERLAPPEDWINDOW, 0, 0, 300, 200, 0, 0, 0, 0);       /* a window opened after them */
    for (int i = 0; i < 545; i++) CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"treetest", L"", WS_CHILD | WS_VISIBLE, 0, 0, 5, 5, late, 0, 0, 0);
    ngot = 0; walk(late); QueryPerformanceCounter(&t2);
    for (int i = 0; i < 50; i++) { ngot = 0; walk(late); PostMessageW(root, WM_USER, 0, 0); while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
    QueryPerformanceCounter(&t3); printf("%d windows opened after 1500 popups: %.0f us\n", ngot, (t3.QuadPart - t2.QuadPart) * 1e6 / f.QuadPart / 50);
    if (t3.QuadPart - t2.QuadPart > 4 * (t1.QuadPart - t0.QuadPart)) { puts("FAIL slower after the popups"); fails++; }
    DestroyWindow(late);
    srand(1); for (int i = 0; i < rounds && !fails; i++) { mutate(root, frames, nf); if (rand() % 3 == 0) { for (int k = rand() % 4; k--;) GetWindow(any(), GW_HWNDNEXT); mutate(root, frames, nf); } char s[40]; sprintf(s, "round %d", i); check(root, s); }
    HANDLE th[2] = { CreateThread(0, 0, reader, 0, 0, 0), CreateThread(0, 0, other_thread, frames, 0, 0) };   /* other threads */
    while (MsgWaitForMultipleObjects(1, &th[1], 0, 20000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) { while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); mutate(root, frames, nf); ngot = 0; walk(root); }
    puts("threads done"); stop = 1; while (MsgWaitForMultipleObjects(1, &th[0], 0, 20000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    check(root, "after threads");
    HANDLE a = CreateEventW(0, 0, 0, L"treetest-a"), b = CreateEventW(0, 0, 0, L"treetest-b"); wchar_t exe[MAX_PATH], cmd[MAX_PATH + 80]; STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi;
    GetModuleFileNameW(0, exe, MAX_PATH); swprintf(cmd, MAX_PATH + 80, L"\"%ls\" guest %lld %lld", exe, (long long)(INT_PTR)frames[0], (long long)(INT_PTR)root);
    if (!CreateProcessW(0, cmd, 0, 0, 0, 0, 0, 0, &si, &pi)) { puts("FAIL no second process"); return 1; }
    for (int r = 0; r < 20 && !fails; r++) { char s[60]; ngot = 0; walk(root); SetEvent(a);
        if (r & 2) { for (int k = 0; k < 2000; k++) { if (PeekMessageW(&m, root, WM_USER, WM_USER, PM_REMOVE)) break; MsgWaitForMultipleObjects(0, 0, 0, 5, QS_ALLINPUT); if (PeekMessageW(&m, 0, 0, WM_USER - 1, PM_REMOVE)) DispatchMessageW(&m); } }
        else { while (MsgWaitForMultipleObjects(1, &b, 0, 10000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(12); }
        sprintf(s, "other process, round %d (%s)", r, r & 2 ? "message" : "event"); check(root, s); }
    TerminateProcess(pi.hProcess, 0);
    DestroyWindow(root);
    puts(fails ? "FAILED" : "ok"); return !!fails;
}

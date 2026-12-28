/* panelpoke: does the running SOLIDWORKS go on while its built-in browser is stuck?
   Stops the thread that owns the browser's window in the task pane, changes the size of SOLIDWORKS' window a few
   times, and checks that each change happens. Then lets the thread go on, puts the size back and checks again.
   Save your documents first. Have a task pane page with a browser open (User Forum in 2026, the first tab in Makers).
     panelpoke.exe [seconds to keep it stuck, default 15]      exit code 0: every change happened
   Without the fix in swtaskbar.c SOLIDWORKS is frozen until the thread goes on.
   Build: x86_64-w64-mingw32-gcc -O2 -s -o panelpoke.exe panelpoke.c -luser32 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static HWND frame;
static DWORD main_thread, process, threads[16];
static int count;

static BOOL CALLBACK find_frame(HWND h, LPARAM lp)
{
    WCHAR title[256] = L"", cls[64] = L"";
    GetWindowTextW(h, title, 256);
    GetClassNameW(h, cls, 64);
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || !wcsstr(title, L"SOLIDWORKS") || wcsncmp(cls, L"Afx:", 4)) return TRUE;
    frame = h;
    return FALSE;
}

static BOOL CALLBACK find_panel(HWND h, LPARAM lp)
{
    WCHAR cls[64] = L"";
    DWORD pid, tid = GetWindowThreadProcessId(h, &pid);
    RECT r;
    int i;

    if (tid == main_thread) return TRUE;
    GetClassNameW(h, cls, 64);
    GetWindowRect(h, &r);
    printf("     window %p %ls %ldx%ld%s, thread %lx, process %lx%s\n", h, cls, r.right - r.left, r.bottom - r.top,
           IsWindowVisible(h) ? "" : " hidden", tid, pid, pid == process ? "" : " (another program, left alone)");
    if (pid != process) return TRUE;
    for (i = 0; i < count; i++) if (threads[i] == tid) return TRUE;
    if (count < 16) threads[count++] = tid;
    return TRUE;
}

/* ms until SOLIDWORKS' window has this size, or limit. (A message sent to it proves nothing: a thread that waits
   for another one's window still answers those.) */
static DWORD resize(int w, int h, DWORD limit)
{
    DWORD t = GetTickCount();
    RECT r;
    SetWindowPos(frame, 0, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    while (GetTickCount() - t < limit)
    {
        GetWindowRect(frame, &r);
        if (r.right - r.left == w && r.bottom - r.top == h) return GetTickCount() - t;
        Sleep(5);
    }
    return limit;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 15, i, bad = 0;
    HANDLE h[16];
    DWORD t, start;
    RECT r;

    EnumWindows(find_frame, 0);
    if (!frame) { puts("SOLIDWORKS' window not found"); return 2; }
    main_thread = GetWindowThreadProcessId(frame, &process);
    if (IsZoomed(frame)) { puts("SOLIDWORKS' window is maximized: make it smaller first"); return 2; }
    GetWindowRect(frame, &r);
    if (resize(r.right - r.left - 10, r.bottom - r.top - 10, 5000) == 5000 || resize(r.right - r.left, r.bottom - r.top, 5000) == 5000)
    { puts("SOLIDWORKS' window can't be resized now: nothing done"); return 2; }
    EnumChildWindows(frame, find_panel, 0);
    if (!count) { puts("no browser window in SOLIDWORKS: open a task pane page with one"); return 2; }
    for (i = 0; i < count; i++)
    {
        h[i] = OpenThread(THREAD_SUSPEND_RESUME, FALSE, threads[i]);
        if (!h[i] || SuspendThread(h[i]) == (DWORD)-1) printf("thread %lx can't be stopped, error %lu\n", threads[i], GetLastError());
    }
    printf("%d browser thread(s) stopped\n", count);
    fflush(stdout);
    start = GetTickCount();
    for (i = 1; GetTickCount() - start < seconds * 1000u; i++)
    {
        t = resize(r.right - r.left - 20 * (i % 3), r.bottom - r.top - 20 * (i % 3), 5000);
        printf("resize %d: %s after %lu ms\n", i, t == 5000 ? "NOT DONE" : "done", t);
        fflush(stdout);
        bad += t == 5000;
        Sleep(500);
    }
    for (i = 0; i < count; i++) if (h[i]) ResumeThread(h[i]);
    puts("browser thread(s) going on");
    Sleep(2000);
    resize(r.right - r.left - 30, r.bottom - r.top - 30, 10000);
    t = resize(r.right - r.left, r.bottom - r.top, 10000);
    printf("afterwards: %s after %lu ms\n", t == 10000 ? "NOT DONE" : "done", t);
    return bad || t == 10000;
}

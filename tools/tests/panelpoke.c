/* panelpoke: is the running SOLIDWORKS still answering while its built-in browser is stuck?
   Stops the thread that owns the browser's window in the task pane, changes the size of SOLIDWORKS' window a few
   times, and asks SOLIDWORKS for an answer. Then lets the thread go on, puts the size back and asks again.
   Save your documents first. Have a task pane page with a browser open (SOLIDWORKS Resources, MySession, ...).
     panelpoke.exe [seconds to keep it stuck, default 15]      exit code 0: it answered all the time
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

static DWORD answers(DWORD limit)       /* ms until SOLIDWORKS answered, or limit */
{
    DWORD_PTR result;
    DWORD t = GetTickCount();
    if (!SendMessageTimeoutW(frame, WM_NULL, 0, 0, SMTO_NORMAL, limit, &result)) return limit;
    return GetTickCount() - t;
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
    if (answers(5000) == 5000) { puts("SOLIDWORKS does not answer already: nothing done"); return 2; }
    EnumChildWindows(frame, find_panel, 0);
    if (!count) { puts("no browser window in SOLIDWORKS: open a task pane page with one"); return 2; }
    GetWindowRect(frame, &r);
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
        SetWindowPos(frame, 0, 0, 0, r.right - r.left - 20 * (i % 3), r.bottom - r.top - 20 * (i % 3),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        t = answers(5000);
        printf("resize %d: %s after %lu ms\n", i, t == 5000 ? "NO ANSWER" : "answered", t);
        fflush(stdout);
        bad += t == 5000;
        Sleep(500);
    }
    for (i = 0; i < count; i++) if (h[i]) ResumeThread(h[i]);
    puts("browser thread(s) going on");
    SetWindowPos(frame, 0, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    Sleep(2000);
    t = answers(10000);
    printf("afterwards: %s after %lu ms\n", t == 10000 ? "NO ANSWER" : "answered", t);
    return bad || t == 10000;
}

/* syncstress: hammers thread synchronisation the way the .NET runtime does, to show whether a Wine
 * build's in-process sync (ntsync) survives it. Runs SECONDS (default 20) and exits 0, or the process
 * asserts / hangs (the watchdog then exits 3).
 *   syncstress.exe [seconds] [test letters]   a = all
 * h handle churn: create, wait, close from many threads (handle values reused at once)
 * c close a handle while another thread waits on it
 * d DuplicateHandle with DUPLICATE_CLOSE_SOURCE, own and other process
 * s suspend / read context / resume running threads (garbage collector)
 * t TerminateThread on threads busy with waits
 * f files and waits mixed: both receive descriptors from the server
 * p processes: start, wait, exit */
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static volatile LONG stop, ops[128], beat;
static int want(const char *l, char c) { return strchr(l, c) || strchr(l, 'a'); }
#define LOOP(c) for (; !stop; InterlockedIncrement(&ops[c]), InterlockedIncrement(&beat))
static DWORD WINAPI churn(void *a) { (void)a; LOOP('h') {
    HANDLE e = CreateEventW(0, 0, 1, 0), m = CreateMutexW(0, 1, 0), s = CreateSemaphoreW(0, 1, 9, 0), v[3];
    v[0] = e; v[1] = m; v[2] = s; WaitForMultipleObjects(3, v, 1, 100); SetEvent(e); ReleaseSemaphore(s, 1, 0);
    WaitForMultipleObjectsEx(3, v, 0, 0, 1); ReleaseMutex(m); CloseHandle(s); CloseHandle(e); CloseHandle(m); } return 0; }
static HANDLE volatile victim;
static DWORD WINAPI closer(void *a) { (void)a; LOOP('c') { HANDLE e = CreateEventW(0, 1, 0, 0), o = InterlockedExchangePointer((void *volatile *)&victim, e);
    if (o) { SetEvent(o); CloseHandle(o); } } return 0; }
static DWORD WINAPI waiter(void *a) { (void)a; LOOP('w') { HANDLE h = victim; if (h) WaitForSingleObject(h, 1); } return 0; }
static DWORD WINAPI duper(void *a) { (void)a; HANDLE me = GetCurrentProcess(); LOOP('d') { HANDLE e = CreateEventW(0, 0, 1, 0), d = 0;
    WaitForSingleObject(e, 0); DuplicateHandle(me, e, me, &d, 0, 0, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE); SetEvent(d); WaitForSingleObject(d, 10);
    WaitForSingleObject(me, 0); WaitForSingleObject(GetCurrentThread(), 0); CloseHandle(d); } return 0; }
static HANDLE busy_t[4];
/* its event is made before the closer starts: made here, it could get a handle value the waiters still wait on, and
 * one of them would take its signal */
static DWORD WINAPI busy(void *e) { while (!stop) { SetEvent(e); WaitForSingleObject(e, INFINITE); HANDLE x = CreateEventW(0, 0, 0, 0); SetEvent(x); CloseHandle(x); InterlockedIncrement(&ops['b']); } return 0; }
static DWORD WINAPI suspender(void *a) { CONTEXT c; (void)a; LOOP('s') { for (int i = 0; i < 4; i++) if (SuspendThread(busy_t[i]) != (DWORD)-1) {
    c.ContextFlags = CONTEXT_FULL; GetThreadContext(busy_t[i], &c); ResumeThread(busy_t[i]); } } return 0; }
static DWORD WINAPI killer(void *a) { (void)a; LOOP('t') { HANDLE e = CreateEventW(0, 0, 0, 0), t = CreateThread(0, 0, busy, e, 0, 0); Sleep(rand() % 4); TerminateThread(t, 1); WaitForSingleObject(t, 1000); CloseHandle(t); CloseHandle(e); } return 0; }
static DWORD WINAPI files(void *a) { wchar_t d[MAX_PATH], f[MAX_PATH]; char b[64]; DWORD n; GetTempPathW(MAX_PATH, d); swprintf(f, MAX_PATH, L"%lsst%d.tmp", d, (int)(INT_PTR)a);
    LOOP('f') { HANDLE h = CreateFileW(f, GENERIC_READ | GENERIC_WRITE, 7, 0, CREATE_ALWAYS, 0, 0); HANDLE m, e = CreateEventW(0, 0, 1, 0);
    WriteFile(h, b, 64, &n, 0); m = CreateFileMappingW(h, 0, PAGE_READWRITE, 0, 4096, 0); WaitForSingleObject(e, 0); WaitForSingleObject(h, 0); CloseHandle(m); CloseHandle(h); CloseHandle(e); } return 0; }
static DWORD WINAPI procs(void *a) { wchar_t c[MAX_PATH + 16], x[MAX_PATH]; (void)a; GetModuleFileNameW(0, x, MAX_PATH); LOOP('p') { STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi;
    swprintf(c, MAX_PATH + 16, L"\"%ls\" noop", x); if (CreateProcessW(0, c, 0, 0, 0, 0, 0, 0, &si, &pi)) { HANDLE d = 0; HANDLE e = CreateEventW(0, 0, 0, 0);
    DuplicateHandle(GetCurrentProcess(), e, pi.hProcess, &d, 0, 0, DUPLICATE_SAME_ACCESS); WaitForSingleObject(pi.hProcess, 20000); CloseHandle(e); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); } } return 0; }
int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 20; const char *l = argc > 2 ? argv[2] : "a"; HANDLE t[32], ev[4]; int n = 0; LONG last = -1, same = 0;
    if (argc > 1 && !strcmp(argv[1], "noop")) return 0;
    for (int i = 0; i < 4; i++) ev[i] = CreateEventW(0, 0, 0, 0);
#define GO(c, fn, k) if (want(l, c)) for (int i = 0; i < k; i++) t[n++] = CreateThread(0, 0, fn, (void *)(INT_PTR)i, 0, 0)
    GO('h', churn, 4); GO('c', closer, 1); GO('c', waiter, 3); GO('d', duper, 2);
    if (want(l, 's')) for (int i = 0; i < 4; i++) t[n++] = busy_t[i] = CreateThread(0, 0, busy, ev[i], 0, 0);
    GO('s', suspender, 1); GO('t', killer, 1); GO('f', files, 3); GO('p', procs, 1);
    for (int i = 0; i < secs; i++) { Sleep(1000); LONG b = beat; if (b == last) { if (++same > 10) { printf("HANG after %d s\n", i); fflush(stdout); TerminateProcess(GetCurrentProcess(), 3); } } else same = 0; last = b; }
    stop = 1; for (int i = 0; i < n; i++) if (WaitForSingleObject(t[i], 20000)) { printf("HANG: thread %d did not stop\n", i); fflush(stdout); TerminateProcess(GetCurrentProcess(), 3); }
    printf("ok"); for (int i = 0; i < 128; i++) if (ops[i]) printf(" %c=%ld", i, ops[i]);
    puts(""); fflush(stdout); return 0;
}

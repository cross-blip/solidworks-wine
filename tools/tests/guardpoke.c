/* Makes a command fault inside a running sldworks.exe, to see swguard.c at work there. Save your documents first.
 *
 *   guardpoke.exe message|hook|worker [FRAME]     FRAME: part of the main window's title (default SOLIDWORKS)
 * message: in a window procedure called from DispatchMessage; hook: in a callback; worker: on another thread.
 * It refuses when SOLIDWORKS has no swguard (its window swguardKeeper), because the fault would end SOLIDWORKS.
 * One source for both files: guardpoke.dll (-DDLL) is loaded into SOLIDWORKS by a message hook. */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>

#define POKE L"swguard test poke"

#ifdef DLL
static __attribute__((noinline)) void boom(void) { *(volatile int *)0x10 = 1; }
static LRESULT CALLBACK victim(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP) boom();
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static DWORD WINAPI worker(void *arg) { boom(); return 0; }

__declspec(dllexport) LRESULT CALLBACK poke_hook(int code, WPARAM removed, LPARAM lp)
{
    MSG *msg = (MSG *)lp;
    HMODULE self;
    int how;

    if (code == HC_ACTION && removed == PM_REMOVE && msg->message == RegisterWindowMessageW(POKE))
    {
        how = (int)msg->wParam;
        msg->message = WM_NULL;                 /* once */
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (WCHAR *)victim, &self);
        if (how == 0)
        {
            WNDCLASSW wc = { 0 };
            HWND w;
            wc.lpfnWndProc = victim; wc.hInstance = self; wc.lpszClassName = L"guardpoke";
            RegisterClassW(&wc);
            if ((w = CreateWindowW(L"guardpoke", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, self, NULL))) PostMessageW(w, WM_APP, 0, 0);
        }
        if (how == 1) boom();
        if (how == 2) CloseHandle(CreateThread(NULL, 0, worker, NULL, 0, NULL));
    }
    return CallNextHookEx(NULL, code, removed, lp);
}
#else
static const char *part = "SOLIDWORKS";
static HWND frame;

static BOOL CALLBACK look(HWND hwnd, LPARAM lp)
{
    char title[300], exe[MAX_PATH] = "";
    DWORD pid, size = MAX_PATH;
    HANDLE p;

    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) || !GetWindowTextA(hwnd, title, sizeof(title)) || !strstr(title, part)) return TRUE;
    GetClassNameA(hwnd, exe, sizeof(exe));
    if (!strcmp(exe, "swguardToast")) return TRUE;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!(p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))) return TRUE;
    QueryFullProcessImageNameA(p, 0, exe, &size);
    CloseHandle(p);
    if (strlen(exe) < 12 || lstrcmpiA(exe + strlen(exe) - 12, "sldworks.exe")) return TRUE;
    frame = hwnd;
    printf("%s, process %lu\n", title, pid);
    return FALSE;
}

int main(int argc, char **argv)
{
    static const char *modes[] = { "message", "hook", "worker" };
    HMODULE dll;
    HHOOK hook;
    HWND keeper = NULL;
    HANDLE p;
    DWORD tid, pid, code = 0;
    DWORD_PTR r;
    int how;

    for (how = 0; how < 3 && (argc < 2 || strcmp(argv[1], modes[how])); how++) ;
    if (how == 3) { printf("guardpoke.exe message|hook|worker [FRAME]\n"); return 2; }
    if (argc > 2) part = argv[2];
    EnumWindows(look, 0);
    if (!frame) { printf("no SOLIDWORKS window\n"); return 3; }
    tid = GetWindowThreadProcessId(frame, &pid);
    while ((keeper = FindWindowExW(HWND_MESSAGE, keeper, L"swguardKeeper", NULL)) && GetWindowThreadProcessId(keeper, NULL) != tid) ;
    if (!keeper) { printf("no swguard in this SOLIDWORKS: not touched\n"); return 4; }
    if (!(dll = LoadLibraryA("guardpoke.dll")) ||
        !(hook = SetWindowsHookExW(WH_GETMESSAGE, (HOOKPROC)(void *)GetProcAddress(dll, "poke_hook"), dll, tid)))
    { printf("no hook: %lu\n", GetLastError()); return 5; }
    PostMessageW(frame, RegisterWindowMessageW(POKE), how, 0);
    Sleep(3000);
    UnhookWindowsHookEx(hook);
    p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p || !GetExitCodeProcess(p, &code) || code != STILL_ACTIVE) { printf("SOLIDWORKS ENDED (%lx)\n", code); return 1; }
    r = 0;
    if (!SendMessageTimeoutW(frame, WM_NULL, 0, 0, SMTO_NORMAL, 20000, &r)) { printf("alive, but does not answer\n"); return 1; }
    printf("alive and answering\n");
    return 0;
}
#endif

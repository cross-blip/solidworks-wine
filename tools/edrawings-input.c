/* Keep the eDrawings 2027 WPF toolbar interactive while allowing the native
 * view underneath it to receive mouse input under Wine. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <wchar.h>

struct target
{
    DWORD pid;
    HWND overlay;
    HWND viewport;
};

struct clipping
{
    HWND overlay;
    RECT hole;
    LONG width, height;
    HRGN original;
    HRGN applied;
};

static volatile LONG stop_requested;

static BOOL WINAPI on_interrupt(DWORD event)
{
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&stop_requested, 1);
    return TRUE;
}

static DWORD viewer_pid(void)
{
    PROCESSENTRY32W entry = { .dwSize = sizeof(entry) };
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    DWORD pid = 0;

    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (_wcsicmp(entry.szExeFile, L"eDrawings.exe")) continue;
            if (pid)
            {
                pid = 0;  /* The helper must have exactly one viewer to follow. */
                break;
            }
            pid = entry.th32ProcessID;
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

static BOOL belongs_to(HWND window, DWORD pid)
{
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    return owner == pid;
}

static BOOL CALLBACK find_viewport(HWND window, LPARAM data)
{
    struct target *target = (struct target *)data;
    WCHAR name[64];

    if (!IsWindowVisible(window) || !belongs_to(window, target->pid) ||
        !GetClassNameW(window, name, ARRAYSIZE(name)) || wcscmp(name, L"EDW_WPF_Win"))
        return TRUE;

    target->viewport = window;
    return FALSE;
}

static BOOL CALLBACK find_overlay(HWND window, LPARAM data)
{
    struct target *target = (struct target *)data;
    WCHAR name[128];
    HWND owner;

    if (!IsWindowVisible(window) || IsIconic(window) || !belongs_to(window, target->pid) ||
        !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) ||
        !GetClassNameW(window, name, ARRAYSIZE(name)) || wcsncmp(name, L"HwndWrapper[", 12))
        return TRUE;

    owner = GetWindow(window, GW_OWNER);
    if (!owner || IsIconic(owner) || !belongs_to(owner, target->pid)) return TRUE;

    EnumChildWindows(owner, find_viewport, data);
    if (!target->viewport) return TRUE;
    target->overlay = window;
    return FALSE;
}

static BOOL same_window_region(HWND window, HRGN expected)
{
    HRGN current = CreateRectRgn(0, 0, 0, 0);
    BOOL same;

    if (!current) return FALSE;
    same = GetWindowRgn(window, current) != ERROR && EqualRgn(expected, current);
    DeleteObject(current);
    return same;
}

static void restore_region(struct clipping *clip, DWORD pid)
{
    if (!clip->overlay) return;
    if (belongs_to(clip->overlay, pid) && same_window_region(clip->overlay, clip->applied) &&
        SetWindowRgn(clip->overlay, clip->original, TRUE))
        clip->original = NULL; /* SetWindowRgn owns the region after success. */
    if (clip->original) DeleteObject(clip->original);
    DeleteObject(clip->applied);
    *clip = (struct clipping){0};
}

static void update_region(struct clipping *clip, const struct target *target)
{
    RECT frame, view, hole;
    LONG width, height;
    UINT dpi;
    HRGN original = NULL, region = NULL, cutout = NULL, applied = NULL;

    if (!target->overlay || !GetWindowRect(target->overlay, &frame) ||
        !GetWindowRect(target->viewport, &view))
    {
        restore_region(clip, target->pid);
        return;
    }

    width = frame.right - frame.left;
    height = frame.bottom - frame.top;
    dpi = GetDpiForWindow(target->overlay);

    /* The view toolbar overlaps the top of the native child. Keep it clickable. */
    view.top += MulDiv(48, dpi ? dpi : 96, 96);
    if (!IntersectRect(&hole, &frame, &view))
    {
        restore_region(clip, target->pid);
        return;
    }
    OffsetRect(&hole, -frame.left, -frame.top);

    if (clip->overlay == target->overlay && clip->width == width && clip->height == height &&
        EqualRect(&clip->hole, &hole) && same_window_region(clip->overlay, clip->applied))
        return;

    restore_region(clip, target->pid);

    original = CreateRectRgn(0, 0, 0, 0);
    region = CreateRectRgn(0, 0, width, height);
    cutout = CreateRectRgnIndirect(&hole);
    applied = CreateRectRgn(0, 0, 0, 0);
    if (!original || !region || !cutout || !applied) goto done;

    if (GetWindowRgn(target->overlay, original) == ERROR)
    {
        DeleteObject(original);
        original = NULL;
    }
    else if (CombineRgn(region, original, NULL, RGN_COPY) == ERROR) goto done;

    if (CombineRgn(region, region, cutout, RGN_DIFF) == ERROR ||
        CombineRgn(applied, region, NULL, RGN_COPY) == ERROR ||
        !SetWindowRgn(target->overlay, region, TRUE))
        goto done;

    *clip = (struct clipping){target->overlay, hole, width, height, original, applied};
    original = region = applied = NULL;
    RedrawWindow(target->viewport, NULL, NULL,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);

done:
    if (original) DeleteObject(original);
    if (region) DeleteObject(region);
    if (cutout) DeleteObject(cutout);
    if (applied) DeleteObject(applied);
}

int wmain(int argc, WCHAR **argv)
{
    struct clipping clip = {0};
    HANDLE process, mutex;
    DWORD pid;
    WCHAR mutex_name[64];

    if (argc > 2)
    {
        fputs("Usage: edrawings-input.exe [Wine desktop name]\n", stderr);
        return 2;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc == 2)
    {
        HDESK desktop = OpenDesktopW(argv[1], 0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
        if (!desktop || !SetThreadDesktop(desktop))
        {
            fputs("Could not open the named Wine desktop.\n", stderr);
            return 2;
        }
    }

    pid = viewer_pid();
    if (!pid || !(process = OpenProcess(SYNCHRONIZE, FALSE, pid)))
    {
        fputs("Start exactly one instance of eDrawings in this Wine prefix first.\n", stderr);
        return 2;
    }

    swprintf(mutex_name, ARRAYSIZE(mutex_name), L"Local\\edrawings-input-%lu", (unsigned long)pid);
    mutex = CreateMutexW(NULL, FALSE, mutex_name);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (mutex) CloseHandle(mutex);
        CloseHandle(process);
        fputs("Could not start a second eDrawings input helper.\n", stderr);
        return 2;
    }

    SetConsoleCtrlHandler(on_interrupt, TRUE);
    while (!stop_requested && WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
    {
        struct target target = { .pid = pid };
        EnumWindows(find_overlay, (LPARAM)&target);
        update_region(&clip, &target);
        if (WaitForSingleObject(process, 180) != WAIT_TIMEOUT) break;
    }

    restore_region(&clip, pid);
    CloseHandle(mutex);
    CloseHandle(process);
    return 0;
}

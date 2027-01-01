/* Optional eDrawings 2027 mouse input and named Wine desktop sizing helpers. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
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

struct viewer_window
{
    DWORD pid;
    HWND window;
};

static BOOL CALLBACK find_maximized_viewer(HWND window, LPARAM data)
{
    struct viewer_window *target = (struct viewer_window *)data;

    if (!belongs_to(window, target->pid) || !IsWindowVisible(window) ||
        IsIconic(window) || !IsZoomed(window) || GetWindow(window, GW_OWNER) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return TRUE;
    if (target->window)
    {
        target->window = NULL; /* Ambiguous: leave both windows alone. */
        return FALSE;
    }
    target->window = window;
    return TRUE;
}

static void fit_viewer(DWORD pid, LONG width, LONG height)
{
    struct viewer_window target = { .pid = pid };
    HWND desktop = GetDesktopWindow();
    POINT origin = {0};
    RECT current;

    EnumWindows(find_maximized_viewer, (LPARAM)&target);
    if (!target.window || !ClientToScreen(desktop, &origin) ||
        !GetWindowRect(target.window, &current))
        return;
    if (current.left == origin.x && current.top == origin.y &&
        current.right - current.left == width && current.bottom - current.top == height)
        return;

    SetWindowPos(target.window, NULL, origin.x, origin.y, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
}

/* For each X11 client size on stdin, report the actual Wine desktop size on stdout.
 * A 0 0 request only samples the desktop, for example while the outer window is hidden. */
static int fit_desktop(DWORD pid, HANDLE process)
{
    char line[64], extra;
    LONG x_width, x_height;

    while (fgets(line, sizeof(line), stdin))
    {
        RECT bounds;
        LONG width, height;

        if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) return 0;
        if (!strchr(line, '\n') || sscanf(line, "%ld %ld %c", &x_width, &x_height, &extra) != 2 ||
            x_width < 0 || x_height < 0 || x_width > 65535 || x_height > 65535)
            return 2;
        if (!GetClientRect(GetDesktopWindow(), &bounds)) return 2;
        width = bounds.right - bounds.left;
        height = bounds.bottom - bounds.top;
        if (width > 0 && height > 0 && x_width > 0 && x_height > 0)
            fit_viewer(pid, min(width, x_width), min(height, x_height));
        if (printf("%ld %ld\n", width, height) < 0 || fflush(stdout) == EOF)
            return 2;
    }
    return ferror(stdin) ? 2 : 0;
}

int wmain(int argc, WCHAR **argv)
{
    struct clipping clip = {0};
    HANDLE process, mutex;
    DWORD pid;
    WCHAR mutex_name[64];
    BOOL fit = argc > 1 && !wcscmp(argv[1], L"--fit-desktop");
    int result = 0;

    if (fit ? argc != 3 : argc > 2)
    {
        fputs("Usage: edrawings-input.exe [Wine desktop name]\n"
              "       edrawings-input.exe --fit-desktop <Wine desktop name> (used by edrawings-window.py)\n", stderr);
        return 2;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1)
    {
        const WCHAR *name = argv[fit ? 2 : 1];
        HDESK desktop;

        if (fit && (!*name || !_wcsicmp(name, L"Default")))
        {
            fputs("Desktop sizing requires a named Wine virtual desktop.\n", stderr);
            return 2;
        }
        desktop = OpenDesktopW(name, 0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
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

    swprintf(mutex_name, ARRAYSIZE(mutex_name), L"Local\\edrawings-%ls-%lu",
             fit ? L"sizing" : L"input", (unsigned long)pid);
    mutex = CreateMutexW(NULL, FALSE, mutex_name);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (mutex) CloseHandle(mutex);
        CloseHandle(process);
        fputs(fit ? "Could not start a second eDrawings sizing helper.\n" :
                    "Could not start a second eDrawings input helper.\n", stderr);
        return 2;
    }

    if (fit)
        result = fit_desktop(pid, process);
    else
    {
        SetConsoleCtrlHandler(on_interrupt, TRUE);
        while (!stop_requested && WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
        {
            struct target target = { .pid = pid };
            EnumWindows(find_overlay, (LPARAM)&target);
            update_region(&clip, &target);
            if (WaitForSingleObject(process, 180) != WAIT_TIMEOUT) break;
        }
        restore_region(&clip, pid);
    }
    CloseHandle(mutex);
    CloseHandle(process);
    return result;
}

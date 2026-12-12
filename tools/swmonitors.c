/* swmonitors.exe: print the monitors as Wine sees them, one "WIDTHxHEIGHT+X+Y" per line (positions
 * relative to the primary monitor, which Wine puts at 0,0), sorted.
 * bin/sw-wine compares this with the X server's list when SOLIDWORKS starts: Wine keeps its old
 * idea of the screens after a display was plugged in or unplugged, until its server restarts.
 * Built by build-pe.sh with MinGW. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static char lines[16][32];
static int count;

static BOOL CALLBACK monitor(HMONITOR mon, HDC dc, RECT *rect, LPARAM lp)
{
    MONITORINFO mi = { sizeof(mi) };
    if (count < 16 && GetMonitorInfoW(mon, &mi))
        snprintf(lines[count++], sizeof(lines[0]), "%ldx%ld%+ld%+ld", mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, mi.rcMonitor.left, mi.rcMonitor.top);
    return TRUE;
}

static int compare(const void *a, const void *b) { return strcmp(a, b); }

int main(void)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   /* real pixels, as X reports them */
    EnumDisplayMonitors(NULL, NULL, monitor, 0);
    qsort(lines, count, sizeof(lines[0]), compare);
    for (int i = 0; i < count; i++) printf("%s\n", lines[i]);
    return 0;
}

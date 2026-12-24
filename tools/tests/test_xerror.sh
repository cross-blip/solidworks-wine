#!/bin/bash
# swxerror.so: an X11 error ends a program as before, but not when winex11.so set the handler. Needs an X display, no Wine.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o "$T/swxerror.so" swxerror.c -ldl
cat > "$T/lib.c" <<'C'
typedef int (*handler)(void *, void *);
handler XSetErrorHandler(handler);
static handler old;
static int mine(void *d, void *e) { return old(d, e); }         /* as winex11.so does with what it doesn't expect */
void set(void) { old = XSetErrorHandler(mine); }
C
cat > "$T/main.c" <<'C'
#include <dlfcn.h>
#include <stdio.h>
void *XOpenDisplay(const char *); int XUnmapWindow(void *, unsigned long); int XSync(void *, int);
int main(int argc, char **argv)
{
    void *d = XOpenDisplay(0), *lib = dlopen(argv[argc - 1], RTLD_NOW);
    if (!d || !lib) return 9;
    ((void (*)(void))dlsym(lib, "set"))();
    XUnmapWindow(d, 0x7fffff); XSync(d, 0);
    XUnmapWindow(d, 0x7ffffe); XSync(d, 0);
    puts("alive");
    return 0;
}
C
gcc -shared -fPIC -o "$T/winex11.so" "$T/lib.c" -l:libX11.so.6
gcc -shared -fPIC -o "$T/other.so" "$T/lib.c" -l:libX11.so.6
gcc -o "$T/main" "$T/main.c" -l:libX11.so.6 -ldl
is() { [ "$2" = "$3" ] || { echo "FAILED: $1 ($2, expected $3)"; cat "$T/err"; exit 1; }; }
run() { "$T/main" "$T/$1" 2> "$T/err" || true; }
is "without swxerror it ends" "$(run winex11.so)" ""
export LD_PRELOAD="$T/swxerror.so"
is "another library's handler: as before" "$(run other.so)" ""
is "winex11.so's: goes on" "$(run winex11.so)" alive
is "both errors are printed" "$(grep -c 'X error survived: BadWindow' "$T/err")" 2
echo ok

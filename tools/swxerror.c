/* swxerror.so: an X11 error no longer ends SOLIDWORKS.
 *
 * The X server reports a failed request (a window that is already gone, a drawable and context that don't match)
 * some time after it was made. Wine's winex11.so handles the ones it expects and passes the rest to the handler that
 * was there before it: Xlib's own, which prints "X Error of failed request" and calls exit(). SOLIDWORKS then vanishes
 * with everything that was open, for what is usually one missed redraw. (Seen: BadWindow from X_UnmapWindow, BadMatch
 * from X_GLXMakeContextCurrent and X_CopyArea.)
 *
 * Preloaded by sw-wine, this sees winex11.so's XSetErrorHandler call and gives it, as the previous handler, one that
 * prints the error and goes on. Every other caller (graphics drivers set handlers for a moment) gets Xlib's behaviour.
 * A lost connection to the X server is still the end: nothing can be drawn or clicked after it.
 *
 * SW_GUARD=0 leaves it out. Test: tools/tests/test_xerror.sh */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

/* from X11/Xlib.h, whose package the build should not need */
typedef struct _XDisplay Display;
typedef struct { int type; Display *display; unsigned long resourceid, serial; unsigned char error_code, request_code, minor_code; } XErrorEvent;
typedef int (*handler_t)(Display *, XErrorEvent *);

static int go_on(Display *display, XErrorEvent *e)
{
    static int count;
    static int (*text)(Display *, int, char *, int);
    char buf[128] = "";
    void *x11;
    int n = __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);

    if (n > 100) return 0;                     /* the same one with every redraw */
    if (!text && (x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD))) text = dlsym(x11, "XGetErrorText");
    if (text) text(display, e->error_code, buf, sizeof(buf));
    fprintf(stderr, "sw-wine: X error survived: %s, request %d.%d, resource 0x%lx, serial %lu%s\n", buf, e->request_code,
            e->minor_code, e->resourceid, e->serial, n == 100 ? " (no more of these are shown)" : "");
    return 0;
}

__attribute__((visibility("default"))) handler_t XSetErrorHandler(handler_t handler)
{
    static handler_t (*real)(handler_t);
    static handler_t initial;                  /* Xlib's own */
    handler_t old;
    Dl_info who;
    void *x11;

    if (!real)
    {
        /* libX11 is loaded by winex11.so, out of RTLD_NEXT's sight */
        if (!(x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD)) || !(real = dlsym(x11, "XSetErrorHandler"))) return NULL;
        initial = real(real(NULL));            /* NULL sets Xlib's own, putting the old one back returns it */
    }
    old = real(handler);
    if (old == initial && dladdr(__builtin_return_address(0), &who) && who.dli_fname && strstr(who.dli_fname, "winex11")) return go_on;
    return old;
}

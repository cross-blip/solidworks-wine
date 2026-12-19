/* wglChoosePixelFormatARB that drops the accumulation-buffer and swap-method wishes when
 * nothing matches them. On an NVIDIA GPU SOLIDWORKS asks for its graphics view's pixel format
 * with WGL_ACCUM_BITS_ARB 32 (+ 8 bits per channel) and WGL_SWAP_METHOD_ARB = copy. NVIDIA's
 * GLX has no window config with depth 24, stencil 8 and an accumulation buffer, so Wine found
 * no format, SOLIDWORKS never created the view's context, and the 3D view stayed black.
 * When the original call succeeds with zero formats, it is retried once without those
 * attributes; a call that already finds formats is not changed.
 * shortcut: a format without an accumulation buffer is returned to a caller that asked for one;
 * upgrade if SOLIDWORKS turns out to draw with glAccum (nothing seen so far).
 * The function is reached through wglGetProcAddress, which is wrapped to hand this out.
 * Injected into a private copy of opengl32.dll by pe-inject.py. */
typedef void *HANDLE;
typedef unsigned int UINT;
typedef int BOOL;

typedef __attribute__((ms_abi)) void *(*getproc_t)(const char *);
typedef __attribute__((ms_abi)) BOOL (*choose_t)(HANDLE, const int *, const float *, UINT, int *, UINT *);

__attribute__((used)) const volatile int slot_wglGetProcAddress = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_wglChoosePixelFormatARB = 0x5a5a5a5a;

#define SLOT(type, name) ((type)((const char *)&slot_##name + slot_##name))
#define SYMSLOT(type, name) ((type)((const char *)&symslot_##name + symslot_##name))
#define WGL_SWAP_METHOD_ARB 0x2007
#define WGL_ACCUM_BITS_ARB 0x201d
#define WGL_ACCUM_ALPHA_BITS_ARB 0x2021
#define MAX_PAIRS 64

__attribute__((ms_abi)) BOOL ChoosePixelFormatARB_wrap(HANDLE hdc, const int *ai, const float *af, UINT max,
                                                       int *formats, UINT *num)
{
    choose_t orig = SYMSLOT(choose_t, wglChoosePixelFormatARB);
    int copy[2 * MAX_PAIRS + 2];
    UINT i, n = 0, dropped = 0;
    BOOL ret = orig(hdc, ai, af, max, formats, num);

    if (!ret || !num || *num || !ai) return ret;
    for (i = 0; ai[i]; i += 2)
    {
        if (i >= 2 * MAX_PAIRS) return ret;
        if (ai[i] == WGL_SWAP_METHOD_ARB || (ai[i] >= WGL_ACCUM_BITS_ARB && ai[i] <= WGL_ACCUM_ALPHA_BITS_ARB))
        {
            dropped++;
            continue;
        }
        copy[n++] = ai[i];
        copy[n++] = ai[i + 1];
    }
    if (!dropped) return ret;
    copy[n] = 0;
    copy[n + 1] = 0;
    return orig(hdc, copy, af, max, formats, num);
}

__attribute__((ms_abi)) void *wglGetProcAddress_wrap(const char *name)
{
    static const char want[] = "wglChoosePixelFormatARB";
    void *p = SLOT(getproc_t, wglGetProcAddress)(name);
    UINT i;

    if (!p || !name) return p;
    for (i = 0; want[i] && name[i] == want[i]; i++) ;
    if (want[i] || name[i]) return p;
    return (void *)ChoosePixelFormatARB_wrap;
}

/* glDrawBuffer(GL_FRONT) that also draws into the back buffer, on NVIDIA. SOLIDWORKS draws its
 * FeatureManager hover highlight (orange edges) into the front buffer and then refreshes the area
 * by copying it from the back buffer. On the integrated GPU Wine renders a child window's front
 * buffer through its back buffer, so the copy kept the edges; in NVIDIA mode (Wine's framebuffer
 * surfaces) front and back are separate and the copy erased them straight away: the highlight
 * only flashed up when the pointer left the tree. Front-buffer drawing now goes to both buffers,
 * as on the integrated GPU. A back-to-front copy then copies the back buffer onto itself, which
 * changes nothing. Other GPUs and draw buffers are unchanged. */
typedef __attribute__((ms_abi)) void (*drawbuf_t)(unsigned int);
typedef __attribute__((ms_abi)) void (*drawbufs_t)(int, const unsigned int *);
typedef __attribute__((ms_abi)) const unsigned char *(*getstr_t)(unsigned int);

__attribute__((used)) const volatile int slot_glDrawBuffer = 0x5a5a5a5a;
__attribute__((used)) const volatile int slot_glGetString = 0x5a5a5a5a;

#define GL_FRONT_LEFT 0x0400
#define GL_BACK_LEFT 0x0402
#define GL_FRONT 0x0404
#define GL_VENDOR 0x1f00

__attribute__((ms_abi)) void glDrawBuffer_wrap(unsigned int buf)
{
    static const unsigned int both[2] = { GL_FRONT_LEFT, GL_BACK_LEFT };
    const unsigned char *vendor;
    drawbufs_t bufs;

    if ((buf == GL_FRONT || buf == GL_FRONT_LEFT) && (vendor = SLOT(getstr_t, glGetString)(GL_VENDOR)) &&
        vendor[0] == 'N' && vendor[1] == 'V' && (bufs = (drawbufs_t)SLOT(getproc_t, wglGetProcAddress)("glDrawBuffers")))
        bufs(2, both);
    else SLOT(drawbuf_t, glDrawBuffer)(buf);
}

/* glFlush/glFinish that keep the draw buffers and make a front-buffer update reach the screen
 * on NVIDIA. Two problems, both after a flush that presents the front buffer in framebuffer mode:
 *  - Wine then restores the draw buffers with its own glDrawBuffers wrapper, passing the
 *    context's saved list as the source while that function first clears the same list
 *    (11.22, opengl32 set_default_fbo_draw_buffers). With the two buffers set above the list
 *    became empty: later drawing went nowhere and SOLIDWORKS' following glFinish did not present.
 *    The front+back pair is set again after each flush.
 *  - NVIDIA's GLX has no GLX_OML_sync_control, so for a child window Wine copies the swapped
 *    image into the window without waiting for the swap: the screen showed an older image until
 *    the next present. A full frame is followed by more presents, but SOLIDWORKS' hover highlight
 *    presents once, so it stayed invisible while hovering (it showed when something else redrew).
 *    50 ms after the last front-buffer flush, a timer on that window presents the front buffer
 *    once more, from the GUI thread's message loop, when the first swap has finished. */
typedef __attribute__((ms_abi)) void (*flush_t)(void);
typedef __attribute__((ms_abi)) void (*get_int_t)(unsigned int, int *);
typedef __attribute__((ms_abi)) HANDLE (*cur_t)(void);
typedef __attribute__((ms_abi)) BOOL (*make_current_t)(HANDLE, HANDLE);
typedef __attribute__((ms_abi)) HANDLE (*module_t)(const unsigned short *);
typedef __attribute__((ms_abi)) void *(*proc_t)(HANDLE, const char *);
typedef __attribute__((ms_abi)) void (*timer_proc_t)(HANDLE, UINT, unsigned long long, UINT);
typedef __attribute__((ms_abi)) unsigned long long (*set_timer_t)(HANDLE, unsigned long long, UINT, timer_proc_t);
typedef __attribute__((ms_abi)) BOOL (*kill_timer_t)(HANDLE, unsigned long long);
typedef __attribute__((ms_abi)) HANDLE (*hwnd_from_dc_t)(HANDLE);
typedef __attribute__((ms_abi)) HANDLE (*get_dc_t)(HANDLE);
typedef __attribute__((ms_abi)) int (*release_dc_t)(HANDLE, HANDLE);

__attribute__((used)) const volatile int slot_glFlush = 0x5a5a5a5a;
__attribute__((used)) const volatile int slot_glFinish = 0x5a5a5a5a;
__attribute__((used)) const volatile int slot_glGetIntegerv = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_wglGetCurrentDC = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_wglGetCurrentContext = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_wglMakeCurrent = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_GetModuleHandleW = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_GetProcAddress = 0x5a5a5a5a;

#define GL_DRAW_BUFFER 0x0c01
#define REPRESENT_MS 50

static int on_nvidia(void)
{
    const unsigned char *vendor = SLOT(getstr_t, glGetString)(GL_VENDOR);
    return vendor && vendor[0] == 'N' && vendor[1] == 'V';
}

static void set_front_and_back(void)
{
    static const unsigned int both[2] = { GL_FRONT_LEFT, GL_BACK_LEFT };
    drawbufs_t bufs = (drawbufs_t)SLOT(getproc_t, wglGetProcAddress)("glDrawBuffers");
    if (bufs) bufs(2, both);
}

static void *user32_proc(const char *name)
{
    static const unsigned short user32[] = { 'u','s','e','r','3','2','.','d','l','l',0 };
    HANDLE mod = SYMSLOT(module_t, GetModuleHandleW)(user32);
    return mod ? SYMSLOT(proc_t, GetProcAddress)(mod, name) : 0;
}

/* timer id = the GL context; the window's DC is its own (CS_OWNDC), so GetDC gives it back */
static __attribute__((ms_abi)) void represent_timer(HANDLE hwnd, UINT msg, unsigned long long id, UINT time)
{
    kill_timer_t kill_timer = (kill_timer_t)user32_proc("KillTimer");
    get_dc_t get_dc = (get_dc_t)user32_proc("GetDC");
    release_dc_t release_dc = (release_dc_t)user32_proc("ReleaseDC");
    HANDLE old_dc = SYMSLOT(cur_t, wglGetCurrentDC)(), old_ctx = SYMSLOT(cur_t, wglGetCurrentContext)(), dc;

    if (kill_timer) kill_timer(hwnd, id);
    if (!get_dc || !(dc = get_dc(hwnd))) return;
    if (SYMSLOT(make_current_t, wglMakeCurrent)(dc, (HANDLE)id))
    {
        set_front_and_back();
        SLOT(flush_t, glFlush)();
        SLOT(drawbuf_t, glDrawBuffer)(GL_BACK_LEFT);
        SYMSLOT(make_current_t, wglMakeCurrent)(old_ctx ? old_dc : 0, old_ctx);
    }
    if (release_dc) release_dc(hwnd, dc);
}

static void after_front_flush(void)
{
    set_timer_t set_timer = (set_timer_t)user32_proc("SetTimer");
    hwnd_from_dc_t hwnd_from_dc = (hwnd_from_dc_t)user32_proc("WindowFromDC");
    HANDLE ctx = SYMSLOT(cur_t, wglGetCurrentContext)(), hwnd;

    set_front_and_back();
    if (ctx && set_timer && hwnd_from_dc && (hwnd = hwnd_from_dc(SYMSLOT(cur_t, wglGetCurrentDC)())))
        set_timer(hwnd, (unsigned long long)ctx, REPRESENT_MS, represent_timer);
}

__attribute__((ms_abi)) void glFlush_wrap(void)
{
    int buf = 0;

    SLOT(get_int_t, glGetIntegerv)(GL_DRAW_BUFFER, &buf);
    SLOT(flush_t, glFlush)();
    if ((buf == GL_FRONT || buf == GL_FRONT_LEFT) && on_nvidia()) after_front_flush();
}

__attribute__((ms_abi)) void glFinish_wrap(void)
{
    int buf = 0;

    SLOT(get_int_t, glGetIntegerv)(GL_DRAW_BUFFER, &buf);
    SLOT(flush_t, glFinish)();
    if ((buf == GL_FRONT || buf == GL_FRONT_LEFT) && on_nvidia()) after_front_flush();
}

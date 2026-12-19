/* DwmExtendFrameIntoClientArea that makes "sheet of glass" popups see-through.
 * Wine reports desktop composition as on (Windows 8.1+), so SOLIDWORKS draws its right-drag
 * mouse gesture wheel (slduiu.dll, swGestureTarget popup) the DWM way: it extends the frame
 * over the whole window (margins -1) and paints the parts meant to be transparent black.
 * Wine's DwmExtendFrameIntoClientArea is a stub, so the black stayed: a black square around
 * the wheel and a black hole in its middle. For a caption-less popup given margins of -1,
 * this makes the window layered with black as the colour key, which is what DWM glass shows
 * for black. Other windows and margins go to Wine's function unchanged.
 * shortcut: never undone when margins later shrink, and an anti-aliased edge drawn on black keeps
 * a dark fringe; upgrade if another SOLIDWORKS popup needs glass switched off again.
 * Injected into a private copy of dwmapi.dll by pe-inject.py. */
typedef void *HANDLE;
typedef unsigned int DWORD;
typedef int BOOL, HRESULT, LONG;
typedef struct { int left, right, top, bottom; } MARGINS;

typedef __attribute__((ms_abi)) HRESULT (*extend_t)(HANDLE, const MARGINS *);
typedef __attribute__((ms_abi)) LONG (*get_long_t)(HANDLE, int);
typedef __attribute__((ms_abi)) LONG (*set_long_t)(HANDLE, int, LONG);
typedef __attribute__((ms_abi)) BOOL (*set_layered_t)(HANDLE, DWORD, unsigned char, DWORD);
typedef __attribute__((ms_abi)) HANDLE (*module_t)(const unsigned short *);
typedef __attribute__((ms_abi)) void *(*proc_t)(HANDLE, const char *);

__attribute__((used)) const volatile int slot_DwmExtendFrameIntoClientArea = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_GetWindowLongW = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_GetModuleHandleW = 0x5a5a5a5a;
__attribute__((used)) const volatile int symslot_GetProcAddress = 0x5a5a5a5a;

#define SLOT(type, name) ((type)((const char *)&slot_##name + slot_##name))
#define SYMSLOT(type, name) ((type)((const char *)&symslot_##name + symslot_##name))
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define WS_POPUP 0x80000000
#define WS_CAPTION 0x00c00000
#define WS_EX_LAYERED 0x00080000
#define LWA_COLORKEY 1

__attribute__((ms_abi)) HRESULT DwmExtendFrameIntoClientArea_wrap(HANDLE hwnd, const MARGINS *m)
{
    static const unsigned short user32[] = { 'u','s','e','r','3','2','.','d','l','l',0 };
    static const char set_long_name[] = "SetWindowLongW", set_layered_name[] = "SetLayeredWindowAttributes";
    HRESULT hr = SLOT(extend_t, DwmExtendFrameIntoClientArea)(hwnd, m);
    get_long_t get_long = SYMSLOT(get_long_t, GetWindowLongW);
    proc_t proc = SYMSLOT(proc_t, GetProcAddress);
    set_long_t set_long;
    set_layered_t set_layered;
    HANDLE mod;
    LONG style, ex;

    if (hr || !hwnd || !m || m->left != -1 || m->right != -1 || m->top != -1 || m->bottom != -1) return hr;
    style = get_long(hwnd, GWL_STYLE);
    ex = get_long(hwnd, GWL_EXSTYLE);
    if (!((DWORD)style & WS_POPUP) || ((DWORD)style & WS_CAPTION) == WS_CAPTION || (ex & WS_EX_LAYERED)) return hr;
    if (!(mod = SYMSLOT(module_t, GetModuleHandleW)(user32))) return hr;
    set_long = (set_long_t)proc(mod, set_long_name);
    set_layered = (set_layered_t)proc(mod, set_layered_name);
    if (!set_long || !set_layered) return hr;
    set_long(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    set_layered(hwnd, 0, 255, LWA_COLORKEY);
    return hr;
}

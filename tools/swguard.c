/* swguard: a fault (access violation, uncaught C++ exception, ...) ends the command that caused it, not SOLIDWORKS.
 *
 * Everything a Windows program does for its user starts from a window message. swguard wraps the places where Wine
 * hands a message to the program:
 *   - DispatchMessageW/A (posted messages: clicks, keys, timers, COM calls from other processes). Their first
 *     instruction in Wine is an 8-byte no-op meant for this; in this process's memory it becomes a jump here.
 *   - the callback table Wine's window manager calls through (PEB KernelCallbackTable: window procedures of sent
 *     messages, hooks, ...), replaced by a table of wrappers.
 * Each wrapper is a frame with an exception handler. Windows asks the innermost handlers first, so an exception
 * SOLIDWORKS catches itself never gets here. One that nobody caught is unwound to the wrapper: C++ destructors run as
 * for any exception, the message counts as handled (result 0), and the program goes on with the next one. A fault
 * must stop at the innermost wrapper: unwinding past a callback would leave Wine's kernel stack out of step. Only a C++
 * or .NET exception goes on to the outermost DispatchMessage, because a catch in between may be waiting for it.
 *
 * What a fault left half-done in memory can't be known. So after one, as soon as no command is running, copies of all
 * documents with unsaved changes go to Documents\SOLIDWORKS Recovery\<time>\ (never over an existing file), and a
 * small window says so and advises a restart when it suits. The log there has the fault's module, offset and stack.
 *
 * A fault while the program closes, with its window already gone, would leave it running without one: then the program
 * ends after the copies.
 *
 * Outside a message (idle work, other threads) there is nothing to return to. The last-chance filter saves the copies
 * first. Then the GUI thread runs a plain message loop on top of the dead one, so that the user can still save and
 * close, and another thread ends alone. Heap corruption and __fastfail still end the program, after the copies.
 * When faults come faster than STORM in STORM_MS, containing doesn't help any more and they are let through.
 *
 * Linked into swtaskbar.dll, which SOLIDWORKS loads at startup on its GUI thread. SW_GUARD=0 leaves it out;
 * SW_GUARD=all also switches it on outside sldworks.exe. Test: tools/tests/guardtest.c. */
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <shlobj.h>
#include <stdint.h>
#include <float.h>
#include <malloc.h>
#include "swguard.h"

#define FRAMES 40
#define STORM 25
#define STORM_MS 10000
#define TIMER_SAVE 1
#define TIMER_FILTER 2
#define SAVE_DELAY 700          /* after the last fault */
#define SAVE_LATEST 60000       /* when a dialog stays open that long, save anyway */
#define WM_SAVE_NOW (WM_APP + 1)

struct fault
{
    EXCEPTION_RECORD rec;
    DWORD tid, nframes;
    UINT message;               /* 0: in a callback */
    WPARAM wparam;
    void *frames[FRAMES];
};

struct guard                    /* on the stack of the wrapper */
{
    ULONG_PTR depth;            /* of nested DispatchMessage calls, before this one */
    const MSG *msg;             /* NULL for a callback */
    LONG faulted;
    BOOL last;                  /* nobody further out would catch a C++ exception */
    struct fault f;
};

/* LRESULT guard_call(fn, a, b, struct guard *): fn(a, b) in a frame whose handler is guard_handler. A contained
 * fault comes back out of the call with g->faulted set. */
LRESULT guard_call(void *fn, const void *a, ULONG_PTR b, struct guard *g);
extern char guard_landing[];
__asm__(".text\n"
        ".p2align 4\n"
        ".globl guard_call\n"
        ".def guard_call; .scl 2; .type 32; .endef\n"
        ".seh_proc guard_call\n"
        "guard_call:\n"
        "\tsubq $0x38, %rsp\n"
        "\t.seh_stackalloc 0x38\n"
        "\t.seh_endprologue\n"
        "\tmovq %r9, 0x28(%rsp)\n"
        "\tmovq %rcx, %rax\n"
        "\tmovq %rdx, %rcx\n"
        "\tmovq %r8, %rdx\n"
        "\tcall *%rax\n"
        "\t.globl guard_landing\n"
        "guard_landing:\n"
        "\tnop\n"
        "\taddq $0x38, %rsp\n"
        "\tret\n"
        "\t.seh_handler guard_handler, @except, @unwind\n"
        "\t.seh_endproc\n");

static DWORD tls_depth = TLS_OUT_OF_INDEXES;
static DWORD gui_thread;
static HWND keeper, toast;      /* our windows on the GUI thread */
static volatile LONG contained, saving, let_through, closing;    /* closing: a fault cut the program's exit short */
static BOOL had_frame;          /* at the last TIMER_FILTER; a program hidden on purpose for longer is not closing */
static DWORD first_fault, last_fault;
static WCHAR toast_text[600];
static LPTOP_LEVEL_EXCEPTION_FILTER next_filter;
static WCHAR session[MAX_PATH]; /* the folder of the log and copies, made at the first fault */
static int copies, copy_failures;

/* ---- the log ---- */

static BOOL make_session(void)
{
    static LONG once;
    WCHAR docs[MAX_PATH], path[MAX_PATH + 64];
    SYSTEMTIME t;
    int i;

    if (session[0]) return TRUE;
    if (InterlockedExchange(&once, 1)) return FALSE;    /* another thread is at it */
    if (!GetEnvironmentVariableW(L"SW_GUARD_DIR", docs, MAX_PATH - 80) &&
        FAILED(SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, 0, docs))) lstrcpyW(docs, L"C:");
    if (lstrlenW(docs) > MAX_PATH - 80) lstrcpyW(docs, L"C:");
    lstrcatW(docs, L"\\SOLIDWORKS Recovery");
    CreateDirectoryW(docs, NULL);
    GetLocalTime(&t);
    for (i = 0; i < 100; i++)
    {
        int n = wsprintfW(path, L"%s\\%04d-%02d-%02d %02d.%02d.%02d", docs, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        if (i) wsprintfW(path + n, L" (%d)", i + 1);
        if (CreateDirectoryW(path, NULL)) { lstrcpyW(session, path); return TRUE; }
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    InterlockedExchange(&once, 0);
    return FALSE;
}

static void log_line(const WCHAR *line)
{
    WCHAR path[MAX_PATH + 32];
    char out[2048];
    HANDLE f;
    DWORD n;

    if (!make_session()) return;
    wsprintfW(path, L"%s\\faults.txt", session);
    f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    n = WideCharToMultiByte(CP_UTF8, 0, line, -1, out, sizeof(out) - 2, NULL, NULL);
    if (n) { out[n - 1] = '\r'; out[n] = '\n'; WriteFile(f, out, n + 1, &n, NULL); }
    CloseHandle(f);
}

static void describe(WCHAR *buf, void *addr)            /* buf: MAX_PATH + 40 */
{
    HMODULE mod = NULL;
    WCHAR path[MAX_PATH], *name;

    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, addr, &mod) &&
        GetModuleFileNameW(mod, path, MAX_PATH))
    {
        name = wcsrchr(path, '\\');
        wsprintfW(buf, L"%s+0x%x", name ? name + 1 : path, (UINT)((BYTE *)addr - (BYTE *)mod));
    }
    else wsprintfW(buf, L"0x%08x%08x", (UINT)((ULONG_PTR)addr >> 32), (UINT)(ULONG_PTR)addr);
}

static void log_fault(const struct fault *f, const WCHAR *what)
{
    WCHAR line[MAX_PATH + 300], where[MAX_PATH + 40];
    SYSTEMTIME t;
    DWORD i;
    static LONG logged;

    if (InterlockedIncrement(&logged) > 200) return;
    GetLocalTime(&t);
    describe(where, f->rec.ExceptionAddress);
    wsprintfW(line, L"%02d:%02d:%02d %s: exception 0x%08x at %s, thread %u%s", t.wHour, t.wMinute, t.wSecond, what,
              f->rec.ExceptionCode, where, f->tid, f->tid == gui_thread ? L" (main)" : L"");
    if (f->rec.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && f->rec.NumberParameters >= 2)
        wsprintfW(line + lstrlenW(line), L", %s 0x%08x%08x", f->rec.ExceptionInformation[0] == 1 ? L"writing" :
                  f->rec.ExceptionInformation[0] == 8 ? L"executing" : L"reading",
                  (UINT)(f->rec.ExceptionInformation[1] >> 32), (UINT)f->rec.ExceptionInformation[1]);
    if (f->message) wsprintfW(line + lstrlenW(line), L", message 0x%x/0x%x", f->message, (UINT)f->wparam);
    log_line(line);
    for (i = 0; i < f->nframes; i++)
    {
        describe(where, f->frames[i]);
        wsprintfW(line, L"    %s", where);
        log_line(line);
    }
}

static void walk(struct fault *f, const CONTEXT *start)
{
    CONTEXT c = *start;
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();

    for (f->nframes = 0; f->nframes < FRAMES && c.Rip; )
    {
        RUNTIME_FUNCTION *rf;
        ULONG64 base = 0, frame, sp = c.Rsp;
        void *data;

        if (sp < (ULONG64)tib->StackLimit || sp > (ULONG64)tib->StackBase - 8 || (sp & 7)) break;
        f->frames[f->nframes++] = (void *)c.Rip;
        if ((rf = RtlLookupFunctionEntry(c.Rip, &base, NULL)))
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, rf, &c, &data, &frame, NULL);
        else
        {
            c.Rip = *(ULONG64 *)sp;
            c.Rsp = sp + 8;
        }
        if (c.Rsp <= sp) break;
    }
}

/* ---- which exceptions ---- */

static BOOL containable(const EXCEPTION_RECORD *rec)
{
    switch (rec->ExceptionCode)
    {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_IN_PAGE_ERROR: case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION: case EXCEPTION_DATATYPE_MISALIGNMENT: case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_INT_OVERFLOW: case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_FLT_DENORMAL_OPERAND: case EXCEPTION_FLT_DIVIDE_BY_ZERO: case EXCEPTION_FLT_INEXACT_RESULT:
    case EXCEPTION_FLT_INVALID_OPERATION: case EXCEPTION_FLT_OVERFLOW: case EXCEPTION_FLT_STACK_CHECK:
    case EXCEPTION_FLT_UNDERFLOW: case (DWORD)STATUS_NO_MEMORY:
    case 0xe06d7363:            /* C++ throw */
    case 0xe0434352:            /* .NET, from an add-in */
        return TRUE;
    }
    return FALSE;               /* heap corruption, __fastfail, breakpoints */
}

/* thrown on purpose: whoever is meant to catch it may be further out, past a nested message loop */
static BOOL thrown(const EXCEPTION_RECORD *rec) { return rec->ExceptionCode == 0xe06d7363 || rec->ExceptionCode == 0xe0434352; }

/* too many at once: the program can't go on, and containing would keep it spinning */
static BOOL storm(void)
{
    static LONG count;
    static DWORD since;
    DWORD now = GetTickCount();

    if (let_through) return TRUE;
    if (now - since > STORM_MS) { since = now; count = 0; }
    if (InterlockedIncrement(&count) <= STORM) return FALSE;
    InterlockedExchange(&let_through, 1);
    return TRUE;
}

/* guard_call's handler: rec went past every handler inside the call */
EXCEPTION_DISPOSITION guard_handler(EXCEPTION_RECORD *rec, void *frame, CONTEXT *context, DISPATCHER_CONTEXT *dc)
{
    struct guard *g = *(struct guard **)((BYTE *)frame + 0x28);
    CONTEXT scratch;

    if (rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
    {
        if (g->msg) TlsSetValue(tls_depth, (void *)g->depth);   /* someone further out took it */
        return ExceptionContinueSearch;
    }
    /* a callback always contains: Wine would drop the exception itself, without a word */
    if (!containable(rec) || (thrown(rec) && !g->last) || (storm() && g->msg)) return ExceptionContinueSearch;
    g->faulted = 1;
    g->f.rec = *rec;
    if (rec->ExceptionCode != EXCEPTION_STACK_OVERFLOW) walk(&g->f, context);
    RtlUnwindEx(frame, guard_landing, rec, NULL, &scratch, dc->HistoryTable);
    return ExceptionContinueSearch;     /* not reached */
}

/* Handling a stack overflow takes stack. Wine commits the main thread's whole stack at the start, with the guard page at
 * the very end, where too little is left to handle anything and the program just ended. Put the guard page higher up. */
#define STACK_ROOM 0x10000
static void arm_stack(void)
{
    BYTE *start = *(BYTE **)((BYTE *)NtCurrentTeb() + 0x1478), *guard = start + 0x2000 + STACK_ROOM;   /* TEB DeallocationStack */
    MEMORY_BASIC_INFORMATION m;
    ULONG room = STACK_ROOM;
    DWORD old;

    SetThreadStackGuarantee(&room);
    if (VirtualQuery(guard, &m, sizeof(m)) && m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE && (BYTE *)&old > guard + STACK_ROOM)
        VirtualProtect(guard, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
}

/* is there a window the user sees as the program: with its own caption and maximize button, and no owner? */
static BOOL CALLBACK not_frame(HWND hwnd, LPARAM lp)
{
    return !IsWindowVisible(hwnd) || (GetWindowLongW(hwnd, GWL_STYLE) & (WS_CHILD | WS_OVERLAPPEDWINDOW)) != WS_OVERLAPPEDWINDOW ||
           GetWindow(hwnd, GW_OWNER);
}
static BOOL has_frame(void) { return !EnumThreadWindows(gui_thread, not_frame, 0); }

/* back in the wrapper, on a sound stack */
static void note_fault(struct guard *g)
{
    if (g->f.rec.ExceptionCode == EXCEPTION_STACK_OVERFLOW)
    {
        if (GetCurrentThreadId() == gui_thread) arm_stack(); else _resetstkoflw();
    }
    _clearfp();
    g->f.tid = GetCurrentThreadId();
    last_fault = GetTickCount();
    if (!InterlockedExchangeAdd(&contained, 1)) first_fault = last_fault;
    log_fault(&g->f, saving ? L"contained, while saving copies" : L"contained");
    if (had_frame && g->f.tid == gui_thread && !has_frame()) closing = 1;
    if (!saving && keeper) SetTimer(keeper, TIMER_SAVE, SAVE_DELAY, NULL);
}

/* ---- the wrappers ---- */

/* the parameters of the window procedure callback start like this in every Wine so far */
struct winproc { void *func; HWND hwnd; UINT msg; WPARAM wparam; };

static BOOL is_message(const void *args, ULONG size)
{
    const struct winproc *p = args;
    return size >= sizeof(*p) && IsWindow(p->hwnd) && p->msg < 0x10000;
}

/* Wine sends WM_PAINT until the window says it has painted */
static void painted(HWND hwnd)
{
    PAINTSTRUCT ps;
    if (BeginPaint(hwnd, &ps)) EndPaint(hwnd, &ps);
}

static LRESULT dispatch(void *fn, const MSG *msg)
{
    struct guard g;
    LRESULT r;

    g.depth = (ULONG_PTR)TlsGetValue(tls_depth);
    g.msg = msg;
    g.last = !g.depth;
    g.faulted = 0;
    g.f.message = 0;
    g.f.nframes = 0;
    TlsSetValue(tls_depth, (void *)(g.depth + 1));
    r = guard_call(fn, msg, 0, &g);
    if (g.faulted)
    {
        g.f.message = msg->message;
        g.f.wparam = msg->wParam;
        note_fault(&g);
        if (msg->message == WM_PAINT) painted(msg->hwnd);
        r = 0;
    }
    if (TlsGetValue(tls_depth) != (void *)g.depth)
    {
        DWORD err = GetLastError();
        TlsSetValue(tls_depth, (void *)g.depth);
        SetLastError(err);
    }
    return r;
}

static void *orig_dispatch_w, *orig_dispatch_a;
static LRESULT WINAPI dispatch_w(const MSG *msg) { return dispatch(orig_dispatch_w, msg); }
static LRESULT WINAPI dispatch_a(const MSG *msg) { return dispatch(orig_dispatch_a, msg); }

/* NTSTATUS callback(args, size); most leave through NtCallbackReturn, so nothing here may depend on coming back */
static NTSTATUS callback(void *args, ULONG size, void *fn)
{
    struct guard g;
    NTSTATUS status;

    g.msg = NULL;
    g.last = FALSE;
    g.faulted = 0;
    g.f.message = 0;
    g.f.nframes = 0;
    status = guard_call(fn, args, size, &g);
    if (g.faulted)
    {
        const struct winproc *p = is_message(args, size) ? args : NULL;
        if (p) { g.f.message = p->msg; g.f.wparam = p->wparam; }
        note_fault(&g);
        if (p && p->msg == WM_PAINT) painted(p->hwnd);
        status = 0;             /* no result: Wine takes 0 */
    }
    return status;
}

static BOOL inside(HMODULE mod, const void *p)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)mod + ((IMAGE_DOS_HEADER *)mod)->e_lfanew);
    return (BYTE *)p >= (BYTE *)mod && (BYTE *)p < (BYTE *)mod + nt->OptionalHeader.SizeOfImage;
}

#define MAX_CALLBACKS 128
static BOOL wrap_callbacks(HMODULE user32)
{
    void ***slot = (void ***)(*(BYTE **)((BYTE *)NtCurrentTeb() + 0x60) + 0x58);      /* PEB KernelCallbackTable */
    void **old = *slot, **table;
    BYTE *code;
    DWORD prot;
    int i, n;

    if (!old || !inside(user32, old)) return FALSE;
    for (n = 0; n < MAX_CALLBACKS && inside(user32, old + n) && old[n] && inside(user32, old[n]); n++) ;
    if (!n || !(code = VirtualAlloc(NULL, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))) return FALSE;
    table = (void **)(code + 0x1000);
    for (i = 0; i < MAX_CALLBACKS; i++) table[i] = i < n ? code + i * 32 : NULL;
    for (i = 0; i < n; i++)
    {
        BYTE *p = code + i * 32;
        void *target = callback;
        p[0] = 0x49; p[1] = 0xb8; memcpy(p + 2, &old[i], 8);            /* mov r8, the original */
        p[10] = 0x48; p[11] = 0xb8; memcpy(p + 12, &target, 8);         /* mov rax, callback */
        p[20] = 0xff; p[21] = 0xe0;                                     /* jmp rax */
    }
    if (!VirtualProtect(code, 0x1000, PAGE_EXECUTE_READ, &prot)) return FALSE;
    FlushInstructionCache(GetCurrentProcess(), code, 0x1000);
    InterlockedExchangePointer((void **)slot, table);
    return TRUE;
}

/* the 8-byte no-op Wine puts in front of functions meant to be patched: lea rsp, [rsp + 0] */
static const BYTE hotpatch[8] = { 0x48, 0x8d, 0xa4, 0x24, 0, 0, 0, 0 };

static BYTE *near_page(BYTE *to)
{
    BYTE *p = (BYTE *)((ULONG_PTR)to & ~(ULONG_PTR)0xffff), *q;
    int i;
    for (i = 1; i < 0x7000; i++)
    {
        if ((q = VirtualAlloc(p + (ULONG_PTR)i * 0x10000, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))) return q;
        if ((ULONG_PTR)p > (ULONG_PTR)i * 0x10000 &&
            (q = VirtualAlloc(p - (ULONG_PTR)i * 0x10000, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))) return q;
    }
    return NULL;
}

static BOOL wrap_dispatch(HMODULE user32)
{
    struct { const char *name; void *mine; void **orig; } fn[] = {
        { "DispatchMessageW", dispatch_w, &orig_dispatch_w }, { "DispatchMessageA", dispatch_a, &orig_dispatch_a } };
    BYTE *at[2], *page;
    DWORD old;
    int i;

    for (i = 0; i < 2; i++)
        if (!(at[i] = (BYTE *)GetProcAddress(user32, fn[i].name)) || ((ULONG_PTR)at[i] & 7) || memcmp(at[i], hotpatch, 8)) return FALSE;
    if (!(page = near_page(at[0]))) return FALSE;
    for (i = 0; i < 2; i++)
    {
        BYTE *p = page + i * 16;
        p[0] = 0xff; p[1] = 0x25; memset(p + 2, 0, 4); memcpy(p + 6, &fn[i].mine, 8);          /* jmp [rip + 0] */
    }
    if (!VirtualProtect(page, 0x1000, PAGE_EXECUTE_READ, &old)) return FALSE;
    for (i = 0; i < 2; i++)
    {
        INT64 rel = (page + i * 16) - (at[i] + 5);
        BYTE jump[8] = { 0xe9, 0, 0, 0, 0, 0xcc, 0xcc, 0xcc };
        LONG64 v;
        if (rel != (INT32)rel) return FALSE;
        memcpy(jump + 1, &rel, 4);
        memcpy(&v, jump, 8);
        *fn[i].orig = at[i] + 8;
        if (!VirtualProtect(at[i], 8, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
        InterlockedExchange64((LONG64 *)at[i], v);
        VirtualProtect(at[i], 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at[i], 8);
    }
    return TRUE;
}

/* ---- copies of unsaved documents, through SOLIDWORKS' own API ---- */

static HRESULT ask(IDispatch *obj, const WCHAR *name, WORD how, VARIANT *res, VARIANT *args, int n)     /* args last first */
{
    DISPID id;
    DISPPARAMS p = { args, NULL, n, 0 };
    HRESULT hr;

    VariantInit(res);
    if (FAILED(hr = IDispatch_GetIDsOfNames(obj, &IID_NULL, (WCHAR **)&name, 1, LOCALE_USER_DEFAULT, &id))) return hr;
    return IDispatch_Invoke(obj, id, &IID_NULL, LOCALE_USER_DEFAULT, how, &p, res, NULL, NULL);
}
#define READ (DISPATCH_METHOD | DISPATCH_PROPERTYGET)

static LONG ask_int(IDispatch *obj, const WCHAR *name, LONG otherwise)
{
    VARIANT v;
    LONG r = otherwise;
    if (SUCCEEDED(ask(obj, name, READ, &v, NULL, 0)) && SUCCEEDED(VariantChangeType(&v, &v, 0, VT_I4))) r = V_I4(&v);
    VariantClear(&v);
    return r;
}

static void ask_str(IDispatch *obj, const WCHAR *name, WCHAR *buf, int len)
{
    VARIANT v;
    buf[0] = 0;
    if (SUCCEEDED(ask(obj, name, READ, &v, NULL, 0)) && V_VT(&v) == VT_BSTR && V_BSTR(&v)) lstrcpynW(buf, V_BSTR(&v), len);
    VariantClear(&v);
}

static BOOL copy_document(IDispatch *doc)
{
    static const WCHAR *ext[] = { L"", L".SLDPRT", L".SLDASM", L".SLDDRW" };
    WCHAR title[MAX_PATH], path[MAX_PATH], from[MAX_PATH], to[2 * MAX_PATH + 40], line[4 * MAX_PATH], *name, *p, *dot;
    VARIANT v, args[6], ok;
    LONG type = ask_int(doc, L"GetType", 0), errors = 0, warnings = 0;
    HRESULT hr;
    int i;

    if (type < 1 || type > 3) return TRUE;                      /* not a document SOLIDWORKS saves */
    ask_str(doc, L"GetPathName", path, MAX_PATH);
    ask_str(doc, L"GetTitle", title, MAX_PATH);
    lstrcpyW(from, path[0] ? path : title);
    if ((name = wcsrchr(path, '\\'))) name++;
    else name = title;
    for (p = name; *p; p++) if (wcschr(L"<>:\"/\\|?*", *p) || *p < 32) *p = '_';
    if ((dot = wcsrchr(name, '.')) && !lstrcmpiW(dot, ext[type])) *dot = 0;
    if (lstrlenW(name) > 100) name[100] = 0;
    for (i = 0; i < 100; i++)                                   /* two documents may have the same name */
    {
        /* SOLIDWORKS doesn't open two documents of one name: the copy must open beside the original */
        int n = wsprintfW(to, L"%s\\%s - recovery", session, name);
        if (i) n += wsprintfW(to + n, L" (%d)", i + 1);
        lstrcpyW(to + n, ext[type]);
        if (GetFileAttributesW(to) == INVALID_FILE_ATTRIBUTES) break;
    }
    if (FAILED(hr = ask(doc, L"Extension", READ, &v, NULL, 0)) || V_VT(&v) != VT_DISPATCH || !V_DISPATCH(&v))
    {
        VariantClear(&v);
        wsprintfW(line, L"could not copy %s: 0x%08x", from, hr);
        log_line(line);
        return FALSE;
    }
    /* IModelDocExtension::SaveAs(Name, Version, Options, ExportData, Errors, Warnings): options silent (1) + copy (2) */
    V_VT(&args[5]) = VT_BSTR; V_BSTR(&args[5]) = SysAllocString(to);
    V_VT(&args[4]) = VT_I4; V_I4(&args[4]) = 0;
    V_VT(&args[3]) = VT_I4; V_I4(&args[3]) = 1 | 2;
    V_VT(&args[2]) = VT_DISPATCH; V_DISPATCH(&args[2]) = NULL;
    V_VT(&args[1]) = VT_BYREF | VT_I4; V_I4REF(&args[1]) = &errors;
    V_VT(&args[0]) = VT_BYREF | VT_I4; V_I4REF(&args[0]) = &warnings;
    hr = ask(V_DISPATCH(&v), L"SaveAs", DISPATCH_METHOD, &ok, args, 6);
    SysFreeString(V_BSTR(&args[5]));
    VariantClear(&v);
    if (SUCCEEDED(hr) && V_VT(&ok) == VT_BOOL && V_BOOL(&ok) && GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES)
    {
        wsprintfW(line, L"copied %s to %s", from, to);
        log_line(line);
        if (!ask_int(doc, L"GetSaveFlag", 1))           /* closing the document must still ask */
        {
            ask(doc, L"SetSaveFlag", DISPATCH_METHOD, &v, NULL, 0);
            VariantClear(&v);
        }
        return TRUE;
    }
    wsprintfW(line, L"could not copy %s: 0x%08x, errors 0x%x, warnings 0x%x", from, hr, errors, warnings);
    log_line(line);
    return FALSE;
}

/* the walk over the documents, in a frame of its own: a document that faults doesn't cost the others their copy */
static NTSTATUS copy_one(void *doc, ULONG index)
{
    if (!ask_int(doc, L"GetSaveFlag", 1)) return 0;
    if (copy_document(doc)) copies++; else copy_failures++;
    return 0;
}

static NTSTATUS copy_all(void *arg, ULONG size)
{
    IUnknown *unk;
    IDispatch *app = NULL;
    VARIANT v;
    CLSID clsid;
    HRESULT hr;

    if (FAILED(hr = CLSIDFromProgID(L"SldWorks.Application", &clsid)) || FAILED(hr = GetActiveObject(&clsid, NULL, &unk))) goto failed;
    hr = IUnknown_QueryInterface(unk, &IID_IDispatch, (void **)&app);
    IUnknown_Release(unk);
    if (FAILED(hr)) goto failed;
    if (ask_int(app, L"GetProcessID", GetCurrentProcessId()) != (LONG)GetCurrentProcessId())
    {
        IDispatch_Release(app);
        hr = E_ACCESSDENIED;    /* another SOLIDWORKS */
        goto failed;
    }
    if (SUCCEEDED(ask(app, L"GetDocuments", READ, &v, NULL, 0)) && (V_VT(&v) & VT_ARRAY) && V_ARRAY(&v))
    {
        LONG i, lo = 0, hi = -1;
        VARTYPE vt = V_VT(&v) & VT_TYPEMASK;
        SafeArrayGetLBound(V_ARRAY(&v), 1, &lo);
        SafeArrayGetUBound(V_ARRAY(&v), 1, &hi);
        for (i = lo; i <= hi; i++)
        {
            VARIANT e;
            struct guard g;
            g.faulted = 0;
            VariantInit(&e);
            if (vt == VT_VARIANT) SafeArrayGetElement(V_ARRAY(&v), &i, &e);
            else if (vt == VT_DISPATCH && SUCCEEDED(SafeArrayGetElement(V_ARRAY(&v), &i, &V_DISPATCH(&e)))) V_VT(&e) = VT_DISPATCH;
            if (V_VT(&e) == VT_DISPATCH && V_DISPATCH(&e))
            {
                g.msg = NULL; g.last = TRUE; g.faulted = 0; g.f.message = 0; g.f.nframes = 0;
                guard_call(copy_one, V_DISPATCH(&e), i, &g);
                if (g.faulted) { copy_failures++; note_fault(&g); }
            }
            if (!g.faulted) VariantClear(&e);
        }
    }
    VariantClear(&v);
    IDispatch_Release(app);
    return 0;
failed:
    {
        WCHAR line[100];
        wsprintfW(line, L"no copies: SOLIDWORKS' API is not there (0x%08x)", hr);
        log_line(line);
        copy_failures++;
    }
    return 0;
}

static LRESULT CALLBACK toast_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps;
        RECT r;
        HDC dc = BeginPaint(hwnd, &ps);
        HFONT font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"), old = SelectObject(dc, font);
        GetClientRect(hwnd, &r);
        InflateRect(&r, -14, -12);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, toast_text, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
        DeleteObject(SelectObject(dc, old));
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_LBUTTONUP) { DestroyWindow(hwnd); return 0; }
    if (msg == WM_DESTROY) toast = NULL;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void show_toast(const WCHAR *what)
{
    static const WCHAR cls[] = L"swguardToast";
    WNDCLASSW wc = { 0 };
    RECT area, text = { 0, 0, 440 - 2 * 14 - 2, 0 };
    HFONT font, old;
    HDC dc;
    int height;
    WCHAR saved[MAX_PATH + 120];

    if (copies) wsprintfW(saved, L"%d unsaved document%s copied to\n%s\n", copies, copies == 1 ? L" was" : L"s were", session);
    else if (!copy_failures) lstrcpyW(saved, L"There was no unsaved work.\n");
    else saved[0] = 0;
    if (copy_failures) lstrcatW(saved, L"Not everything could be copied: save your work now under a new name.\n");
    wsprintfW(toast_text, L"%s\n\n%s\nCheck the model before you save over your file, and restart SOLIDWORKS when it suits you. Click to close.", what, saved);
    if (toast) DestroyWindow(toast);
    wc.lpfnWndProc = toast_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (WCHAR *)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_INFOBK + 1);
    wc.lpszClassName = cls;
    RegisterClassW(&wc);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    dc = GetDC(NULL);
    font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    old = SelectObject(dc, font);
    DrawTextW(dc, toast_text, -1, &text, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
    DeleteObject(SelectObject(dc, old));
    ReleaseDC(NULL, dc);
    height = text.bottom + 2 * 12 + 2;
    toast = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls, L"SOLIDWORKS: a command failed", WS_POPUP | WS_BORDER,
                            area.right - 460, area.bottom - 20 - height, 440, height, NULL, NULL, wc.hInstance, NULL);
    if (toast) ShowWindow(toast, SW_SHOWNOACTIVATE);
}

static void save_copies(const WCHAR *what)
{
    struct guard g;

    if (InterlockedExchange(&saving, 1)) return;
    copies = copy_failures = 0;
    g.msg = NULL; g.last = TRUE; g.faulted = 0; g.f.message = 0; g.f.nframes = 0;
    guard_call(copy_all, NULL, 0, &g);
    if (g.faulted) { copy_failures++; note_fault(&g); }
    if (what) show_toast(what);
    InterlockedExchange(&saving, 0);
}

/* the program's main window stays disabled when the command that disabled it is gone */
static BOOL CALLBACK enable_frame(HWND hwnd, LPARAM lp)
{
    HWND popup;
    if (!IsWindowVisible(hwnd) || IsWindowEnabled(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    popup = GetWindow(hwnd, GW_ENABLEDPOPUP);
    if (!popup || popup == hwnd || !IsWindowVisible(popup)) EnableWindow(hwnd, TRUE);
    return TRUE;
}

static LONG WINAPI last_chance(EXCEPTION_POINTERS *info);

static LRESULT CALLBACK keeper_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_TIMER && wp == TIMER_SAVE)
    {
        /* depth 1: only the message loop itself is running, no command and no dialog */
        if ((ULONG_PTR)TlsGetValue(tls_depth) > 1 && GetTickCount() - first_fault < SAVE_LATEST) return 0;
        KillTimer(hwnd, wp);
        if ((ULONG_PTR)TlsGetValue(tls_depth) <= 1) EnumThreadWindows(GetCurrentThreadId(), enable_frame, 0);
        first_fault = GetTickCount();
        if (closing && !has_frame())
        {
            save_copies(NULL);
            log_line(L"SOLIDWORKS was closing and its window is gone: the program ends");
            TerminateProcess(GetCurrentProcess(), 0);
        }
        save_copies(L"A SOLIDWORKS command failed. The command was stopped and SOLIDWORKS kept running.");
        return 0;
    }
    if (msg == WM_TIMER && wp == TIMER_FILTER)      /* the program or its runtime may set its own later */
    {
        LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(last_chance);
        if (prev != last_chance) next_filter = prev;
        had_frame = has_frame();
        return 0;
    }
    if (msg == WM_SAVE_NOW)
    {
        save_copies(L"Part of SOLIDWORKS failed in the background.");
        return 1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- outside a message ---- */

static LONG WINAPI last_chance(EXCEPTION_POINTERS *info)
{
    static struct fault f;      /* one at a time, not on a stack that may be full */
    static volatile LONG busy;
    DWORD_PTR done = 0;
    BOOL go_on = containable(info->ExceptionRecord) && !storm();

    if (InterlockedExchange(&busy, 1))      /* during another thread's, or a fault in here */
        return next_filter ? next_filter(info) : EXCEPTION_CONTINUE_SEARCH;
    f.rec = *info->ExceptionRecord;
    f.tid = GetCurrentThreadId();
    f.nframes = 0;
    f.message = 0;
    if (f.rec.ExceptionCode != EXCEPTION_STACK_OVERFLOW) walk(&f, info->ContextRecord);
    log_fault(&f, L"not in a command");
    if (f.tid == gui_thread)
    {
        save_copies(go_on ? L"SOLIDWORKS failed between two commands. It can still save, but close it soon: toolbars and shortcuts may not react."
                          : L"SOLIDWORKS failed and has to close.");
        if (go_on)
        {
            MSG msg;
            InterlockedExchange(&busy, 0);
            TlsSetValue(tls_depth, NULL);
            log_line(L"going on in a plain message loop");
            while (GetMessageW(&msg, NULL, 0, 0) > 0)
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            log_line(L"closed");
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }
    else if (keeper)
    {
        SendMessageTimeoutW(keeper, WM_SAVE_NOW, 0, 0, SMTO_NORMAL, 60000, &done);
        if (!done) log_line(L"the main thread did not answer: no copies");
        if (go_on && done)
        {
            log_line(L"this thread ends, the program goes on");
            InterlockedExchange(&busy, 0);
            ExitThread(1);
        }
    }
    log_line(L"the program ends");
    InterlockedExchange(&busy, 0);
    return next_filter ? next_filter(info) : EXCEPTION_CONTINUE_SEARCH;
}

int guard_install(void)
{
    WCHAR env[8], exe[MAX_PATH], *name;
    WNDCLASSW wc = { 0 };
    HMODULE user32 = GetModuleHandleW(L"user32.dll"), self;
    DWORD n = GetEnvironmentVariableW(L"SW_GUARD", env, ARRAYSIZE(env));


    if (keeper || !user32 || (n == 1 && env[0] == '0')) return 0;
    if (n != 3 || lstrcmpiW(env, L"all"))
    {
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        name = wcsrchr(exe, '\\');
        if (lstrcmpiW(name ? name + 1 : exe, L"sldworks.exe")) return 0;
    }
    /* never unloaded: the patched functions point here */
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (WCHAR *)guard_install, &self);
    if ((tls_depth = TlsAlloc()) == TLS_OUT_OF_INDEXES) return 0;
    gui_thread = GetCurrentThreadId();
    arm_stack();
    wc.lpfnWndProc = keeper_proc;
    wc.hInstance = self;
    wc.lpszClassName = L"swguardKeeper";
    RegisterClassW(&wc);
    if (!(keeper = CreateWindowExW(0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, self, NULL))) return 0;
    /* callbacks first: a fault in one must never unwind to a DispatchMessage further out */
    if (!wrap_callbacks(user32) || !wrap_dispatch(user32))
    {
        OutputDebugStringA("swguard: this Wine's user32.dll is laid out differently; faults are not contained\n");
        /* the copies on a crash still work */
    }
    next_filter = SetUnhandledExceptionFilter(last_chance);
    SetTimer(keeper, TIMER_FILTER, 2000, NULL);
    return orig_dispatch_a != NULL;
}

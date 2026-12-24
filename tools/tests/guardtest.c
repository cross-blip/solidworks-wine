/* Tests swguard.c in a stand-in for SOLIDWORKS: a program with a message loop, a "SldWorks.Application" object in the
 * running object table and three documents, two of them unsaved. It faults in every way swguard is made for.
 *
 *   guardtest.exe              run every case in its own process: one line each, exit code = failures
 *   guardtest.exe CASE         one case (exit code 0 = as expected)
 * Run it through sw-wine or any Wine: the class it registers lives in HKCU, or HKLM where Wine wants it there, so use
 * a scratch prefix, never SOLIDWORKS' own. Copies go to %TEMP%\guardtest. */
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <stdio.h>
#include <string.h>
#include "../swguard.h"

static const char *mode;
static HWND frame, child;
static int copies_during, saves, after_nested, clean;       /* clean: document 1 lost its unsaved state */
static char dir[MAX_PATH];

static int is(const char *m) { return !strcmp(mode, m); }
static __attribute__((noinline)) void boom(void) { *(volatile int *)0x10 = 1; }
static __attribute__((noinline)) int deep(int n) { volatile char b[4096]; b[0] = n; return deep(n + 1) + b[0]; }

/* a program's own __try/__except around fn() */
int own_try(void (*fn)(void));
extern char own_landing[];
__asm__(".text\n.p2align 4\n.globl own_try\n.def own_try; .scl 2; .type 32; .endef\n.seh_proc own_try\nown_try:\n"
        "\tsubq $0x28, %rsp\n\t.seh_stackalloc 0x28\n\t.seh_endprologue\n\tcall *%rcx\n\tnop\n\txorl %eax, %eax\n"
        "\t.globl own_landing\nown_landing:\n\taddq $0x28, %rsp\n\tret\n"
        "\t.seh_handler own_handler, @except\n\t.seh_endproc\n");
EXCEPTION_DISPOSITION own_handler(EXCEPTION_RECORD *rec, void *f, CONTEXT *c, DISPATCHER_CONTEXT *dc)
{
    CONTEXT s;
    if (!(rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))) RtlUnwindEx(f, own_landing, rec, (void *)42, &s, dc->HistoryTable);
    return ExceptionContinueSearch;
}

/* ---- the API ---- */

struct obj { IDispatch iface; int doc; };      /* 0: application, 1-3: documents, 11-13: their extensions */
static const char *names[] = { "", "GetProcessID", "GetDocuments", "GetType", "GetPathName", "GetTitle", "GetSaveFlag", "Extension", "SaveAs", "Boom", "Fine", "SetSaveFlag" };
static const IDispatchVtbl vtbl;
static struct obj objs[14];

static HRESULT WINAPI o_qi(IDispatch *o, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IDispatch)) { *out = o; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI o_ref(IDispatch *o) { return 2; }
static HRESULT WINAPI o_ti(IDispatch *o, UINT *n) { *n = 0; return S_OK; }
static HRESULT WINAPI o_gti(IDispatch *o, UINT i, LCID l, ITypeInfo **t) { *t = NULL; return E_NOTIMPL; }
static HRESULT WINAPI o_ids(IDispatch *o, REFIID r, OLECHAR **n, UINT c, LCID l, DISPID *id)
{
    char a[64];
    int i;
    WideCharToMultiByte(CP_ACP, 0, n[0], -1, a, 64, NULL, NULL);
    for (i = 1; i < (int)ARRAYSIZE(names); i++) if (!strcmp(a, names[i])) { *id = i; return S_OK; }
    return DISP_E_UNKNOWNNAME;
}
static HRESULT WINAPI o_invoke(IDispatch *o, DISPID id, REFIID r, LCID l, WORD how, DISPPARAMS *p, VARIANT *res, EXCEPINFO *e, UINT *err)
{
    int doc = ((struct obj *)o)->doc;
    VARIANT dummy;

    if (!res) res = &dummy;
    VariantInit(res);
    if (id == 1) { V_VT(res) = VT_I4; V_I4(res) = GetCurrentProcessId(); }
    else if (id == 2)
    {
        SAFEARRAY *a = SafeArrayCreateVector(is("com") ? VT_VARIANT : VT_DISPATCH, 0, 3);
        LONG i;
        for (i = 0; i < 3; i++)
        {
            VARIANT v;
            V_VT(&v) = VT_DISPATCH; V_DISPATCH(&v) = &objs[i + 1].iface;
            SafeArrayPutElement(a, &i, is("com") ? (void *)&v : (void *)V_DISPATCH(&v));
        }
        V_VT(res) = VT_ARRAY | (is("com") ? VT_VARIANT : VT_DISPATCH); V_ARRAY(res) = a;
    }
    else if (id == 3) { V_VT(res) = VT_I4; V_I4(res) = doc == 3 ? 2 : 1; }
    /* 1: saved before, changed. 2: saved, unchanged. 3: a new assembly, never saved */
    else if (id == 4) { V_VT(res) = VT_BSTR; V_BSTR(res) = SysAllocString(doc == 1 ? L"C:\\parts\\bolt.sldprt" : doc == 2 ? L"C:\\parts\\nut.sldprt" : L""); }
    else if (id == 5) { V_VT(res) = VT_BSTR; V_BSTR(res) = SysAllocString(doc == 1 ? L"bolt.sldprt" : doc == 2 ? L"nut" : L"Assem1"); }
    else if (id == 6) { V_VT(res) = VT_BOOL; V_BOOL(res) = doc == 2 || (doc == 1 && clean) ? VARIANT_FALSE : VARIANT_TRUE; }
    else if (id == 7) { V_VT(res) = VT_DISPATCH; V_DISPATCH(res) = &objs[doc + 10].iface; }
    else if (id == 8)
    {
        HANDLE f;
        if (is("copyfault") && doc == 11) boom();
        V_VT(res) = VT_BOOL; V_BOOL(res) = VARIANT_FALSE;
        if (p->cArgs != 6 || V_I4(&p->rgvarg[3]) != 3 || V_VT(&p->rgvarg[2]) != VT_DISPATCH) return E_INVALIDARG;
        f = CreateFileW(V_BSTR(&p->rgvarg[5]), GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); V_BOOL(res) = VARIANT_TRUE; saves++; if (doc == 11) clean = 1; }
    }
    else if (id == 11) clean = 0;
    else if (id == 9) boom();
    else if (id == 10) { V_VT(res) = VT_I4; V_I4(res) = 5; }
    else return DISP_E_MEMBERNOTFOUND;
    return S_OK;
}
static const IDispatchVtbl vtbl = { o_qi, o_ref, o_ref, o_ti, o_gti, o_ids, o_invoke };

/* another process calls the API */
static int client(void)
{
    static const WCHAR *what[] = { L"Fine", L"Boom", L"Fine" };
    IUnknown *unk;
    IDispatch *app;
    CLSID clsid;
    HRESULT hr[3];
    VARIANT v;
    int i;

    CoInitialize(NULL);
    CLSIDFromProgID(L"SldWorks.Application", &clsid);
    if (FAILED(GetActiveObject(&clsid, NULL, &unk)) || FAILED(IUnknown_QueryInterface(unk, &IID_IDispatch, (void **)&app))) return 50;
    for (i = 0; i < 3; i++)
    {
        DISPPARAMS p = { 0 };
        DISPID id;
        VariantInit(&v);
        if (FAILED(hr[i] = IDispatch_GetIDsOfNames(app, &IID_NULL, (WCHAR **)&what[i], 1, 0, &id))) continue;
        hr[i] = IDispatch_Invoke(app, id, &IID_NULL, 0, DISPATCH_METHOD, &p, &v, NULL, NULL);
    }
    printf("  client: %08lx %08lx %08lx\n", hr[0], hr[1], hr[2]);
    return hr[0] == S_OK && FAILED(hr[1]) && hr[2] == S_OK && V_VT(&v) == VT_I4 && V_I4(&v) == 5 ? 0 : 51;
}

/* ---- the program ---- */

static HANDLE start(const char *arg)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 40];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    sprintf(cmd, "\"%s\" %s", exe, arg);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static int count_files(const char *pattern)      /* in the session folders */
{
    char p[2 * MAX_PATH];
    WIN32_FIND_DATAA d, f;
    HANDLE h, g;
    int n = 0;

    sprintf(p, "%s\\SOLIDWORKS Recovery\\2*", dir);
    if ((h = FindFirstFileA(p, &d)) == INVALID_HANDLE_VALUE) return 0;
    do
    {
        sprintf(p, "%s\\SOLIDWORKS Recovery\\%s\\%s", dir, d.cFileName, pattern);
        if ((g = FindFirstFileA(p, &f)) == INVALID_HANDLE_VALUE) continue;
        do n++; while (FindNextFileA(g, &f));
        FindClose(g);
    } while (FindNextFileA(h, &d));
    FindClose(h);
    return n;
}

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;
    while ((int)(end - GetTickCount()) > 0)
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg); else Sleep(5);
}

static DWORD WINAPI worker(void *arg) { boom(); return 0; }
static void do_pump(void) { PostMessageW(child, WM_APP + 2, 0, 0); pump(200); }
static void do_boom(void) { boom(); }
static void do_send(void) { SendMessageW(child, WM_APP, 0, 0); }

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP) boom();
    if (msg == WM_APP + 2) { ULONG_PTR a[4] = { 0x19930520 }; RaiseException(0xe06d7363, EXCEPTION_NONCONTINUABLE, 4, a); }
    if (msg == WM_APP + 1) pump(100);                   /* the fault is in the message this loop dispatches */
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT && is("paint")) boom();
    if (msg == WM_TIMER && wp == 1)
    {
        KillTimer(hwnd, wp);
        if (is("posted") || is("copyfault") || is("com") || is("off")) boom();
        if (is("sent")) SendMessageW(child, WM_APP, 0, 0);
        if (is("closing") || is("close_kept")) SendMessageW(hwnd, WM_CLOSE, 0, 0);
        if (is("closing_posted")) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        if (is("nested"))
        {
            PostMessageW(child, WM_APP, 0, 0);
            SendMessageW(child, WM_APP + 1, 0, 0);
            SendMessageW(child, WM_APP + 1, 0, 0);
            after_nested = 1;
        }
        if (is("dialog")) { PostMessageW(child, WM_APP, 0, 0); pump(1800); copies_during = saves; }
        if (is("overflow"))              /* twice: the guard page must be back */
        {
            static int n;
            if (!n++) SetTimer(hwnd, 1, 200, NULL);
            deep(0);
        }
        if (is("throw")) { ULONG_PTR a[4] = { 0x19930520 }; RaiseException(0xe06d7363, EXCEPTION_NONCONTINUABLE, 4, a); }
        if (is("divide")) { volatile int zero = 0; zero = 7 / zero; }
        if (is("caught")) after_nested = own_try(do_boom) == 42;
        if (is("caught_outside")) after_nested = own_try(do_pump) == 42;        /* thrown inside a nested loop */
        if (is("throw_nested")) { do_pump(); after_nested = 1; }                /* nobody catches: the whole command ends */
        if (is("disabled")) { EnableWindow(hwnd, FALSE); boom(); }
        if (is("corrupt")) RaiseException(0xc0000374, 0, 0, NULL);
        if (is("worker")) CloseHandle(CreateThread(NULL, 0, worker, NULL, 0, NULL));
        if (is("again") || is("storm")) { SetTimer(hwnd, 3, 5, NULL); saves = 0; }
        return 0;
    }
    if (msg == WM_TIMER && wp == 3)
    {
        static int n;
        if (is("again") && ++n == 10) KillTimer(hwnd, wp);
        do_send();
        return 0;
    }
    if (msg == WM_TIMER && wp == 2)
    {
        int parts = count_files("bolt - recovery.SLDPRT"), asms = count_files("Assem1 - recovery.SLDASM"), logs = count_files("faults.txt"), ok;
        ok = parts == 1 && asms == 1 && logs == 1 && saves == 2 && !clean;
        if (is("nested")) ok = ok && after_nested;
        if (is("dialog")) ok = ok && !copies_during;
        if (is("copyfault")) ok = !parts && asms == 1;
        if (is("disabled")) ok = ok && IsWindowEnabled(hwnd);
        if (is("closing") || is("closing_posted")) ok = 0;      /* still running, without a window */
        if (is("com")) ok = after_nested;    /* Wine's RPC catches it: the caller gets an error, nothing to log here */
        if (is("throw_nested")) ok = ok && !after_nested;
        if (is("caught") || is("caught_outside")) ok = after_nested && !logs;
        if (!ok) printf("  copies: %d parts %d assemblies, %d logs, %d saves, inner %d, during the dialog %d\n", parts, asms, logs, saves, after_nested, copies_during);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), ok ? 0 : 2);
    }
    if (msg == WM_CLOSE)
    {
        if (is("closing") || is("closing_posted")) ShowWindow(hwnd, SW_HIDE);     /* as MFC does before it closes the documents */
        if (is("closing") || is("closing_posted") || is("close_kept")) boom();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int program(void)
{
    WNDCLASSW wc = { 0 };
    MSG msg;
    CLSID clsid;
    DWORD reg;
    HANDLE other = NULL;
    int i;

    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);       /* no debugger */
    CoInitialize(NULL);
    for (i = 0; i < (int)ARRAYSIZE(objs); i++) { objs[i].iface.lpVtbl = (IDispatchVtbl *)&vtbl; objs[i].doc = i; }
    CLSIDFromProgID(L"SldWorks.Application", &clsid);
    if (FAILED(RegisterActiveObject((IUnknown *)&objs[0].iface, &clsid, 0, &reg))) return 60;
    wc.lpfnWndProc = frame_proc; wc.lpszClassName = L"guardtest"; RegisterClassW(&wc);
    wc.lpfnWndProc = child_proc; wc.lpszClassName = L"guardchild"; RegisterClassW(&wc);
    frame = CreateWindowW(L"guardtest", L"guardtest", WS_OVERLAPPEDWINDOW, 0, 0, 300, 200, NULL, NULL, NULL, NULL);
    child = CreateWindowW(L"guardchild", L"", WS_CHILD | WS_VISIBLE, 0, 0, 50, 50, frame, NULL, NULL, NULL);
    SetEnvironmentVariableA("SW_GUARD", is("off") ? "0" : "all");
    SetEnvironmentVariableA("SW_GUARD_DIR", dir);
    if (guard_install() == is("off")) { printf("  not installed\n"); return 61; }
    ShowWindow(frame, SW_SHOW);
    if (is("com")) other = start("client");
    else if (!is("idle")) SetTimer(frame, 1, is("closing") || is("closing_posted") ? 2300 : 50, NULL);     /* once the guard has seen the window */
    SetTimer(frame, 2, is("dialog") ? 3500 : is("closing") || is("closing_posted") ? 3900 : 1600, NULL);
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        DWORD code;
        if (other && WaitForSingleObject(other, 0) == WAIT_OBJECT_0)
        {
            GetExitCodeProcess(other, &code);
            other = NULL;
            if (code) { printf("  the caller got %lu\n", code); fflush(stdout); TerminateProcess(GetCurrentProcess(), 3); }
            after_nested = 1;
        }
        if (is("com") && msg.message == WM_TIMER && msg.wParam == 2 && !after_nested) { printf("  the caller hangs\n"); fflush(stdout); TerminateProcess(GetCurrentProcess(), 4); }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (is("idle") && !after_nested) { after_nested = 1; boom(); }
    }
    return 62;
}

static void wipe(const char *path)
{
    char p[2 * MAX_PATH];
    WIN32_FIND_DATAA d;
    HANDLE h;
    sprintf(p, "%s\\*", path);
    if ((h = FindFirstFileA(p, &d)) != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!strcmp(d.cFileName, ".") || !strcmp(d.cFileName, "..")) continue;
            sprintf(p, "%s\\%s", path, d.cFileName);
            if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) wipe(p); else DeleteFileA(p);
        } while (FindNextFileA(h, &d));
        FindClose(h);
    }
    RemoveDirectoryA(path);
}

int main(int argc, char **argv)
{
    /* dies: the program must end (with the copies made first), else it must live */
    static const struct { const char *name; int dies, copies; } cases[] = {
        { "off", 1, 0 }, { "posted" }, { "sent" }, { "nested" }, { "dialog" }, { "throw" }, { "divide" }, { "overflow" },
        { "paint" }, { "disabled" }, { "caught" }, { "caught_outside" }, { "throw_nested" }, { "again" }, { "com" }, { "copyfault" }, { "close_kept" }, { "closing", 0, 1 }, { "closing_posted", 0, 1 }, { "idle" }, { "worker" },
        { "corrupt", 1, 1 }, { "storm", 1, 1 } };
    int i, bad = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    GetTempPathA(MAX_PATH - 40, dir);
    strcat(dir, "guardtest");
    if (argc > 1)
    {
        mode = argv[1];
        return is("client") ? client() : program();
    }
    {
        static const WCHAR id[] = L"{5A5A1111-2222-4333-8444-555566667777}";
        HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
        HKEY k;
        CLSID clsid;
        for (i = 0; i < 2 && FAILED(CLSIDFromProgID(L"SldWorks.Application", &clsid)); i++)
            if (!RegCreateKeyW(roots[i], L"Software\\Classes\\SldWorks.Application\\CLSID", &k))
            {
                RegSetValueExW(k, NULL, 0, REG_SZ, (BYTE *)id, sizeof(id));
                RegCloseKey(k);
            }
    }
    for (i = 0; i < (int)ARRAYSIZE(cases); i++)
    {
        DWORD code = 99;
        HANDLE p;
        int ok;

        wipe(dir);
        CreateDirectoryA(dir, NULL);
        p = start(cases[i].name);
        if (WaitForSingleObject(p, 15000)) { TerminateProcess(p, 98); WaitForSingleObject(p, 1000); }
        GetExitCodeProcess(p, &code);
        ok = cases[i].dies ? code >= 0xc0000000 : !code;
        if (cases[i].copies) ok = ok && count_files("*.SLDPRT") >= 1 && count_files("*.SLDASM") >= 1;
        printf("%s %s (%lx)\n", ok ? "ok  " : "FAIL", cases[i].name, code);
        bad += !ok;
    }
    printf("%d of %d failed\n", bad, (int)ARRAYSIZE(cases));
    return bad;
}

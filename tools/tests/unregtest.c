/* unregtest: a COM server must survive the last reference to an object going away while a call to it is running.
   Wine's combase then takes the interface off the RPC server, holding a lock, and waits until no call to it
   runs any more, its own included: that thread hangs for good, and so does every thread that then hands out
   or takes back an interface. SOLIDWORKS 2026 froze that way (tools/patch-combase.py).
   The program starts itself as the client. Run in a scratch prefix; "ok" lines and exit code 0 mean fixed.
   Build: x86_64-w64-mingw32-gcc -O2 -s -o unregtest.exe unregtest.c -lole32 -luuid */
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HANDLE called, go_on;
static LONG hold;       /* GetClassID waits for go_on */

static HRESULT WINAPI query(IPersist *p, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IPersist)) return E_NOINTERFACE;
    *out = p;
    return S_OK;
}
static ULONG WINAPI ref(IPersist *p) { return 2; }
static HRESULT WINAPI class_id(IPersist *p, CLSID *id)
{
    *id = IID_IPersist;
    SetEvent(called);
    if (hold) WaitForSingleObject(go_on, 20000);
    return S_OK;
}
static IPersistVtbl vtbl = { query, ref, ref, class_id };
static IPersist objects[40];

static BOOL pass(IPersist *p, const char *file)
{
    IStream *s;
    HGLOBAL mem;
    FILE *f;
    BOOL ok;

    CreateStreamOnHGlobal(NULL, TRUE, &s);
    ok = SUCCEEDED(CoMarshalInterface(s, &IID_IPersist, (IUnknown *)p, MSHCTX_LOCAL, NULL, MSHLFLAGS_NORMAL));
    GetHGlobalFromStream(s, &mem);
    f = fopen(file, "wb");
    fwrite(GlobalLock(mem), 1, GlobalSize(mem), f);
    fclose(f);
    IStream_Release(s);
    return ok;
}

/* call the object, or give back the references that were handed out for it (its own process does that) */
static HRESULT client(const char *file, BOOL release)
{
    static char data[4096];
    FILE *f = fopen(file, "rb");
    DWORD n = fread(data, 1, sizeof(data), f);
    IStream *s;
    IPersist *p;
    CLSID id;
    HRESULT hr;

    fclose(f);
    CreateStreamOnHGlobal(NULL, TRUE, &s);
    IStream_Write(s, data, n, NULL);
    IStream_Seek(s, (LARGE_INTEGER){{0}}, STREAM_SEEK_SET, NULL);
    if (release) return CoReleaseMarshalData(s);
    if (FAILED(hr = CoUnmarshalInterface(s, &IID_IPersist, (void **)&p))) return hr;
    hr = IPersist_GetClassID(p, &id);
    return hr == S_OK && !IsEqualIID(&id, &IID_IPersist) ? E_FAIL : hr;
}

static char exe[MAX_PATH];

static HANDLE start_client(const char *file)
{
    char cmd[2 * MAX_PATH];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;

    sprintf(cmd, "\"%s\" call %s", exe, file);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static DWORD end_client(HANDLE process)
{
    DWORD code = 99;
    if (WaitForSingleObject(process, 10000)) TerminateProcess(process, 97);
    WaitForSingleObject(process, 5000);
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return code;
}

/* one client calls the object, and while the call runs the references are given back; 97: no answer */
static DWORD call_and_release(IPersist *p)
{
    HANDLE caller;
    HRESULT hr;

    hold = 1;
    pass(p, "unregtest.bin");
    caller = start_client("unregtest.bin");
    if (WaitForSingleObject(called, 10000)) puts("     the call never came");
    if (FAILED(hr = client("unregtest.bin", TRUE))) printf("     release: %lx\n", hr);
    hold = 0;
    SetEvent(go_on);
    return end_client(caller);
}

static DWORD WINAPI marshal_thread(void *arg)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    return pass(arg, "unregtest2.bin");
}

int main(int argc, char **argv)
{
    HANDLE t;
    DWORD code;
    int i, fails = 0;
#define CHECK(what, ok) do { BOOL b_ = (ok); printf("%s %s\n", b_ ? "ok  " : "FAIL", what); fflush(stdout); fails += !b_; } while (0)

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (argc > 2) ExitProcess(FAILED(client(argv[2], FALSE)));
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    called = CreateEventW(NULL, FALSE, FALSE, NULL);
    go_on = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (i = 0; i < 40; i++) objects[i].lpVtbl = &vtbl;

    CHECK("object handed out", pass(&objects[0], "unregtest.bin"));
    CHECK("a plain call works", end_client(start_client("unregtest.bin")) == 0);
    WaitForSingleObject(called, 0);
    client("unregtest.bin", TRUE);      /* the interface is taken back with its last object only */
    CHECK("a call that outlives its object's last reference returns", call_and_release(&objects[1]) != 97);
    t = CreateThread(NULL, 0, marshal_thread, &objects[2], 0, NULL);
    CHECK("another thread can hand out an interface", !WaitForSingleObject(t, 5000) && GetExitCodeThread(t, &code) && code);
    if (!fails)
    {
        CHECK("and it can be called", end_client(start_client("unregtest2.bin")) == 0);
        WaitForSingleObject(called, 0);
        client("unregtest2.bin", TRUE);
        for (i = 3; i < 33 && !fails; i++) if (call_and_release(&objects[i]) == 97) fails++;
        CHECK("thirty more times", !fails);
        pass(&objects[34], "unregtest.bin");
        CHECK("the interface still works", end_client(start_client("unregtest.bin")) == 0);
    }
    DeleteFileA("unregtest.bin");
    DeleteFileA("unregtest2.bin");
    printf("%d failures\n", fails);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), fails != 0);
}

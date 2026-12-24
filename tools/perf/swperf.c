/* swperf: times the Windows calls SOLIDWORKS leans on, one number per call kind.
 *
 *   swperf.exe [group ...]        groups: sync mem msg ipc sys gdi gl     (default: all)
 *
 * The same .exe runs on Windows and under Wine, so the two can be compared, and so can two
 * settings of one Wine. It needs no SOLIDWORKS and touches no SOLIDWORKS file. One line per test:
 *   group.name <tab> value <tab> unit          (lower is better for ns/us/ms, higher for /s units)
 * Every value is the best of REPS runs: the best run is the one least disturbed by other programs.
 * tools/perf/swperf.py runs it several times and compares two result files.
 * Build: x86_64-w64-mingw32-gcc -O2 swperf.c -o swperf.exe -lole32 -loleaut32 -luuid -lgdi32 -luser32
 *        -ladvapi32 -lopengl32 */
#define COBJMACROS
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <initguid.h>
#include <ole2.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define REPS 5

static LARGE_INTEGER freq;
static double now(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart / freq.QuadPart; }
static void out(const char *name, double v, const char *unit) { printf("%s\t%.4g\t%s\n", name, v, unit); fflush(stdout); }

/* best time of REPS runs of body, per operation, scaled (1e9 = ns, 1e6 = us) */
#define TIME(name, n, scale, unit, body) do { double best_ = 1e99; int r_; for (r_ = 0; r_ < REPS; r_++) { \
    double t_ = now(); body; t_ = now() - t_; if (t_ < best_) best_ = t_; } \
    out(name, best_ / (n) * (scale), unit); } while (0)

/* ---- sync: kernel objects shared between threads (the .NET runtime, the UI and worker threads) ---- */
static HANDLE ev_a, ev_b;
static DWORD WINAPI pong(void *n) { for (int i = 0; i < (int)(INT_PTR)n; i++) { WaitForSingleObject(ev_a, INFINITE); SetEvent(ev_b); } return 0; }
static HANDLE sem_g; static LONG tickets;
static DWORD WINAPI worker_pool(void *arg) { (void)arg;
    for (;;) { WaitForSingleObject(sem_g, INFINITE); if (InterlockedDecrement(&tickets) < 0) return 0; } }
static CRITICAL_SECTION cs; static volatile LONG shared_count;
static DWORD WINAPI cs_thread(void *n) { for (int i = 0; i < (int)(INT_PTR)n; i++) { EnterCriticalSection(&cs); shared_count++; LeaveCriticalSection(&cs); } return 0; }

static void t_sync(void)
{
    enum { N = 20000, PP = 5000, NT = 4 };
    HANDLE e = CreateEventW(0, 0, 0, 0), m = CreateMutexW(0, 0, 0), many[8], th[NT];
    TIME("sync.event_set_wait", N, 1e9, "ns", for (int i = 0; i < N; i++) { SetEvent(e); WaitForSingleObject(e, INFINITE); });
    TIME("sync.mutex_lock_unlock", N, 1e9, "ns", for (int i = 0; i < N; i++) { WaitForSingleObject(m, INFINITE); ReleaseMutex(m); });
    TIME("sync.wait_poll", N, 1e9, "ns", for (int i = 0; i < N; i++) WaitForSingleObject(e, 0););
    for (int i = 0; i < 8; i++) many[i] = CreateEventW(0, 0, 0, 0);
    TIME("sync.wait_any_of_8", N, 1e9, "ns", for (int i = 0; i < N; i++) { SetEvent(many[i & 7]); WaitForMultipleObjects(8, many, 0, INFINITE); });
    ev_a = CreateEventW(0, 0, 0, 0); ev_b = CreateEventW(0, 0, 0, 0);
    TIME("sync.thread_handoff", PP, 1e6, "us", { HANDLE t = CreateThread(0, 0, pong, (void *)PP, 0, 0);
        for (int i = 0; i < PP; i++) { SetEvent(ev_a); WaitForSingleObject(ev_b, INFINITE); } WaitForSingleObject(t, INFINITE); CloseHandle(t); });
    TIME("sync.worker_pool", 4 * PP, 1e6, "us", { sem_g = CreateSemaphoreW(0, 0, 1 << 30, 0); tickets = 4 * PP;
        for (int i = 0; i < NT; i++) th[i] = CreateThread(0, 0, worker_pool, 0, 0, 0);
        for (int i = 0; i < 4 * PP + NT; i++) ReleaseSemaphore(sem_g, 1, 0);
        WaitForMultipleObjects(NT, th, 1, INFINITE); for (int i = 0; i < NT; i++) CloseHandle(th[i]); CloseHandle(sem_g); });
    InitializeCriticalSection(&cs);
    TIME("sync.critsec_4_threads", NT * 200000.0, 1e9, "ns", {
        for (int i = 0; i < NT; i++) th[i] = CreateThread(0, 0, cs_thread, (void *)200000, 0, 0);
        WaitForMultipleObjects(NT, th, 1, INFINITE); for (int i = 0; i < NT; i++) CloseHandle(th[i]); });
}

/* ---- mem: many small objects, then random walks over them (a B-rep model is this) ---- */
struct node { struct node *next; uint64_t pad[11]; };
static uint32_t rnd_s = 1; static uint32_t rnd(void) { rnd_s ^= rnd_s << 13; rnd_s ^= rnd_s >> 17; rnd_s ^= rnd_s << 5; return rnd_s; }
static DWORD WINAPI churn(void *n)
{
    void *slot[512] = { 0 }; HANDLE h = GetProcessHeap(); uint32_t s = 7 + GetCurrentThreadId();
    for (int i = 0; i < (int)(INT_PTR)n; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        int k = s & 511; if (slot[k]) HeapFree(h, 0, slot[k]); slot[k] = HeapAlloc(h, 0, 16 + (s >> 9) % 600); }
    for (int k = 0; k < 512; k++) if (slot[k]) HeapFree(h, 0, slot[k]);
    return 0;
}
static void t_mem(void)
{
    enum { CH = 400000, NODES = 3000000, STEPS = 4000000, NT = 4 };
    HANDLE th[NT], h = GetProcessHeap();
    TIME("mem.heap_churn_1_thread", CH, 1e9, "ns", churn((void *)CH));
    TIME("mem.heap_churn_4_threads", CH, 1e9, "ns", { for (int i = 0; i < NT; i++) th[i] = CreateThread(0, 0, churn, (void *)CH, 0, 0);
        WaitForMultipleObjects(NT, th, 1, INFINITE); for (int i = 0; i < NT; i++) CloseHandle(th[i]); });
    TIME("mem.big_alloc_4mb", 200, 1e6, "us", for (int i = 0; i < 200; i++) { char *p = HeapAlloc(h, 0, 4 << 20); for (int k = 0; k < 4 << 20; k += 4096) p[k] = 1; HeapFree(h, 0, p); });
    /* NODES * 96 bytes = 275 MB of heap objects, linked in random order */
    struct node **v = malloc(NODES * sizeof(*v)), *p; double t = now();
    for (int i = 0; i < NODES; i++) { v[i] = HeapAlloc(h, 0, sizeof(struct node)); v[i]->pad[0] = i; }
    out("mem.heap_build_275mb", (now() - t) * 1e3, "ms");
    for (int i = NODES - 1; i > 0; i--) { int k = (int)(((uint64_t)rnd() * (i + 1)) >> 32); struct node *x = v[i]; v[i] = v[k]; v[k] = x; }
    for (int i = 0; i < NODES; i++) v[i]->next = v[(i + 1) % NODES];
    p = v[0]; uint64_t sum = 0;
    TIME("mem.model_walk", STEPS, 1e9, "ns", for (int i = 0; i < STEPS; i++) { sum += p->pad[0]; p = p->next; });
    if (sum == 42) puts("");
    t = now(); for (int i = 0; i < NODES; i++) HeapFree(h, 0, v[i]);
    out("mem.heap_teardown_275mb", (now() - t) * 1e3, "ms");
    free(v);
}

/* ---- msg: window messages (every command, every COM call into the UI thread) ---- */
static HWND msg_hwnd; static HANDLE msg_ready;
static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp) { return m == WM_USER ? (LRESULT)(wp + 1) : DefWindowProcW(w, m, wp, lp); }
static DWORD WINAPI msg_thread(void *a) { MSG m; (void)a;
    msg_hwnd = CreateWindowExW(0, L"swperf", L"", 0, 0, 0, 10, 10, HWND_MESSAGE, 0, 0, 0); SetEvent(msg_ready);
    while (GetMessageW(&m, 0, 0, 0) > 0) DispatchMessageW(&m);
    DestroyWindow(msg_hwnd); return 0; }
static void t_msg(void)
{
    enum { N = 5000 }; MSG m;
    HWND own = CreateWindowExW(0, L"swperf", L"", 0, 0, 0, 10, 10, HWND_MESSAGE, 0, 0, 0);
    TIME("msg.peek_empty", 4 * N, 1e9, "ns", for (int i = 0; i < 4 * N; i++) PeekMessageW(&m, 0, 0, 0, PM_REMOVE););
    TIME("msg.post_and_get", N, 1e6, "us", for (int i = 0; i < N; i++) { PostMessageW(own, WM_USER, i, 0); while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); });
    msg_ready = CreateEventW(0, 0, 0, 0); DWORD tid; HANDLE t = CreateThread(0, 0, msg_thread, 0, 0, &tid); WaitForSingleObject(msg_ready, INFINITE);
    TIME("msg.send_other_thread", N, 1e6, "us", for (int i = 0; i < N; i++) SendMessageW(msg_hwnd, WM_USER, i, 0););
    PostThreadMessageW(tid, WM_QUIT, 0, 0); WaitForSingleObject(t, 5000); DestroyWindow(own);
}

/* ---- ipc: an out-of-process COM automation call, which is what every API call from a script is ---- */
DEFINE_GUID(CLSID_SwPerf, 0x5f1d7a10,0x3c55,0x4b1e,0x9e,0x11,0x5a,0x57,0x50,0x45,0x52,0x46);
static HRESULT WINAPI d_qi(IDispatch *t, REFIID r, void **o) { if (IsEqualGUID(r, &IID_IUnknown) || IsEqualGUID(r, &IID_IDispatch)) { *o = t; return S_OK; } *o = 0; return E_NOINTERFACE; }
static ULONG WINAPI d_ref(IDispatch *t) { (void)t; return 2; }
static HRESULT WINAPI d_tic(IDispatch *t, UINT *n) { (void)t; *n = 0; return S_OK; }
static HRESULT WINAPI d_ti(IDispatch *t, UINT i, LCID l, ITypeInfo **o) { (void)t; (void)i; (void)l; *o = 0; return E_NOTIMPL; }
static HRESULT WINAPI d_ids(IDispatch *t, REFIID r, LPOLESTR *n, UINT c, LCID l, DISPID *d) { (void)t; (void)r; (void)n; (void)l; for (UINT i = 0; i < c; i++) d[i] = 1; return S_OK; }
static DWORD srv_main;
static HRESULT WINAPI d_inv(IDispatch *t, DISPID id, REFIID r, LCID l, WORD f, DISPPARAMS *p, VARIANT *v, EXCEPINFO *e, UINT *a)
{ (void)t; (void)r; (void)l; (void)f; (void)p; (void)e; (void)a; if (id == 99) PostThreadMessageW(srv_main, WM_QUIT, 0, 0); if (v) { V_VT(v) = VT_I4; V_I4(v) = 34; } return S_OK; }
static IDispatchVtbl d_vtbl = { d_qi, d_ref, d_ref, d_tic, d_ti, d_ids, d_inv };
static IDispatch d_obj = { &d_vtbl };
static HRESULT WINAPI f_qi(IClassFactory *t, REFIID r, void **o) { if (IsEqualGUID(r, &IID_IUnknown) || IsEqualGUID(r, &IID_IClassFactory)) { *o = t; return S_OK; } *o = 0; return E_NOINTERFACE; }
static ULONG WINAPI f_ref(IClassFactory *t) { (void)t; return 2; }
static HRESULT WINAPI f_ci(IClassFactory *t, IUnknown *u, REFIID r, void **o) { (void)t; (void)u; return d_qi(&d_obj, r, o); }
static HRESULT WINAPI f_ls(IClassFactory *t, BOOL b) { (void)t; (void)b; return S_OK; }
static IClassFactoryVtbl f_vtbl = { f_qi, f_ref, f_ref, f_ci, f_ls };
static IClassFactory f_obj = { &f_vtbl };
static int com_server(void)
{
    DWORD c; MSG m; HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, 0, L"swperf-com-ready");
    srv_main = GetCurrentThreadId(); CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    if (CoRegisterClassObject(&CLSID_SwPerf, (IUnknown *)&f_obj, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &c)) return 1;
    SetEvent(ready); SetTimer(0, 0, 60000, 0);
    while (GetMessageW(&m, 0, 0, 0) > 0) { if (m.message == WM_TIMER && !m.hwnd) break; DispatchMessageW(&m); }
    CoRevokeClassObject(c); CoUninitialize(); return 0;
}
static HANDLE spawn(const wchar_t *args)
{
    wchar_t cmd[MAX_PATH + 64], exe[MAX_PATH]; STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi;
    GetModuleFileNameW(0, exe, MAX_PATH); wcscpy(cmd, L"\""); wcscat(cmd, exe); wcscat(cmd, L"\" "); wcscat(cmd, args);
    if (!CreateProcessW(0, cmd, 0, 0, 0, 0, 0, 0, &si, &pi)) return 0;
    CloseHandle(pi.hThread); return pi.hProcess;
}
static void t_ipc(void)
{
    enum { N = 1500 }; IDispatch *d = 0; HANDLE ready = CreateEventW(0, 1, 0, L"swperf-com-ready"), p;
    DISPPARAMS dp = { 0 }; VARIANT v; OLECHAR *nm = (OLECHAR *)L"RevisionNumber"; DISPID id;
    TIME("ipc.process_start_exit", 1, 1e3, "ms", { p = spawn(L"--noop"); WaitForSingleObject(p, 20000); CloseHandle(p); });
    CoInitializeEx(0, COINIT_APARTMENTTHREADED); p = spawn(L"--com-server"); WaitForSingleObject(ready, 20000);
    HRESULT hr = CoCreateInstance(&CLSID_SwPerf, 0, CLSCTX_LOCAL_SERVER, &IID_IDispatch, (void **)&d);
    if (FAILED(hr)) { printf("# ipc: no COM server (%08lx)\n", hr); TerminateProcess(p, 1); return; }
    TIME("ipc.com_invoke", N, 1e6, "us", for (int i = 0; i < N; i++) { VariantInit(&v); IDispatch_Invoke(d, 1, &IID_NULL, 0, DISPATCH_PROPERTYGET, &dp, &v, 0, 0); });
    TIME("ipc.com_names_and_invoke", N, 1e6, "us", for (int i = 0; i < N; i++) { IDispatch_GetIDsOfNames(d, &IID_NULL, &nm, 1, 0, &id); IDispatch_Invoke(d, id, &IID_NULL, 0, DISPATCH_PROPERTYGET, &dp, &v, 0, 0); });
    IDispatch_Invoke(d, 99, &IID_NULL, 0, DISPATCH_METHOD, &dp, &v, 0, 0);
    IDispatch_Release(d); WaitForSingleObject(p, 5000); CloseHandle(p); CoUninitialize();
}

/* ---- sys: files, registry, clocks ---- */
static void t_sys(void)
{
    enum { N = 2000 }; wchar_t dir[MAX_PATH], f[MAX_PATH]; char buf[4096] = { 1 }; DWORD n; HKEY k; HANDLE h; LARGE_INTEGER q;
    GetTempPathW(MAX_PATH, dir); wcscpy(f, dir); wcscat(f, L"swperf.tmp");
    h = CreateFileW(f, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0); for (int i = 0; i < 1024; i++) WriteFile(h, buf, 4096, &n, 0); CloseHandle(h);
    TIME("sys.file_open_close", N, 1e6, "us", for (int i = 0; i < N; i++) { h = CreateFileW(f, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0); CloseHandle(h); });
    TIME("sys.file_attributes", N, 1e6, "us", for (int i = 0; i < N; i++) GetFileAttributesW(f););
    h = CreateFileW(f, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    TIME("sys.file_read_4k", N, 1e6, "us", for (int i = 0; i < N; i++) { SetFilePointer(h, (i & 1023) * 4096, 0, FILE_BEGIN); ReadFile(h, buf, 4096, &n, 0); });
    TIME("sys.file_write_512b", N, 1e6, "us", for (int i = 0; i < N; i++) { SetFilePointer(h, (i & 1023) * 512, 0, FILE_BEGIN); WriteFile(h, buf, 512, &n, 0); });
    CloseHandle(h); DeleteFileW(f);
    TIME("sys.registry_open_read", N, 1e6, "us", for (int i = 0; i < N; i++) { n = sizeof(buf);
        if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &k)) { RegQueryValueExW(k, L"CurrentVersion", 0, 0, (BYTE *)buf, &n); RegCloseKey(k); } });
    TIME("sys.clock_qpc", 100000, 1e9, "ns", for (int i = 0; i < 100000; i++) QueryPerformanceCounter(&q););
    TIME("sys.virtual_alloc_free_64k", N, 1e6, "us", for (int i = 0; i < N; i++) { char *p = VirtualAlloc(0, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); p[0] = 1; VirtualFree(p, 0, MEM_RELEASE); });
}

/* ---- gdi: the feature tree, PropertyManager and toolbars ---- */
static void pump(void) { MSG m; while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
static void t_gdi(void)
{
    enum { N = 2000 }; RECT r = { 0, 0, 400, 20 };
    HWND w = CreateWindowExW(0, L"swperf", L"swperf gdi", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 800, 600, 0, 0, 0, 0);
    if (!w) { puts("# gdi: no window"); return; }
    pump(); HDC dc = GetDC(w), mem = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, 800, 600); SelectObject(mem, bm);
    TIME("gdi.text_line", N, 1e6, "us", for (int i = 0; i < N; i++) DrawTextW(mem, L"Boss-Extrude1 (Default<<Default>_Display State 1>)", -1, &r, DT_LEFT | DT_SINGLELINE););
    TIME("gdi.blit_800x600", 200, 1e6, "us", for (int i = 0; i < 200; i++) BitBlt(dc, 0, 0, 800, 600, mem, 0, 0, SRCCOPY););
    TIME("gdi.get_release_dc", N, 1e6, "us", for (int i = 0; i < N; i++) { HDC d = GetDC(w); ReleaseDC(w, d); });
    TIME("gdi.move_child", 500, 1e6, "us", { HWND c = CreateWindowExW(0, L"swperf", L"", WS_CHILD | WS_VISIBLE, 0, 0, 50, 50, w, 0, 0, 0);
        for (int i = 0; i < 500; i++) SetWindowPos(c, 0, i & 255, 10, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); DestroyWindow(c); });
    DeleteDC(mem); DeleteObject(bm); ReleaseDC(w, dc); DestroyWindow(w); pump();
}

/* ---- gl: SOLIDWORKS draws the view in a child window, partly to the front buffer with glFlush ---- */
typedef void (APIENTRY *genbuf_t)(GLsizei, GLuint *); typedef void (APIENTRY *bindbuf_t)(GLenum, GLuint);
typedef void (APIENTRY *bufdata_t)(GLenum, ptrdiff_t, const void *, GLenum); typedef BOOL (APIENTRY *swapint_t)(int);
static void t_gl(void)
{
    enum { GRID = 512, TRI = (GRID - 1) * (GRID - 1) * 2 };
    PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    HWND top = CreateWindowExW(0, L"swperf", L"swperf gl", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, 50, 50, 1300, 850, 0, 0, 0, 0);
    HWND w = CreateWindowExW(0, L"swperfgl", L"", WS_CHILD | WS_VISIBLE, 0, 0, 1280, 800, top, 0, 0, 0);
    pfd.cDepthBits = 24; pfd.cStencilBits = 8; pump();
    HDC dc = GetDC(w); HGLRC rc; int pf = w ? ChoosePixelFormat(dc, &pfd) : 0;
    if (!pf || !SetPixelFormat(dc, pf, &pfd) || !(rc = wglCreateContext(dc)) || !wglMakeCurrent(dc, rc)) { puts("# gl: no context"); return; }
    printf("# gl: %s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    swapint_t si = (swapint_t)(void *)wglGetProcAddress("wglSwapIntervalEXT"); if (si) si(0);
    genbuf_t gen = (genbuf_t)(void *)wglGetProcAddress("glGenBuffers"); bindbuf_t bind = (bindbuf_t)(void *)wglGetProcAddress("glBindBuffer");
    bufdata_t data = (bufdata_t)(void *)wglGetProcAddress("glBufferData");
    float (*v)[6] = malloc(sizeof(*v) * GRID * GRID); unsigned *ix = malloc(TRI * 3 * sizeof(*ix)), k = 0; GLuint b[2];
    for (int y = 0; y < GRID; y++) for (int x = 0; x < GRID; x++) { float *p = v[y * GRID + x]; p[0] = x * 2.f / GRID - 1; p[1] = y * 2.f / GRID - 1; p[2] = ((x * y) & 31) / 200.f; p[3] = p[4] = 0; p[5] = 1; }
    for (int y = 0; y < GRID - 1; y++) for (int x = 0; x < GRID - 1; x++) { unsigned a = y * GRID + x; ix[k++] = a; ix[k++] = a + 1; ix[k++] = a + GRID; ix[k++] = a + 1; ix[k++] = a + GRID + 1; ix[k++] = a + GRID; }
    glViewport(0, 0, 1280, 800); glEnable(GL_DEPTH_TEST); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0);
#define CLEAR glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glRotatef(1, 0, 0, 1)
    if (gen && bind && data) {
        gen(2, b); bind(0x8892, b[0]); data(0x8892, sizeof(*v) * GRID * GRID, v, 0x88e4); bind(0x8893, b[1]); data(0x8893, TRI * 3 * sizeof(*ix), ix, 0x88e4);
        glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_NORMAL_ARRAY); glVertexPointer(3, GL_FLOAT, 24, 0); glNormalPointer(GL_FLOAT, 24, (void *)12);
        TIME("gl.frame_522k_triangles", 60, 1e3, "ms", { for (int f = 0; f < 60; f++) { CLEAR; glDrawElements(GL_TRIANGLES, TRI * 3, GL_UNSIGNED_INT, 0); SwapBuffers(dc); } glFinish(); });
        TIME("gl.frame_2000_small_draws", 60, 1e3, "ms", { for (int f = 0; f < 60; f++) { CLEAR; for (int i = 0; i < 2000; i++) { glColor3ub(i, 50, 90); glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_INT, (void *)(ptrdiff_t)(i * 144)); } SwapBuffers(dc); } glFinish(); });
        bind(0x8892, 0); bind(0x8893, 0); glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_NORMAL_ARRAY);
    }
    TIME("gl.frame_immediate_50k_lines", 20, 1e3, "ms", { for (int f = 0; f < 20; f++) { CLEAR; glBegin(GL_LINES); for (int i = 0; i < 100000; i++) { glNormal3fv(v[i] + 3); glVertex3fv(v[i]); } glEnd(); SwapBuffers(dc); } glFinish(); });
    TIME("gl.call_overhead", 200000, 1e9, "ns", for (int i = 0; i < 200000; i++) glColor3ub(i, 0, 0););
    TIME("gl.front_flush", 60, 1e3, "ms", { glDrawBuffer(GL_FRONT); for (int f = 0; f < 60; f++) { glBegin(GL_LINES); glVertex3f(-1, f / 60.f, 0); glVertex3f(1, 0, 0); glEnd(); glFlush(); } glFinish(); glDrawBuffer(GL_BACK); });
    void *px = malloc(1280 * 800 * 4);
    TIME("gl.read_pixels_1280x800", 20, 1e3, "ms", for (int f = 0; f < 20; f++) { CLEAR; glReadPixels(0, 0, 1280, 800, GL_RGBA, GL_UNSIGNED_BYTE, px); });
    wglMakeCurrent(0, 0); wglDeleteContext(rc); ReleaseDC(w, dc); DestroyWindow(top); free(px); free(v); free(ix); pump();
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } g[] = { {"sync", t_sync}, {"mem", t_mem}, {"msg", t_msg}, {"ipc", t_ipc}, {"sys", t_sys}, {"gdi", t_gdi}, {"gl", t_gl} };
    WNDCLASSW wc = { 0 };
    QueryPerformanceFrequency(&freq);
    if (argc > 1 && !strcmp(argv[1], "--noop")) return 0;
    wc.lpfnWndProc = wndproc; wc.lpszClassName = L"swperf"; RegisterClassW(&wc);
    if (argc > 1 && !strcmp(argv[1], "--com-server")) return com_server();
    wc.style = CS_OWNDC; wc.lpszClassName = L"swperfgl"; RegisterClassW(&wc);
    for (unsigned i = 0; i < sizeof(g) / sizeof(*g); i++) {
        int want = argc < 2;
        for (int a = 1; a < argc; a++) want |= !strcmp(argv[a], g[i].name);
        if (want) g[i].fn();
    }
    return 0;
}

/* wictest: checks and times tools/swregcache.c. Decodes pictures through WIC and GDI+, with every metadata item,
 * first as Wine does it, then with the cache, and compares all the results; also from 4 threads at once.
 *   wictest.exe [rounds]
 * Build: x86_64-w64-mingw32-gcc -O2 -o wictest.exe wictest.c ../swregcache.c -lole32 -loleaut32 -lwindowscodecs -luuid -lgdiplus -lshlwapi */
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wincodec.h>
#include <wincodecsdk.h>
#include <shlwapi.h>
#include "../swregcache.h"
/* MinGW has no library with these */
static const GUID IWICMetadataBlockReader_ = { 0xfeaa2a8d, 0xb3f3, 0x43e4, { 0xb2, 0x5c, 0xd1, 0xde, 0x99, 0x0a, 0x1a, 0xe1 } };
static const GUID IWICMetadataHandlerInfo_ = { 0xaba958bf, 0xc672, 0x44d1, { 0x8d, 0x61, 0xce, 0x6d, 0xf2, 0xe6, 0x82, 0xc2 } };
typedef struct { UINT32 v; void *cb; BOOL a, b; } GpStartup;
int WINAPI GdiplusStartup(ULONG_PTR *, const GpStartup *, void *);
int WINAPI GdipCreateBitmapFromStream(IStream *, void **);
int WINAPI GdipGetPropertyCount(void *, UINT *);
int WINAPI GdipBitmapGetPixel(void *, int, int, DWORD *);
int WINAPI GdipDisposeImage(void *);
static UINT mix(UINT h, const void *p, size_t n) { const BYTE *b = p; while (n--) h = (h ^ *b++) * 16777619; return h; }
static UINT crc(const BYTE *p, size_t n) { UINT c = ~0u; while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xedb88320 : c >> 1; } return ~c; }
static BYTE *be(BYTE *p, UINT v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; return p + 4; }
static BYTE *chunk(BYTE *p, const char *t, const void *d, UINT n) { p = be(p, n); memcpy(p, t, 4); memcpy(p + 4, d, n); return be(p + 4 + n, crc(p, n + 4)); }
/* a 24 x 24 RGBA PNG (stored, not compressed) with `notes` text chunks, a gamma and a time */
static UINT make_png(BYTE *out, int notes)
{
    BYTE *p = out, h[13] = { 0, 0, 0, 24, 0, 0, 0, 24, 8, 6, 0, 0, 0 }, raw[24 * 97], z[24 * 97 + 11], g[4] = { 0, 0, 0xb1, 0x8f }, t[7] = { 7, 0xe2, 5, 1, 2, 3, 4 };
    UINT a = 1, b = 0, n = sizeof(raw); char s[64];
    for (UINT i = 0; i < n; i++) { raw[i] = i % 97 ? i * 7 : 0; a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    memcpy(p, "\x89PNG\r\n\x1a\n", 8); p = chunk(p + 8, "IHDR", h, 13); p = chunk(p, "gAMA", g, 4); p = chunk(p, "tIME", t, 7);
    for (int i = 0; i < notes; i++) { int k = sprintf(s, "Key%d", i) + 1; k += sprintf(s + k, "note number %d", i); p = chunk(p, "tEXt", s, k); }
    z[0] = 0x78; z[1] = 1; z[2] = 1; z[3] = n; z[4] = n >> 8; z[5] = ~n; z[6] = ~n >> 8; memcpy(z + 7, raw, n); be(z + 7 + n, b << 16 | a);
    p = chunk(p, "IDAT", z, sizeof(z)); return chunk(p, "IEND", z, 0) - out;
}
static UINT make_bmp(BYTE *p)
{
    BITMAPFILEHEADER *f = (void *)p; BITMAPINFOHEADER *i = (void *)(p + 14); memset(p, 0, 54 + 3072);
    f->bfType = 0x4d42; f->bfSize = 54 + 3072; f->bfOffBits = 54; i->biSize = 40; i->biWidth = 32; i->biHeight = 32; i->biPlanes = 1; i->biBitCount = 24;
    for (int k = 0; k < 3072; k++) p[54 + k] = k * 5; return 54 + 3072;
}
static UINT wic(IWICImagingFactory *f, const BYTE *d, UINT n)       /* a hash of the result codes, pixels and metadata */
{
    UINT h = 2166136261u, count = 0, w = 0, ht = 0; HRESULT hr; IStream *s = SHCreateMemStream(d, n); IWICBitmapDecoder *dec = 0; IWICBitmapFrameDecode *fr = 0;
    hr = IWICImagingFactory_CreateDecoderFromStream(f, s, 0, WICDecodeMetadataCacheOnLoad, &dec); h = mix(h, &hr, 4);
    if (dec && SUCCEEDED(hr = IWICBitmapDecoder_GetFrame(dec, 0, &fr)))
    {
        IWICFormatConverter *c; IWICMetadataBlockReader *b; static __thread BYTE px[64 * 64 * 4]; GUID g;
        IWICBitmapFrameDecode_GetSize(fr, &w, &ht); IWICBitmapFrameDecode_GetPixelFormat(fr, &g); h = mix(mix(mix(h, &w, 4), &ht, 4), &g, 16);
        IWICImagingFactory_CreateFormatConverter(f, &c);
        hr = IWICFormatConverter_Initialize(c, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppPBGRA, 0, 0, 0, 0); h = mix(h, &hr, 4);
        hr = IWICFormatConverter_CopyPixels(c, 0, w * 4, sizeof(px), px); h = mix(mix(h, &hr, 4), px, w * ht * 4); IWICFormatConverter_Release(c);
        if (SUCCEEDED(IWICBitmapFrameDecode_QueryInterface(fr, &IWICMetadataBlockReader_, (void **)&b)))
        {
            IWICMetadataBlockReader_GetCount(b, &count); h = mix(h, &count, 4);
            for (UINT i = 0; i < count; i++)
            {
                IWICMetadataReader *r; UINT k = 0; hr = IWICMetadataBlockReader_GetReaderByIndex(b, i, &r); h = mix(h, &hr, 4); if (FAILED(hr)) continue;
                IWICMetadataReader_GetMetadataFormat(r, &g); IWICMetadataReader_GetCount(r, &k); h = mix(mix(h, &g, 16), &k, 4);
                for (UINT j = 0; j < k; j++) { PROPVARIANT id, v; PropVariantInit(&id); PropVariantInit(&v); IWICMetadataReader_GetValueByIndex(r, j, 0, &id, &v);
                    h = mix(mix(h, &id.vt, 2), &v.vt, 2); if (id.vt == VT_LPSTR) h = mix(h, id.pszVal, strlen(id.pszVal)); if (id.vt == VT_LPWSTR) h = mix(h, id.pwszVal, 2 * lstrlenW(id.pwszVal));
                    if (v.vt == VT_LPSTR) h = mix(h, v.pszVal, strlen(v.pszVal)); PropVariantClear(&id); PropVariantClear(&v); }
                IWICMetadataReader_Release(r);
            }
            IWICMetadataBlockReader_Release(b);
        }
        IWICBitmapFrameDecode_Release(fr);
    }
    if (dec) IWICBitmapDecoder_Release(dec);
    IStream_Release(s); return h;
}
static UINT gdip(const BYTE *d, UINT n)
{
    IStream *s = SHCreateMemStream(d, n); void *img = 0; UINT c = 0, h = 1; DWORD px = 0; int st = GdipCreateBitmapFromStream(s, &img); h = mix(h, &st, 4);
    if (!st) { GdipGetPropertyCount(img, &c); GdipBitmapGetPixel(img, 5, 7, &px); h = mix(mix(h, &c, 4), &px, 4); GdipDisposeImage(img); }
    IStream_Release(s); return h;
}
/* names, formats and extensions of every component */
static UINT components(IWICImagingFactory *f)
{
    UINT h = 1, n, all = 0; IEnumUnknown *e; IUnknown *u; WCHAR s[256]; GUID g;
    IWICImagingFactory_CreateComponentEnumerator(f, 0x3f, 0, &e);
    while (IEnumUnknown_Next(e, 1, &u, 0) == S_OK)
    {
        IWICComponentInfo *i; IWICBitmapCodecInfo *c; IWICMetadataHandlerInfo *m; HRESULT hr; all++;
        IUnknown_QueryInterface(u, &IID_IWICComponentInfo, (void **)&i);
        IWICComponentInfo_GetCLSID(i, &g); h = mix(h, &g, 16); hr = IWICComponentInfo_GetVendorGUID(i, &g); h = mix(mix(h, &hr, 4), &g, 16);
        n = 0; s[0] = 0; hr = IWICComponentInfo_GetFriendlyName(i, 256, s, &n); h = mix(mix(mix(h, &hr, 4), &n, 4), s, 2 * lstrlenW(s));
        n = 0; hr = IWICComponentInfo_GetFriendlyName(i, 0, NULL, &n); h = mix(mix(h, &hr, 4), &n, 4);
        n = 0; hr = IWICComponentInfo_GetFriendlyName(i, 3, s, &n); h = mix(mix(h, &hr, 4), &n, 4);
        if (SUCCEEDED(IUnknown_QueryInterface(u, &IID_IWICBitmapCodecInfo, (void **)&c))) { n = 0; s[0] = 0; hr = IWICBitmapCodecInfo_GetFileExtensions(c, 256, s, &n); h = mix(mix(mix(h, &hr, 4), &n, 4), s, 2 * lstrlenW(s)); IWICBitmapCodecInfo_Release(c); }
        if (SUCCEEDED(IUnknown_QueryInterface(u, &IWICMetadataHandlerInfo_, (void **)&m))) { hr = IWICMetadataHandlerInfo_GetMetadataFormat(m, &g); h = mix(mix(h, &hr, 4), &g, 16); IWICMetadataHandlerInfo_Release(m); }
        IWICComponentInfo_Release(i); IUnknown_Release(u);
    }
    IEnumUnknown_Release(e); return h ^ all << 20;
}
static BYTE pic[4][8192]; static UINT len[4], want[4]; static volatile LONG bad;
static DWORD WINAPI worker(void *a)
{
    IWICImagingFactory *f; CoInitializeEx(0, COINIT_MULTITHREADED); if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, 0, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))) { bad++; return 0; }
    for (int i = 0; i < 100; i++) { int k = (i + (int)(INT_PTR)a) % 4; if (wic(f, pic[k], len[k]) != want[k]) InterlockedIncrement(&bad); }
    IWICImagingFactory_Release(f); return 0;
}
int main(int argc, char **argv)
{
    static const char *what[4] = { "plain PNG", "PNG, 1 note", "PNG, 5 notes", "BMP" };
    int rounds = argc > 1 ? atoi(argv[1]) : 200; IWICImagingFactory *f; ULONG_PTR tok; GpStartup in = { 1 }; LARGE_INTEGER q, a, b; UINT g[4], comp; double ms[2][8]; HANDLE t[4];
    CoInitializeEx(0, COINIT_MULTITHREADED); GdiplusStartup(&tok, &in, 0); QueryPerformanceFrequency(&q);
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, 0, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))) { puts("FAILED: no WIC"); return 1; }
    len[0] = make_png(pic[0], 0); len[1] = make_png(pic[1], 1); len[2] = make_png(pic[2], 5); len[3] = make_bmp(pic[3]);
    for (int pass = 0; pass < 2; pass++)
    {
        if (pass && !regcache_install()) { puts("FAILED: not installed"); return 1; }
        if (!pass) comp = components(f); else for (int i = 0; i < 2; i++) if (components(f) != comp) { puts("FAILED: components differ"); bad++; }
        for (int k = 0; k < 4; k++)
        {
            UINT h = wic(f, pic[k], len[k]), h2 = gdip(pic[k], len[k]);
            if (!pass) { want[k] = h; g[k] = h2; } else if (h != want[k] || h2 != g[k]) { printf("FAILED: %s differs\n", what[k]); bad++; }
            QueryPerformanceCounter(&a); for (int i = 0; i < rounds; i++) if (wic(f, pic[k], len[k]) != want[k]) bad++; QueryPerformanceCounter(&b); ms[pass][k] = (b.QuadPart - a.QuadPart) * 1e3 / q.QuadPart / rounds;
            QueryPerformanceCounter(&a); for (int i = 0; i < rounds; i++) if (gdip(pic[k], len[k]) != g[k]) bad++; QueryPerformanceCounter(&b); ms[pass][k + 4] = (b.QuadPart - a.QuadPart) * 1e3 / q.QuadPart / rounds;
        }
    }
    for (int i = 0; i < 4; i++) t[i] = CreateThread(0, 0, worker, (void *)(INT_PTR)i, 0, 0);
    WaitForMultipleObjects(4, t, TRUE, 60000);
    for (int k = 0; k < 8; k++) printf("%-5s %-13s %7.3f ms  with the cache %7.3f ms\n", k < 4 ? "WIC" : "GDI+", what[k % 4], ms[0][k], ms[1][k]);
    puts(bad ? "FAILED" : "ok"); return !!bad;
}

/* swregcache: Wine's picture library (windowscodecs.dll) without the repeated registry searches.
 *
 * To load a picture, Wine lists the installed decoders from the registry, and for every text note inside a PNG it
 * lists the metadata readers and asks each for its format: dozens of wineserver requests a time, always with the
 * same answers. SOLIDWORKS loads its icons as PNGs with several notes, thousands of them for the Recent window.
 *
 * regcache_install() loads windowscodecs.dll and points its imports of the registry functions here (the import
 * table of that one DLL in this process; nothing on disk). Keys it opens stay open, and names, sub-keys and values
 * read from them are remembered. As soon as the DLL writes to the registry (it registers itself), everything is
 * passed on from then on. Linked into swtaskbar.dll, which SOLIDWORKS loads at startup. Test: tools/tests/wictest.c. */
#include <windows.h>
#include "swregcache.h"

struct entry
{
    struct entry *next;
    UINT hash;
    int kind;                    /* 'o'pen, 'e'num, 'g'et value, 'q'uery value */
    HKEY key;
    DWORD arg;                   /* access, index or flags */
    LSTATUS res;
    DWORD type, size;            /* of the data */
    HKEY opened;
    WCHAR *sub, *name;           /* NULL as passed */
    BYTE *data;
};
#define SLOTS 4096
static struct entry *slots[SLOTS], *handles[SLOTS];     /* handles: 'o' entries by what they opened */
static SRWLOCK lock = SRWLOCK_INIT;
static LONG off;

static LSTATUS (WINAPI *p_open)(HKEY, const WCHAR *, DWORD, REGSAM, HKEY *);
static LSTATUS (WINAPI *p_close)(HKEY);
static LSTATUS (WINAPI *p_enum)(HKEY, DWORD, WCHAR *, DWORD *, DWORD *, WCHAR *, DWORD *, FILETIME *);
static LSTATUS (WINAPI *p_get)(HKEY, const WCHAR *, const WCHAR *, DWORD, DWORD *, void *, DWORD *);
static LSTATUS (WINAPI *p_query)(HKEY, const WCHAR *, DWORD *, DWORD *, BYTE *, DWORD *);
static LSTATUS (WINAPI *p_create)(HKEY, const WCHAR *, DWORD, WCHAR *, DWORD, REGSAM, SECURITY_ATTRIBUTES *, HKEY *, DWORD *);
static LSTATUS (WINAPI *p_delete)(HKEY, const WCHAR *);

static WCHAR fold(WCHAR c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static UINT hash_str(UINT h, const WCHAR *s) { if (!s) return h * 31; for (; *s; s++) h = (h ^ fold(*s)) * 16777619; return h ^ 0x55; }
static BOOL same_str(const WCHAR *a, const WCHAR *b) { if (!a || !b) return a == b; for (; *a && fold(*a) == fold(*b); a++, b++) ; return fold(*a) == fold(*b); }
static UINT hash_key(HKEY k) { return (UINT)((ULONG_PTR)k >> 2) * 2654435761u; }

static WCHAR *copy_str(const WCHAR *s)
{
    int n = s ? lstrlenW(s) + 1 : 0;
    WCHAR *p = n ? HeapAlloc(GetProcessHeap(), 0, n * sizeof(WCHAR)) : NULL;
    if (p) memcpy(p, s, n * sizeof(WCHAR));
    return p;
}

static UINT hash_all(int kind, HKEY key, DWORD arg, const WCHAR *sub, const WCHAR *name)
{
    return hash_str(hash_str((hash_key(key) ^ arg ^ kind) * 16777619, sub), name);
}

/* with the lock held, shared or not */
static struct entry *find(UINT h, int kind, HKEY key, DWORD arg, const WCHAR *sub, const WCHAR *name)
{
    struct entry *e;
    for (e = slots[h % SLOTS]; e; e = e->next)
        if (e->hash == h && e->kind == kind && e->key == key && e->arg == arg && same_str(e->sub, sub) && same_str(e->name, name)) return e;
    return NULL;
}

static BOOL ours(HKEY key)      /* a key kept open here */
{
    struct entry *e;
    for (e = handles[(hash_key(key) >> 8) % SLOTS]; e; e = e->next) if (e->opened == key) return TRUE;
    return FALSE;
}

static struct entry *look(int kind, HKEY key, DWORD arg, const WCHAR *sub, const WCHAR *name, UINT *h, BOOL *known)
{
    struct entry *e;
    *h = hash_all(kind, key, arg, sub, name);
    AcquireSRWLockShared(&lock);
    e = off ? NULL : find(*h, kind, key, arg, sub, name);
    *known = !off && (e || ours(key));
    ReleaseSRWLockShared(&lock);
    return e;                   /* entries are never changed or freed */
}

static void put(struct entry *n)
{
    struct entry *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*e)), *o;
    if (!e) return;
    *e = *n;
    e->sub = copy_str(n->sub);
    e->name = copy_str(n->name);
    if ((n->sub && !e->sub) || (n->name && !e->name)) return;
    if (n->size && !(e->data = HeapAlloc(GetProcessHeap(), 0, n->size))) return;
    if (n->size) memcpy(e->data, n->data, n->size);
    if (e->opened && (o = HeapAlloc(GetProcessHeap(), 0, sizeof(*o))))
    {
        UINT i = (hash_key(e->opened) >> 8) % SLOTS;
        *o = *e;
        o->next = handles[i];
        handles[i] = o;
    }
    e->next = slots[e->hash % SLOTS];
    slots[e->hash % SLOTS] = e;
}

static LSTATUS WINAPI my_open(HKEY key, const WCHAR *name, DWORD options, REGSAM access, HKEY *out)
{
    struct entry *e, n = { 0 };
    BOOL known;

    if (options || access != KEY_READ || !out || !name) return p_open(key, name, options, access, out);
    if ((e = look('o', key, access, name, NULL, &n.hash, &known)))
    {
        *out = e->opened;
        return e->res;
    }
    if (off || (!known && key != HKEY_CLASSES_ROOT)) return p_open(key, name, options, access, out);
    if ((n.res = p_open(key, name, options, access, out))) return n.res;
    AcquireSRWLockExclusive(&lock);
    if ((e = off ? NULL : find(n.hash, 'o', key, access, name, NULL)))     /* another thread was first */
    {
        p_close(*out);
        *out = e->opened;
    }
    else if (!off)
    {
        n.kind = 'o'; n.key = key; n.arg = access; n.sub = (WCHAR *)name; n.opened = *out;
        put(&n);
    }
    ReleaseSRWLockExclusive(&lock);
    return ERROR_SUCCESS;
}

static LSTATUS WINAPI my_close(HKEY key)
{
    BOOL keep;
    AcquireSRWLockShared(&lock);
    keep = ours(key);           /* also when switched off: others still use it */
    ReleaseSRWLockShared(&lock);
    return keep ? ERROR_SUCCESS : p_close(key);
}

static void remember(struct entry *n)
{
    AcquireSRWLockExclusive(&lock);
    if (!off && !find(n->hash, n->kind, n->key, n->arg, n->sub, n->name)) put(n);
    ReleaseSRWLockExclusive(&lock);
}

static LSTATUS WINAPI my_enum(HKEY key, DWORD i, WCHAR *name, DWORD *len, DWORD *reserved, WCHAR *cls, DWORD *cls_len, FILETIME *time)
{
    struct entry *e, n = { 0 };
    WCHAR buf[256];
    BOOL known;

    if (!name || !len || reserved || cls || cls_len || time) return p_enum(key, i, name, len, reserved, cls, cls_len, time);
    if (!(e = look('e', key, i, NULL, NULL, &n.hash, &known)))
    {
        DWORD size = ARRAYSIZE(buf);
        if (!known) return p_enum(key, i, name, len, reserved, cls, cls_len, time);
        n.res = p_enum(key, i, buf, &size, NULL, NULL, NULL, NULL);
        if (n.res && n.res != ERROR_NO_MORE_ITEMS) return p_enum(key, i, name, len, reserved, cls, cls_len, time);
        n.kind = 'e'; n.key = key; n.arg = i;
        if (!n.res) { n.data = (BYTE *)buf; n.size = (size + 1) * sizeof(WCHAR); }
        remember(&n);
        e = &n;
    }
    if (e->res) return e->res;
    if (*len < e->size / sizeof(WCHAR)) return ERROR_MORE_DATA;
    memcpy(name, e->data, e->size);
    *len = e->size / sizeof(WCHAR) - 1;
    return ERROR_SUCCESS;
}

static LSTATUS give(const struct entry *e, DWORD *type, void *data, DWORD *size)
{
    DWORD room = size ? *size : 0;
    if (e->res) return e->res;
    if (type) *type = e->type;
    if (size) *size = e->size;
    if (!data) return ERROR_SUCCESS;
    if (room < e->size) return ERROR_MORE_DATA;
    memcpy(data, e->data, e->size);
    return ERROR_SUCCESS;
}

/* RegGetValue ('g') and RegQueryValueEx ('q') */
static LSTATUS value(int kind, HKEY key, const WCHAR *sub, const WCHAR *name, DWORD flags, DWORD *type, void *data, DWORD *size)
{
    struct entry *e, n = { 0 };
    BYTE buf[2048];
    BOOL known;

    if (!(data && !size) && !(flags & RRF_ZEROONFAILURE) && !(e = look(kind, key, flags, sub, name, &n.hash, &known)) && known)
    {
        n.size = sizeof(buf);
        n.res = kind == 'g' ? p_get(key, sub, name, flags, &n.type, buf, &n.size) : p_query(key, name, NULL, &n.type, buf, &n.size);
        if (!n.res || n.res == ERROR_FILE_NOT_FOUND)
        {
            if (n.res) n.size = 0;
            n.kind = kind; n.key = key; n.arg = flags; n.sub = (WCHAR *)sub; n.name = (WCHAR *)name; n.data = buf;
            remember(&n);
            e = &n;
        }
    }
    else if ((data && !size) || (flags & RRF_ZEROONFAILURE)) e = NULL;
    if (e) return give(e, type, data, size);
    return kind == 'g' ? p_get(key, sub, name, flags, type, data, size) : p_query(key, name, NULL, type, data, size);
}

static LSTATUS WINAPI my_get(HKEY key, const WCHAR *sub, const WCHAR *name, DWORD flags, DWORD *type, void *data, DWORD *size)
{
    return value('g', key, sub, name, flags, type, data, size);
}

static LSTATUS WINAPI my_query(HKEY key, const WCHAR *name, DWORD *reserved, DWORD *type, BYTE *data, DWORD *size)
{
    if (reserved) return p_query(key, name, reserved, type, data, size);
    return value('q', key, NULL, name, 0, type, data, size);
}

static void switch_off(void)
{
    AcquireSRWLockExclusive(&lock);
    off = 1;
    ReleaseSRWLockExclusive(&lock);
}

static LSTATUS WINAPI my_create(HKEY key, const WCHAR *name, DWORD r, WCHAR *cls, DWORD options, REGSAM access, SECURITY_ATTRIBUTES *sa, HKEY *out, DWORD *disp)
{
    switch_off();
    return p_create(key, name, r, cls, options, access, sa, out, disp);
}

static LSTATUS WINAPI my_delete(HKEY key, const WCHAR *name) { switch_off(); return p_delete(key, name); }

int regcache_install(void)
{
    static const struct { const char *name; void *mine; void *orig; } fn[] = {
        { "RegOpenKeyExW", my_open, &p_open }, { "RegCloseKey", my_close, &p_close }, { "RegEnumKeyExW", my_enum, &p_enum },
        { "RegGetValueW", my_get, &p_get }, { "RegQueryValueExW", my_query, &p_query },
        { "RegCreateKeyExW", my_create, &p_create }, { "RegDeleteTreeW", my_delete, &p_delete } };
    BYTE *mod = (BYTE *)LoadLibraryW(L"windowscodecs.dll");      /* stays loaded */
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    void **site[ARRAYSIZE(fn)] = { 0 };
    DWORD old;
    UINT i;

    if (!mod || p_open) return 0;
    nt = (IMAGE_NT_HEADERS *)(mod + ((IMAGE_DOS_HEADER *)mod)->e_lfanew);
    if (!nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) return 0;
    for (imp = (void *)(mod + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress); imp->Name; imp++)
    {
        IMAGE_THUNK_DATA *name = (void *)(mod + imp->OriginalFirstThunk), *addr = (void *)(mod + imp->FirstThunk);
        if (!imp->OriginalFirstThunk || lstrcmpiA((char *)mod + imp->Name, "advapi32.dll")) continue;
        for (; name->u1.AddressOfData; name++, addr++)
            if (!IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal))
                for (i = 0; i < ARRAYSIZE(fn); i++)
                    if (!lstrcmpA((char *)((IMAGE_IMPORT_BY_NAME *)(mod + name->u1.AddressOfData))->Name, fn[i].name)) site[i] = (void **)&addr->u1.Function;
    }
    /* all or nothing: a key kept open must not reach the real RegCloseKey, and a write must be noticed */
    for (i = 0; i < ARRAYSIZE(fn); i++) if (!site[i]) return 0;
    for (i = 0; i < ARRAYSIZE(fn); i++) *(void **)fn[i].orig = *site[i];
    /* RegCloseKey first: from the first kept key on it must know them */
    for (i = 0; i < ARRAYSIZE(fn); i++)
    {
        UINT k = i == 0 ? 1 : i == 1 ? 0 : i;
        if (!VirtualProtect(site[k], sizeof(void *), PAGE_READWRITE, &old)) { switch_off(); return 0; }
        InterlockedExchangePointer(site[k], fn[k].mine);
        VirtualProtect(site[k], sizeof(void *), old, &old);
    }
    return 1;
}

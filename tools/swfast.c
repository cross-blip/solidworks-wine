/* swfast.so: answers Wine's window-tree questions inside SOLIDWORKS instead of asking the wineserver.
 *
 * After every message SOLIDWORKS (MFC's idle processing) walks all of its child windows with
 * GetTopWindow/GetWindow to refresh toolbar buttons. Wine has no local copy of the window order, so
 * each step is a get_window_tree request to the single-threaded wineserver: about 1,700 requests and
 * 11 ms after each API call or click, against about 1 ms on Windows.
 *
 * Wine's unix libraries (win32u.so, winex11.so) import wine_server_call from ntdll.so, so a preloaded
 * library that defines it sees every request they make. This one keeps, per top-level window of this
 * process, a snapshot of the child windows in Z order. One get_window_list request renews the whole
 * snapshot; get_window_tree requests for child windows are then answered from it.
 *
 * When a snapshot is thrown away (gen changes):
 *   - this process creates, destroys, re-parents or re-orders a window (seen here, exact);
 *   - a window message arrives, so what another process did before sending it is seen;
 *   - it is older than MAX_AGE_MS: a child window of another process (WebView2) may have moved.
 * After that the first PASS questions still go to the server: code that asks one question between
 * changes must not pay for a whole snapshot. Top-level windows and the desktop are never answered here.
 *
 * Loaded by sw-wine through LD_PRELOAD. Request numbers differ between Wine versions, so sw-wine
 * reads them from the wineserver in use (tools/server-requests.py) and passes them in SWFAST_REQ;
 * without it, or in other programs, every request goes straight through.
 *
 * SWFAST_REQ   tree=N,list=N,create=N,destroy=N,parent=N,owner=N,pos=N,message=N
 * SWFAST_PROC  part of the program's name to switch on for (default sldworks.exe; "all")
 * SWFAST=0     answer nothing, but still count with SWFAST_STAT
 * SWFAST_STAT  file prefix: count and time every request, by number, in <prefix>.<pid>
 *              (tools/perf/swperf.py calls prints it) */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

unsigned int wine_server_call(void *req);

#define MAX_AGE_MS 4
#define PASS 8
#define TABLE 16384            /* hash slots, a power of two */
#define MAX_LIST 8192          /* windows in one snapshot */
#define ROOTS 1024             /* top-level windows; SOLIDWORKS has about 100, and popups come and go */
#define NREQ 1024
#define SWP_NOZORDER 4

/* the parts of Wine's server protocol used here (include/wine/server_protocol.h, server.h) */
struct request
{
    union
    {
        struct { int req; uint32_t request_size, reply_size; } hdr;
        struct { int req; uint32_t request_size, reply_size, handle; } tree;             /* also destroy, parent, owner */
        struct { int req; uint32_t request_size, reply_size, desktop, handle, tid; int children; } list;
        struct { int req; uint32_t request_size, reply_size; uint16_t swp_flags; } pos;
        struct { uint32_t error, reply_size, parent, owner, next, prev, first_sib, last_sib, first, last; } tree_reply;
        struct { uint32_t error, reply_size; int count; } list_reply;
        int max_size[16];
    } u;
    unsigned int data_count;
    void *reply_data;
    struct { const void *ptr; uint32_t size; } data[5];
};

struct node { uint32_t h, parent, owner, next, prev, first, last, epoch; int root; };   /* root: index, or TOP */
struct root { uint32_t h, epoch, asked; uint64_t gen, time; };
#define TOP (-1)              /* the desktop, or another window without a parent */

static unsigned int (*real)(void *);
static int state;             /* 0 = not set up, 1 = pass everything, 2 = on */
static int R_tree = -1, R_list = -1, R_create = -1, R_destroy = -1, R_parent = -1, R_owner = -1, R_pos = -1, R_message = -1;
static struct { uint64_t count, ns, answered; } *stat_;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER, setup_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t gen = 1;      /* changes whenever a snapshot may be out of date */
static struct node table[TABLE];
static struct root roots[ROOTS];
static uint32_t used, full, epoch, bad, list_buf[MAX_LIST];
/* windows whose parent or owner this process changed, forgotten at the next locked use */
static uint32_t dirty[256], dirty_head, dirty_tail;

static uint64_t now_ns(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }

static int find_ntdll(struct dl_phdr_info *i, size_t size, void *out)
{
    size_t n = i->dlpi_name ? strlen(i->dlpi_name) : 0;
    (void)size;
    if (n < 9 || strcmp(i->dlpi_name + n - 9, "/ntdll.so")) return 0;
    snprintf(out, 4096, "%s", i->dlpi_name);
    return 1;
}

static void setup(void)
{
    char path[4096] = "", cmd[1024] = "", *p, *env = getenv("SWFAST_REQ"), *prefix = getenv("SWFAST_STAT");
    const char *want = getenv("SWFAST_PROC"), *on = getenv("SWFAST");
    int fd, next = 1;
    void *lib;

    pthread_mutex_lock(&setup_lock);
    if (state) goto done;
    dl_iterate_phdr(find_ntdll, path);
    if (!(lib = dlopen(path, RTLD_LAZY | RTLD_NOLOAD)) || !(real = dlsym(lib, "wine_server_call")) || real == wine_server_call)
    {
        static const char msg[] = "swfast: Wine's ntdll.so not found\n";
        if (write(2, msg, sizeof(msg) - 1)) {}
        abort();                      /* no way to reach the server */
    }
    if ((fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC)) >= 0)
    {
        if (read(fd, cmd, sizeof(cmd) - 1) < 0) cmd[0] = 0;       /* argv[0]: the program's Windows path */
        close(fd);
    }
    if (!want || !*want) want = "sldworks.exe";
    if (strcmp(want, "all") && !strcasestr(cmd, want)) goto set;
    if (env)
    {
        static const struct { const char *name; int *num; } names[] = { {"tree=", &R_tree}, {"list=", &R_list}, {"create=", &R_create},
            {"destroy=", &R_destroy}, {"parent=", &R_parent}, {"owner=", &R_owner}, {"pos=", &R_pos}, {"message=", &R_message} };
        unsigned i, found = 0;
        for (i = 0; i < sizeof(names) / sizeof(*names); i++)
            if ((p = strstr(env, names[i].name)) && (p == env || p[-1] == ',')) { *names[i].num = atoi(p + strlen(names[i].name)); found++; }
        if (found == i && !(on && !strcmp(on, "0"))) next = 2;
    }
    if (prefix && *prefix)
    {
        snprintf(path, sizeof(path), "%s.%d", prefix, getpid());
        if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) >= 0)
        {
            void *m = MAP_FAILED;
            if (!ftruncate(fd, NREQ * sizeof(*stat_))) m = mmap(0, NREQ * sizeof(*stat_), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m != MAP_FAILED) stat_ = m;
            close(fd);
        }
    }
set:
    __atomic_store_n(&state, next, __ATOMIC_RELEASE);
done:
    pthread_mutex_unlock(&setup_lock);
}

/* ---- the table; everything below runs with lock held ---- */
static struct node *slot(uint32_t h)
{
    uint32_t i = (h * 2654435761u) >> 18;
    while (table[i].h && table[i].h != h) i = (i + 1) & (TABLE - 1);
    return &table[i];
}

static void forget_all(void)
{
    memset(table, 0, sizeof(table));
    memset(roots, 0, sizeof(roots));
    used = full = 0;
}

static unsigned int ask_tree(uint32_t h, struct request *r)
{
    memset(&r->u, 0, sizeof(r->u));
    r->u.tree.req = R_tree;
    r->u.tree.handle = h;
    r->data_count = 0;
    return real(r);
}

/* remember a window's parent and owner; NULL if it has gone, or there are too many */
static struct node *learn(uint32_t h, const struct request *reply, int depth)
{
    struct node *n = slot(h), *p;
    struct request r;
    uint32_t parent, owner;
    int root = -2, i;

    if (n->h) return n;
    if (depth > 100) return NULL;
    if (used > TABLE / 2) { full = 1; return NULL; }
    if (!reply)
    {
        if (ask_tree(h, &r)) return NULL;
        reply = &r;
    }
    parent = reply->u.tree_reply.parent;
    owner = reply->u.tree_reply.owner;
    if (!parent) root = TOP;
    else
    {
        if (!(p = learn(parent, NULL, depth + 1))) return NULL;
        if (p->root != TOP) root = p->root;
        else                                    /* h is a top-level window: a root */
        {
            for (i = 0; i < ROOTS && roots[i].h; i++) ;
            if (i == ROOTS) { full = 1; return NULL; }
            memset(&roots[i], 0, sizeof(roots[i]));
            roots[i].h = h;
            root = i;
        }
    }
    n = slot(h);                                /* learn(parent) may have filled the old slot */
    memset(n, 0, sizeof(*n));
    n->h = h;
    n->parent = parent;
    n->owner = owner;
    n->root = root;
    used++;
    return n;
}

/* renew a root's snapshot; 0 if that is not possible now */
static int renew(struct root *r)
{
    static struct node *stack[MAX_LIST + 1];
    struct request q;
    struct node *n, *top;
    uint64_t g = __atomic_load_n(&gen, __ATOMIC_ACQUIRE), t = now_ns(CLOCK_MONOTONIC_COARSE);
    int i, sp = 0;

    memset(&q.u, 0, sizeof(q.u));
    q.u.list.req = R_list;
    q.u.list.handle = r->h;
    q.u.list.children = 1;
    q.u.list.reply_size = sizeof(list_buf);
    q.data_count = 0;
    q.reply_data = list_buf;
    if (real(&q) || q.u.list_reply.count > MAX_LIST) { forget_all(); return 0; }

    r->epoch = ++epoch;
    n = slot(r->h);
    n->first = n->last = 0;
    n->epoch = epoch;
    stack[0] = n;
    for (i = 0; i < q.u.list_reply.count; i++)
    {
        /* the list is depth first in Z order, so a window's parent is on the stack */
        if (!(n = learn(list_buf[i], NULL, 0)))
        {
            if (full) { forget_all(); return 0; }
            r->epoch = ++epoch;                  /* it went away just now: next time */
            return 0;
        }
        while (sp >= 0 && stack[sp]->h != n->parent) sp--;
        if (sp < 0) { forget_all(); if (++bad > 100) __atomic_store_n(&state, 1, __ATOMIC_RELEASE); return 0; }
        top = stack[sp];
        n->prev = top->last;
        n->next = n->first = n->last = 0;
        n->root = r - roots;
        n->epoch = r->epoch;
        if (top->last) slot(top->last)->next = n->h;
        else top->first = n->h;
        top->last = n->h;
        stack[++sp] = n;
    }
    r->gen = g;
    r->time = t;
    r->asked = 0;
    return 1;
}

static void forget_dirty(void)
{
    uint32_t head = __atomic_load_n(&dirty_head, __ATOMIC_ACQUIRE);

    /* full: of closed windows, mostly. Start again, or the new ones would go to the server from now on */
    if (head == dirty_tail && !full) return;
    /* removing one entry would break the hash chains, and whole subtrees may have moved */
    dirty_tail = head;
    forget_all();
}

/* answer a get_window_tree request; 0 = the server has to */
static int answer(struct request *q)
{
    struct node *n = slot(q->u.tree.handle), *p;
    struct root *r;

    if (!n->h || n->root == TOP || n->h == roots[n->root].h) return 0;
    r = &roots[n->root];
    if (r->gen != __atomic_load_n(&gen, __ATOMIC_ACQUIRE) ||
        now_ns(CLOCK_MONOTONIC_COARSE) - r->time > MAX_AGE_MS * 1000000ull)
    {
        if (r->asked++ < PASS) return 0;
        if (!renew(r)) return 0;
        n = slot(q->u.tree.handle);
        if (!n->h) return 0;
    }
    if (n->epoch != r->epoch) return 0;           /* not in the Z order: never shown yet */
    p = slot(n->parent);
    memset(&q->u, 0, sizeof(q->u));
    q->u.tree_reply.parent = n->parent;
    q->u.tree_reply.owner = n->owner;
    q->u.tree_reply.next = n->next;
    q->u.tree_reply.prev = n->prev;
    q->u.tree_reply.first_sib = p->first;
    q->u.tree_reply.last_sib = p->last;
    q->u.tree_reply.first = n->first;
    q->u.tree_reply.last = n->last;
    return 1;
}

static unsigned int call(struct request *q, int *answered)
{
    int num = q->u.hdr.req, flags;
    unsigned int ret;
    uint32_t h;

    if (num == R_tree)
    {
        h = q->u.tree.handle;
        /* a thread stopped (or ended) while it holds the lock must not stop the others */
        if (pthread_mutex_trylock(&lock)) return real(q);
        forget_dirty();
        if ((*answered = answer(q))) ret = 0;
        else if (!(ret = real(q))) learn(h, q, 0);
        pthread_mutex_unlock(&lock);
        return ret;
    }
    if (num == R_pos)
    {
        flags = q->u.pos.swp_flags;
        ret = real(q);
        if (!(flags & SWP_NOZORDER)) __atomic_add_fetch(&gen, 1, __ATOMIC_RELEASE);
        return ret;
    }
    if (num == R_parent || num == R_owner)
    {
        h = q->u.tree.handle;
        ret = real(q);
        dirty[__atomic_fetch_add(&dirty_head, 1, __ATOMIC_RELEASE) & 255] = h;
        __atomic_add_fetch(&gen, 1, __ATOMIC_RELEASE);
        return ret;
    }
    ret = real(q);
    if (num == R_create || num == R_destroy || (num == R_message && !ret)) __atomic_add_fetch(&gen, 1, __ATOMIC_RELEASE);
    return ret;
}

__attribute__((visibility("default"))) unsigned int wine_server_call(void *req)
{
    struct request *q = req;
    int num = q->u.hdr.req, st, answered = 0;
    unsigned int ret;
    uint64_t t = 0;

    if (__builtin_expect(!(st = __atomic_load_n(&state, __ATOMIC_ACQUIRE)), 0)) { setup(); st = state; }
    if (st == 1 && !stat_) return real(req);
    if (stat_) t = now_ns(CLOCK_MONOTONIC);
    ret = st == 2 ? call(q, &answered) : real(req);
    if (stat_ && (unsigned)num < NREQ)
    {
        __atomic_add_fetch(&stat_[num].count, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stat_[num].ns, now_ns(CLOCK_MONOTONIC) - t, __ATOMIC_RELAXED);
        if (answered) __atomic_add_fetch(&stat_[num].answered, 1, __ATOMIC_RELAXED);
    }
    return ret;
}

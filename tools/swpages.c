/* swpages.so: Wine processes share one copy of the big program files they load.
 *
 * Windows program files keep their sections at 512-byte file positions. Linux can only map a file from a
 * page (4096 byte) position, so Wine's map_file_into_view gets EINVAL from mmap() and reads the section into
 * private memory instead: every web panel process of SOLIDWORKS held its own 250 MB libcef.dll or 330 MB
 * msedge.dll, together over half of the memory, and none of it could be dropped without swap.
 *
 * This library, preloaded by sw-wine, makes that mmap() work: the section is copied once to a file of its own
 * in SWPAGES_DIR, where it starts on a page, and that file is mapped, private (copy-on-write) as asked for.
 * The program files stay as they are. Whatever goes wrong, the answer is the old EINVAL and Wine reads as before.
 *
 * A copy is named after the inode, size and times of its program file, so an updated file gets new copies;
 * sw-wine deletes the ones not used for a month. Copies are never written to again: a running SOLIDWORKS has
 * them mapped. Off without SWPAGES_DIR (SW_PAGES=0). Test: tools/tests/test_swpages.sh. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PAGE 4096
#define SMALLEST (256 << 10)      /* below this a copy saves less than it costs in files */

static int make_copy(int fd, off_t offset, size_t size, const char *path)
{
    char tmp[600];
    int out, ok;
    size_t left = size;

    snprintf(tmp, sizeof(tmp), "%s.%ld", path, syscall(SYS_gettid));
    if ((out = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0400)) < 0) return 0;
    while (left)
    {
        ssize_t n = sendfile(out, fd, &offset, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;             /* the last page may reach past the end of the file: zeros */
        left -= n;
    }
    /* on the disk before it has its name: after a power cut a copy is there whole or not at all */
    ok = left < PAGE && !ftruncate(out, size) && !fsync(out);
    close(out);
    /* link, not rename: of two processes at once the second takes the first one's copy, so they share it */
    ok = ok && (!link(tmp, path) || errno == EEXIST);
    unlink(tmp);
    return ok;
}

static void *map_copy(void *addr, size_t size, int prot, int flags, int fd, off_t offset)
{
    const char *dir = getenv("SWPAGES_DIR");
    char path[560];
    struct stat st, c;
    void *ret = MAP_FAILED;
    int copy;

    if (!dir || !*dir || fstat(fd, &st) || !S_ISREG(st.st_mode)) return MAP_FAILED;
    if ((size_t)snprintf(path, sizeof(path), "%s/%lx-%lx-%lx.%lx-%lx.%lx-%lx-%zx", dir, (long)st.st_ino, (long)st.st_size,
                         (long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec, (long)st.st_ctim.tv_sec, (long)st.st_ctim.tv_nsec,
                         (long)offset, size) >= sizeof(path)) return MAP_FAILED;
    if ((copy = open(path, O_RDONLY | O_CLOEXEC)) < 0 && errno == ENOENT && make_copy(fd, offset, size, path))
        copy = open(path, O_RDONLY | O_CLOEXEC);
    if (copy < 0) return MAP_FAILED;
    if (!fstat(copy, &c) && (size_t)c.st_size == size)
        ret = (void *)syscall(SYS_mmap, addr, size, prot, flags, copy, 0);
    close(copy);
    return ret;
}

__attribute__((visibility("default")))
void *mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset)
{
    if (!(offset & (PAGE - 1))) return (void *)syscall(SYS_mmap, addr, size, prot, flags, fd, offset);
    if (fd >= 0 && offset > 0 && size >= SMALLEST && !(size & (PAGE - 1)) &&
            (flags & (MAP_FIXED | MAP_TYPE)) == (MAP_FIXED | MAP_PRIVATE))
    {
        void *ret = map_copy(addr, size, prot, flags, fd, offset);
        if (ret != MAP_FAILED) return ret;
    }
    errno = EINVAL;
    return MAP_FAILED;
}

__attribute__((visibility("default"), alias("mmap")))
void *mmap64(void *addr, size_t size, int prot, int flags, int fd, off_t offset);

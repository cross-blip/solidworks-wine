#!/bin/bash
# swpages.so: a program file's section at a 512-byte file position is mapped like the bytes in the file, and
# processes share the copy. Without it, or when no copy can be made, mmap() refuses as before. Needs no Wine.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'chmod -R u+w "$T"; rm -rf "$T"' EXIT
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o "$T/swpages.so" swpages.c
cat > "$T/main.c" <<'C'
/* main FILE OFFSET SIZE: map as Wine's map_file_into_view does; prints "refused", or the inode that is mapped */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    long off = atol(argv[argc - 2]), size = atol(argv[argc - 1]); int fd = open(argv[1], O_RDONLY);
    char *want = calloc(1, size), *at = mmap(0, size + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *p, line[999];
    unsigned long a, b; long ino; FILE *f;
    p = mmap(at + 4096, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE, fd, off);
    if (p == MAP_FAILED) return printf("refused %d\n", errno == EINVAL), 0;
    if (pread(fd, want, size, off) < 0 || p != at + 4096 || memcmp(p, want, size)) return puts("DIFFERENT"), 1;
    if (at[4095] || p[size]) return puts("NEIGHBOUR"), 1;
    f = fopen("/proc/self/maps", "r");
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%lx-%lx %*s %*s %*s %ld", &a, &b, &ino) == 3 && a <= (unsigned long)p && (unsigned long)p < b) printf("%ld\n", ino);
    memset(p, 0x55, size);                       /* relocations and variables: must stay in this process */
    if (mprotect(p, size, PROT_READ | PROT_EXEC)) return puts("NOEXEC"), 1;
    return 0;
}
C
gcc -O2 -Wall -o "$T/main" "$T/main.c"
is() { [ "$2" = "$3" ] || { echo "FAILED: $1 ($2, expected $3)"; exit 1; }; }
files() { find "$T/c" -type f | wc -l; }
run() { LD_PRELOAD="$T/swpages.so" SWPAGES_DIR="${DIR-$T/c}" "$T/main" "$@"; }
mkdir "$T/c"
head -c 3000000 /dev/urandom > "$T/f"                                  # 3000000 - 1536 is no whole page: the end is zeros
is "without swpages" "$("$T/main" "$T/f" 1536 1048576)" "refused 1"
is "no folder given" "$(DIR= run "$T/f" 1536 1048576)" "refused 1"
is "a small section" "$(run "$T/f" 1536 65536)" "refused 1"; is "makes no copy" "$(files)" 0
for i in 1 2 3 4 5 6 7 8; do run "$T/f" 1536 2998272 > "$T/o$i" & done; wait      # a cold start: all at once
cat "$T"/o? | sort -u > "$T/o"; is "eight processes, one copy" "$(wc -l < "$T/o")" 1; is "one file" "$(files)" 1
is "that copy" "$(cat "$T/o")" "$(find "$T/c" -type f -printf %i)"
is "still whole after writes to the mapping" "$(run "$T/f" 1536 2998272)" "$(cat "$T/o")"
run "$T/f" 4608 524288 > /dev/null; is "another section" "$(files)" 2
head -c 3000000 /dev/urandom > "$T/g"; touch -r "$T/f" "$T/g"; cat "$T/g" > "$T/f"; touch -r "$T/g" "$T/f"      # same inode, size and time
run "$T/f" 1536 2998272 > /dev/null; is "a changed program file" "$(files)" 3
for f in $(find "$T/c" -type f); do chmod u+w "$f"; truncate -s 4096 "$f"; done
is "a damaged copy is not used" "$(run "$T/f" 1536 2998272)" "refused 1"
rm -f "$T"/c/*; chmod 500 "$T/c"; is "a folder that can't be written" "$(run "$T/f" 1536 2998272)" "refused 1"
chmod 700 "$T/c"; is "a full disk" "$(ulimit -f 1000; trap '' XFSZ; run "$T/f" 1536 2998272)" "refused 1"; is "leaves nothing behind" "$(files)" 0
echo ok

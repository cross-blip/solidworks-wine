#!/usr/bin/env python3
"""Print the server request numbers swfast.so needs, read from the wineserver in use.

usage: server-requests.py WINESERVER            SWFAST_REQ's value (tree=..,list=..,...)
       server-requests.py --all WINESERVER      every request: number and name

Wine numbers its server requests in the order of server/protocol.def, which changes between
versions. The wineserver holds the names in that order (req_names, for its debug trace): an array of
string pointers that starts with "new_process". Exits non-zero if it is not found.
"""
import struct
import sys

WANT = {"tree": "get_window_tree", "list": "get_window_list", "create": "create_window", "destroy": "destroy_window",
        "parent": "set_parent", "owner": "set_window_owner", "pos": "set_window_pos", "message": "get_message"}


def requests(path):
    """[name of request 0, name of request 1, ...]"""
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"\x7fELF" or d[4] != 2:
        raise ValueError("not a 64-bit ELF file")
    phoff = struct.unpack_from("<Q", d, 0x20)[0]
    size, num = struct.unpack_from("<HH", d, 0x36)
    segs, dyn = [], None
    for i in range(num):
        typ, _, off, va, _, fsz = struct.unpack_from("<IIQQQQ", d, phoff + i * size)
        if typ == 1:
            segs.append((off, va, fsz))
        elif typ == 2:
            dyn = (off, fsz)

    def off(va):
        for o, v, n in segs:
            if v <= va < v + n:
                return va - v + o
        return None

    # pointers are filled in at load: from RELA entries, else (RELR, or not PIE) already in the file
    tags = dict(struct.unpack_from("<qQ", d, dyn[0] + i) for i in range(0, dyn[1], 16)) if dyn else {}
    rela = {}
    if tags.get(7):
        for i in range(0, tags.get(8, 0), 24):
            where, info, add = struct.unpack_from("<QQq", d, off(tags[7]) + i)
            if info & 0xffffffff == 8:              # R_X86_64_RELATIVE
                rela[where] = add

    def text(va):
        o = off(va) if va else None
        if o is None:
            return None
        s = d[o:d.find(b"\0", o)]
        return s.decode() if 0 < len(s) < 64 and s.replace(b"_", b"a").isalnum() else None

    first = [o + v - f for f, v, n in segs for o in finditer(d, b"\0new_process\0", f, f + n)]
    first = {x + 1 for x in first}
    for f, v, n in segs:
        for o in range(f + (-v % 8), f + n - 8, 8):
            va = o - f + v
            if rela.get(va, struct.unpack_from("<Q", d, o)[0]) not in first:
                continue
            names = []
            while True:
                x = va + 8 * len(names)
                s = text(rela.get(x, struct.unpack_from("<Q", d, off(x))[0]) if off(x) is not None else 0)
                if not s:
                    break
                names.append(s)
            if len(names) > 200:
                return names
    raise ValueError("no request name table")


def finditer(d, s, a, b):
    i = d.find(s, a, b)
    while i >= 0:
        yield i
        i = d.find(s, i + 1, b)


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[1] != "--all"):
        sys.exit(__doc__)
    try:
        names = requests(sys.argv[-1])
        if len(sys.argv) == 3:
            print("\n".join("%d %s" % x for x in enumerate(names)))
        else:
            print(",".join("%s=%d" % (k, names.index(v)) for k, v in WANT.items()))
    except (ValueError, OSError) as e:
        sys.exit("server-requests: %s: %s" % (sys.argv[-1], e))

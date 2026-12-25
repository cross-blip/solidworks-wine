#!/usr/bin/env python3
"""OpenGL rendering into 24-bit bitmaps in Wine's win32u.so.

usage: patch-win32u-dib24.py IN.so OUT.so      (IN: normally already patch-win32u.py'd)

flush_memory_dc() (Wine 11.22, the same in Wine's master on 2026-12-24) copies between a memory DC's
bitmap and its OpenGL surface as if every bitmap had 4 bytes per pixel. SOLIDWORKS renders its picture
exports and the previews in its files into 24-bit bitmaps: they came out as several slanted, striped copies.
Now a 24-bit bitmap is copied as GL_BGR with rows of (3 * width + 3) & ~3 bytes; all others as before.

The code goes into a new segment at the end of the file, made from the PT_NOTE header: the executable segment
has no room left. Exits non-zero, writing nothing, if the build does not look as expected.
"""
import re, struct, sys

# mov 0x10(%r14),%rdi (last use of context); shr $2,%eax; div %r13d; mov %r12,%rsi; mov %eax,%r15d; call make_thread_context_current
SIZE = re.compile(rb'\x8b\x85\xb4\xfb\xff\xff\x44\x8b\xad\xa4\xfb\xff\xff\x31\xd2\x4c\x8b\x63\x68\x49\x8b\x7e\x10'
                  rb'(\xc1\xe8\x02\x41\xf7\xf5\x4c\x89\xe6\x41\x89\xc7)\xe8', re.S)
# the three GL_BGRA arguments: glTexSubImage2D, glDrawPixels, glReadPixels -> %r14, which the stub sets
FORMATS = ((b'\x68\xe1\x80\x00\x00', b'\x41\x56'), (b'\x41\xb8\xe1\x80\x00\x00', b'\x45\x89\xf0'), (b'\xba\xe1\x80\x00\x00', b'\x44\x89\xf2'))
NOPS = {3: b'\x0f\x1f\x00', 2: b'\x66\x90', 7: b'\x0f\x1f\x80\x00\x00\x00\x00'}
STUB = bytes.fromhex(
    '41bee1800000'          # mov $GL_BGRA,%r14d
    '428d0cad00000000'      # lea 0(,%r13,4),%ecx         bytes per row
    '6683bdaefbffff18'      # cmpw $24,-0x452(%rbp)       info.bmiHeader.biBitCount
    '750c'                  # jne 1f
    '438d4c6d03'            # lea 3(%r13,%r13,2),%ecx
    '83e1fc'                # and $-4,%ecx
    '41ffce' '90'           # dec %r14d                   GL_BGR
    '31d2f7f1'              # 1: xor %edx,%edx; div %ecx  biSizeImage / row
    '4189c7'                # mov %eax,%r15d              height
    '4c89e6c3')             # mov %r12,%rsi; ret


def main(src, dst):
    d = bytearray(open(src, 'rb').read())
    if d[:4] != b'\x7fELF' or d[4] != 2:
        return 'not a 64-bit ELF file'
    sites = list(SIZE.finditer(d))
    if len(sites) != 1:
        return 'flush_memory_dc not found (%d)' % len(sites)
    site, end = sites[0].start(1), sites[0].start(1) + 0x180
    args = [d.find(old, site, end) for old, _ in FORMATS]
    if -1 in args or any(d.count(old, site, end) != 1 for old, _ in FORMATS):
        return 'the GL_BGRA arguments are not where they were'
    phoff = struct.unpack_from('<Q', d, 0x20)[0]
    size, num = struct.unpack_from('<HH', d, 0x36)
    heads = [(phoff + i * size, *struct.unpack_from('<IIQQQQQQ', d, phoff + i * size)) for i in range(num)]
    loads, notes = [h for h in heads if h[1] == 1], [h for h in heads if h[1] == 4]
    if not notes or notes[0][0] < loads[-1][0] or loads[0][3:5] != (0, 0):
        return 'no PT_NOTE header after the segments'
    off = (len(d) + 0xfff) & ~0xfff
    va = (max(h[4] + h[7] for h in loads) + 0xfff) & ~0xfff
    d += bytes(off - len(d)) + STUB
    struct.pack_into('<IIQQQQQQ', d, notes[0][0], 1, 5, off, va, va, len(STUB), len(STUB), 0x1000)
    d[site:site + 12] = b'\xe8' + struct.pack('<i', va - (site + 5)) + NOPS[7]
    for at, (old, new) in zip(args, FORMATS):
        d[at:at + len(old)] = new + NOPS[len(old) - len(new)]
    open(dst, 'wb').write(d)
    print('%s: 24-bit bitmaps (site %#x, stub %#x)' % (dst, site, va))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    err = main(*sys.argv[1:])
    if err:
        sys.exit('patch-win32u-dib24: ' + err)

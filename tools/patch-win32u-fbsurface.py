#!/usr/bin/env python3
"""Wine's framebuffer surfaces for every GL window, without EmulateModeset.

usage: patch-win32u-fbsurface.py IN.so OUT.so      (IN: win32u.so, normally already patch-win32u.py'd)

NVIDIA mode needs Wine's framebuffer surfaces (an FBO with separate front and back buffers,
presented with a real swap): SOLIDWORKS draws into the front buffer and presents with glFlush,
which PRIME offload never shows. Wine only uses them with the EmulateModeset option, and that
option also makes the process report emulated display modes: after a display was unplugged,
SOLIDWORKS' process kept writing the old 3440 x 1440 mode for the remaining display into the
shared display settings, every Wine program then saw the wrong layout, and Wine hid the
SOLIDWORKS window as off-screen. This patch turns on only the GL part, in
get_window_unused_drawable():
  A. the client surface is offscreen (`raw || emulate_modeset` becomes true: `or (%rax),%ecx`,
     which reads emulate_modeset, becomes `inc %ecx`, which leaves the raw flag + 1, never 0);
  B. the drawable is wrapped in a framebuffer surface (the `je` after `test emulate_modeset` is
     replaced by a 6-byte nop).
Raw (non-DPI-scaled) windows are unchanged. Exits non-zero, writing nothing, if the build does
not look as expected.
"""
import re, struct, sys

# A: lea emulate_modeset,%rax; mov %r14d,%ecx; xor %edx,%edx; mov %ebx,%esi; mov %r12,%rdi; or (%rax),%ecx; setne %dl; call get_unused_client_surface
SITE_A = re.compile(rb'\x48\x8d\x05(....)\x44\x89\xf1\x31\xd2\x89\xde\x4c\x89\xe7(\x0b\x08)\x0f\x95\xc2\xe8', re.S)
# B: test %r14d,%r14d; jne ..; lea emulate_modeset,%rax; mov (%rax),%eax; test %eax,%eax; je skip; lea framebuffer_surface_funcs,%rax; cmp %rax,(%rcx)
SITE_B = re.compile(rb'\x45\x85\xf6\x0f\x85....\x48\x8d\x05(....)\x8b\x00\x85\xc0(\x0f\x84....)\x48\x8d\x05....\x48\x39\x01', re.S)


def main(src, dst):
    d = bytearray(open(src, 'rb').read())
    if d[:4] != b'\x7fELF' or d[4] != 2:
        return 'not a 64-bit ELF file'
    a, b = list(SITE_A.finditer(d)), list(SITE_B.finditer(d))
    if (len(a), len(b)) != (1, 1):
        return 'expected one of each get_window_unused_drawable site, found %d/%d' % (len(a), len(b))
    a, b = a[0], b[0]
    # both must read the same global (emulate_modeset) and sit in one function
    ga = a.start() + 7 + struct.unpack('<i', a.group(1))[0]
    gb = b.start() + 9 + 7 + struct.unpack('<i', b.group(1))[0]
    if ga != gb or not (a.start() < b.start() < a.start() + 0x200):
        return 'sites do not belong to one get_window_unused_drawable'
    d[a.start(2):a.end(2)] = b'\xff\xc1'                                  # inc %ecx
    d[b.start(2):b.end(2)] = b'\x66\x0f\x1f\x44\x00\x00'                  # nopw 0(%rax,%rax,1)
    open(dst, 'wb').write(d)
    print('%s: framebuffer surfaces for GL windows (sites %#x %#x)' % (dst, a.start(2), b.start(2)))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    err = main(*sys.argv[1:])
    if err:
        sys.exit('patch-win32u-fbsurface: ' + err)

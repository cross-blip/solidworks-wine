#!/usr/bin/env python3
"""Wine's combase: an interface that was handed out once stays registered with the RPC server.

usage: patch-combase.py IN.dll OUT.dll

When the last object with an interface goes away, rpc_unregister_interface() takes the interface off the
RPC server: it holds the lock csRegIf and waits until no call to that interface runs any more. If the
object's last reference went away during a call to it, the waiting thread is that very call, so it waits
for itself, for good. Every thread that then hands out or takes back an interface stops at csRegIf:
SOLIDWORKS 2026 froze that way while a part was opened, driven by another program.

The function now returns at once. The interface stays registered, one small record per kind of interface
until the process ends, and is found again when the next object needs it. A late call to an object that is
gone still fails: the object is looked up on its own (dispatch_rpc).

The function is found through the DLL's COFF symbols and must call RpcServerUnregisterIf. Exits non-zero,
writing nothing, if that does not hold. Test: tools/tests/unregtest.c
"""
import importlib.util, os, struct, sys

spec = importlib.util.spec_from_file_location(
    'patch_comctl32', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'patch-comctl32.py'))
cc = importlib.util.module_from_spec(spec)
sys.dont_write_bytecode = True
spec.loader.exec_module(cc)


def main(src, dst):
    d = bytearray(open(src, 'rb').read())
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    if d[pe:pe + 4] != b'PE\0\0' or struct.unpack_from('<H', d, pe + 24)[0] != 0x20b:
        sys.exit('patch-combase: not a 64-bit DLL')
    start = cc.coff_symbols(d, pe).get('rpc_unregister_interface')
    slot = cc.imports(d, pe).get('RpcServerUnregisterIf')
    if not start or not slot:
        sys.exit('patch-combase: rpc_unregister_interface not found, left alone')
    sectab = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]
    for i in range(struct.unpack_from('<H', d, pe + 6)[0]):
        vsize, va, rsize, raw = struct.unpack_from('<IIII', d, sectab + 40 * i + 8)
        if va <= start < va + rsize:
            off = raw + start - va
            break
    else:
        sys.exit('patch-combase: rpc_unregister_interface is outside the file, left alone')
    body = d[off:off + 0x100]
    if not any(body[i:i + 2] == b'\xff\x15' and start + i + 6 + struct.unpack_from('<i', body, i + 2)[0] == slot
               for i in range(len(body) - 6)):
        sys.exit('patch-combase: rpc_unregister_interface looks different, left alone')
    d[off] = 0xc3       # ret
    open(dst, 'wb').write(d)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])

#!/bin/bash
# Build the code blobs that sw-wine injects into private copies of Wine's DLLs.
# Output: build/<name>.bin (flat code) and build/<name>.syms (nm listing).
set -e
cd "$(dirname "$0")"
mkdir -p build
rm -f build/*.nofit      # patchers sw-wine stopped trying because they don't fit this Wine: try them again
find build -name 'requests-*' -empty -delete
cat > build/flat.ld <<'EOF'
SECTIONS { . = 0; .text : { *(.text*) *(.rodata*) } /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) } }
EOF
CFLAGS="-Os -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -fno-stack-protector
        -fno-asynchronous-unwind-tables -fno-unwind-tables -fcf-protection=none -fno-jump-tables
        -mgeneral-regs-only -mno-red-zone -fPIE -fvisibility=hidden -Wall -Wno-array-bounds"
# blob: sources
for spec in "ntdll_add: ntdll_add" "wininet_add: wininet_setcookieex2 wininet_errordlg" "shell32_add: shell32_openfolder shell32_browse" "uxtheme_add: uxtheme_parentbg" "user32_add: user32_openclipboard user32_pointerdevice" "kernelbase_add: kernelbase_mapping" "sechost_add: sechost_service" "dwmapi_add: dwmapi_glass" "opengl32_add: opengl32_choosepf"; do
    blob=${spec%%:*} objs=()
    for src in ${spec#*:}; do
        gcc $CFLAGS -c -o build/$src.o $src.c
        # the blob must be self-contained: no relocations against anything outside it
        # (and no absolute addresses, e.g. pointer tables: the blob is never relocated)
        if readelf -r build/$src.o | grep -qE 'PLT|GOT|R_X86_64_64|R_X86_64_32'; then
            echo "$src: external reference or absolute address" >&2; exit 1
        fi
        objs+=(build/$src.o)
    done
    ld -nostdlib -T build/flat.ld -o build/$blob.elf "${objs[@]}"
    objcopy -O binary build/$blob.elf build/$blob.bin
    nm build/$blob.elf > build/$blob.syms
done
# Preloaded into SOLIDWORKS: answers window-tree questions without the wineserver (swfast.c)
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o build/swfast.so.tmp swfast.c -ldl -lpthread
mv -f build/swfast.so.tmp build/swfast.so      # never overwrite: a running SOLIDWORKS has the old file mapped
# Also preloaded: an X11 error doesn't end SOLIDWORKS (swxerror.c)
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o build/swxerror.so.tmp swxerror.c -ldl
mv -f build/swxerror.so.tmp build/swxerror.so
# Also preloaded: the processes share the big program files, and no memory for tables of zeros (swpages.c)
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o build/swpages.so.tmp swpages.c
mv -f build/swpages.so.tmp build/swpages.so
ls -l build/swfast.so build/swxerror.so build/swpages.so
# sw-wine keys the patched DLLs on the blob, so changed blobs regenerate them
ls -l build/*.bin

#!/bin/bash
# Build the Windows-side helpers (build/swplaces.dll, build/swfiledlg.dll, build/swtaskbar.dll, build/swopenfolder.exe, build/autoattach.exe, build/glu32.dll) with MinGW in a Fedora container,
# so nothing has to be installed on the host. The image is built once and reused.
set -e
cd "$(dirname "$0")"
mkdir -p build
IMAGE=localhost/sw-mingw:44-cxx
if ! podman image exists "$IMAGE"; then
    printf 'FROM registry.fedoraproject.org/fedora:44\nRUN dnf -y -q install mingw64-gcc-c++ && dnf clean all\n' |
        podman build -q -t "$IMAGE" -f - . >/dev/null
fi
cat > build/swplaces.def <<'EOF'
LIBRARY swplaces
EXPORTS
    DllGetClassObject PRIVATE
    DllCanUnloadNow PRIVATE
EOF
# --userns=keep-id: output files stay owned by this user; label=disable: no SELinux relabel of the tree
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -shared -s -static-libgcc -Wl,--no-insert-timestamp -o build/swplaces.dll \
        swplaces.c build/swplaces.def -lole32 -luuid -ladvapi32
ls -l build/swplaces.dll
cat > build/swfiledlg.def <<'EOF'
LIBRARY swfiledlg
EXPORTS
    DllGetClassObject PRIVATE
    DllCanUnloadNow PRIVATE
    SwBrowseForFolderW
EOF
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -shared -s -static-libgcc -Wl,--no-insert-timestamp -o build/swfiledlg.dll \
        swfiledlg.c build/swfiledlg.def -lshell32 -lshlwapi -lole32 -luuid -luser32
ls -l build/swfiledlg.dll
cat > build/swtaskbar.def <<'EOF'
LIBRARY swtaskbar
EXPORTS
    DllGetClassObject PRIVATE
    DllCanUnloadNow PRIVATE
EOF
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -shared -s -static-libgcc -Wl,--no-insert-timestamp -o build/swtaskbar.dll \
        swtaskbar.c swregcache.c swguard.c build/swtaskbar.def -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lshell32 -ladvapi32
ls -l build/swtaskbar.dll
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -s -municode -mwindows -static-libgcc -Wl,--no-insert-timestamp -o build/swopenfolder.exe \
        swopenfolder.c -lshell32
ls -l build/swopenfolder.exe
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/swmonitors.exe swmonitors.c -luser32
ls -l build/swmonitors.exe
# autoattach.exe: lets keyboard focus reach embedded WebView2 pages (the Installation Manager's
# serial boxes); see docs/INSTALL-STANDALONE.md
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/autoattach.exe \
        autoattach.c
ls -l build/autoattach.exe
# Repair mouse input in the layered eDrawings 2027 model view.
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" \
    x86_64-w64-mingw32-gcc -O2 -Wall -s -municode -static-libgcc -Wl,--no-insert-timestamp \
        -o build/edrawings-input.exe edrawings-input.c -luser32 -lgdi32
ls -l build/edrawings-input.exe
# glu32.dll: Wine's has no NURBS curves and ends the program when one is drawn, as SOLIDWORKS' spline tool does.
# This is Mesa's GLU, the same SGI code Wine took the rest of its glu32 from (docs/FIXES.md)
GLU=glu-9.0.3 GLU_SHA=bd43fe12f374b1192eb15fe20e45ff456b9bc26ab57f0eee919f96ca0f8a330f
if ! echo "$GLU_SHA  build/$GLU.tar.xz" | sha256sum -c --status 2>/dev/null; then
    curl -sSfL --retry 3 -o build/$GLU.tar.xz https://archive.mesa3d.org/glu/$GLU.tar.xz
    echo "$GLU_SHA  build/$GLU.tar.xz" | sha256sum -c --quiet
fi
rm -rf build/$GLU && tar -xf build/$GLU.tar.xz -C build
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src/build/$GLU "$IMAGE" sh -ec '
    F="-O2 -w -include src/include/gluos.h -include GL/gl.h -include GL/glext.h -DNDEBUG -DLIBRARYBUILD -DRESOLVE_3D_TEXTURE_SUPPORT -Iinclude -Isrc/include -Isrc/libnurbs/internals -Isrc/libnurbs/interface -Isrc/libnurbs/nurbtess"
    for f in $(grep -o "lib[a-z]*/[A-Za-z0-9/]*\.cc*" src/meson.build); do
        case $f in *.cc) c=g++ ;; *) c=gcc ;; esac
        echo "x86_64-w64-mingw32-$c $F -c -o $(echo ${f%.*} | tr / _).o src/$f"
    done | xargs -P "$(nproc)" -I{} sh -c "{}"
    x86_64-w64-mingw32-gcc -O2 -Wall -c -o unicode.o ../../glu32_unicode.c
    x86_64-w64-mingw32-g++ -shared -s -static -Wl,--no-insert-timestamp -o ../glu32.dll *.o ../../glu32.def -lopengl32
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o ../nurbstest.exe ../../tests/nurbstest.c \
        -lglu32 -lopengl32 -lgdi32 -luser32'
ls -l build/glu32.dll build/nurbstest.exe

# Benchmark, stress test (tools/perf) and the tests of swfast.so, swregcache.c and swguard.c: the same .exe files also run on Windows
podman run --rm --userns=keep-id --security-opt label=disable -v "$PWD:/src" -w /src "$IMAGE" sh -c '
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/swperf.exe perf/swperf.c \
        -lole32 -loleaut32 -luuid -lgdi32 -luser32 -ladvapi32 -lopengl32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/syncstress.exe perf/syncstress.c &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/treetest.exe tests/treetest.c -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/unregtest.exe tests/unregtest.c -lole32 -luuid &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/printtest.exe tests/printtest.c \
        -lole32 -luuid -luser32 -lgdi32 -ldwmapi &&
    mkdir -p build/paneltest &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -DDLL -shared -o build/paneltest/SWCEFComWrapper.dll tests/paneltest.c -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/paneltest/paneltest.exe tests/paneltest.c -lole32 -luuid -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/panelpoke.exe tests/panelpoke.c -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -Wno-array-bounds -Wno-infinite-recursion -s -static -Wl,--no-insert-timestamp -o build/guardtest.exe tests/guardtest.c swguard.c \
        -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lshell32 -ladvapi32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -Wno-array-bounds -s -static-libgcc -Wl,--no-insert-timestamp -DDLL -shared -o build/guardpoke.dll tests/guardpoke.c -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -s -static-libgcc -Wl,--no-insert-timestamp -o build/guardpoke.exe tests/guardpoke.c -luser32 &&
    x86_64-w64-mingw32-gcc -O2 -Wall -Wno-misleading-indentation -s -static -Wl,--no-insert-timestamp -o build/wictest.exe tests/wictest.c swregcache.c \
        -lole32 -loleaut32 -lwindowscodecs -luuid -lgdiplus -lshlwapi'
ls -l build/swperf.exe build/syncstress.exe build/treetest.exe build/wictest.exe build/guardtest.exe build/guardpoke.exe build/guardpoke.dll build/printtest.exe build/unregtest.exe build/panelpoke.exe build/paneltest/paneltest.exe

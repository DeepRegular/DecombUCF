#!/usr/bin/env bash
# Builds bin/x64/DecombUCF.dll on Linux: clang targeting the MSVC ABI, with the
# MSVC SDK that cargo-xwin (or xwin) unpacks. MinGW cannot be used, because the
# AviSynth C++ interface relies on the MSVC ABI.
#   ./build-linux-cross.sh     XWIN=<SDK folder> LLVM=<llvm bin folder> to override
set -euo pipefail
cd "$(dirname "$0")"
XWIN="${XWIN:-$HOME/.cache/cargo-xwin/xwin}"
LLVM="${LLVM:-$(dirname "$(readlink -f "$(command -v clang)")")}"
OBJ=obj DLL=bin/x64/DecombUCF.dll
mkdir -p "$OBJ" "$(dirname "$DLL")"
CL=("$LLVM/clang" --driver-mode=cl --target=x86_64-pc-windows-msvc /nologo /std:c++17 /O2 /MT /EHsc /w
  /DNDEBUG /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /clang:-ffp-contract=off /Iinclude /Isrc
  /imsvc "$XWIN/crt/include" /imsvc "$XWIN/sdk/include/ucrt"
  /imsvc "$XWIN/sdk/include/um" /imsvc "$XWIN/sdk/include/shared")
compile() { # compile <source> [options]
  local src=$1; shift
  local obj="$OBJ/$(echo "${src#src/}" | tr / _).obj"
  [ "$obj" -nt "$src" ] && [ -z "$(find src include \( -name '*.h*' -o -name '*.inl' \) -newer "$obj" -print -quit)" ] && return
  "${CL[@]}" "$@" /c "$src" "/Fo$obj"
}
fail=0
for f in src/*.cpp src/nnedi3/*.cpp; do
  while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n || fail=1; done
  case "$f" in
    *kernels_avx2.cpp) compile "$f" /DNOMINMAX /clang:-O3 /clang:-mavx2 & ;;
    *kernels_avx.cpp) compile "$f" /DNOMINMAX /clang:-O3 /clang:-mavx & ;;
    *kernels_sse41.cpp) compile "$f" /DNOMINMAX /clang:-O3 /clang:-msse4.1 & ;;
    *kernels_sse2.cpp) compile "$f" /DNOMINMAX /clang:-O3 & ;;
    src/nnedi3/*) compile "$f" & ;;
    *) compile "$f" /DNOMINMAX & ;;
  esac
done
while [ -n "$(jobs -rp)" ]; do wait -n || fail=1; done
wait
[ $fail = 0 ]
for f in src/nnedi3/*.asm; do
  "$LLVM/llvm-ml" -m64 /nologo /c "/Fo$OBJ/$(basename "$f" .asm).asm.obj" "$f"
done
"$LLVM/llvm-rc" /nologo "/fo$OBJ/weights.res" src/nnedi3/weights.rc
"$LLVM/lld-link" /nologo /dll "/out:$DLL" "$OBJ"/*.obj "$OBJ/weights.res" \
  "/libpath:$XWIN/crt/lib/x86_64" "/libpath:$XWIN/sdk/lib/ucrt/x86_64" "/libpath:$XWIN/sdk/lib/um/x86_64" \
  kernel32.lib user32.lib advapi32.lib /noimplib

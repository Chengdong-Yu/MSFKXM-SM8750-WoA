#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"
mkdir -p build

llvm-rc-18 /fo build/haotiand3d12.res haotiand3d12.rc
llvm-cvtres-18 /MACHINE:ARM64 /OUT:build/haotiand3d12_res.o build/haotiand3d12.res

clang-18 \
  --target=aarch64-w64-mingw32 \
  --sysroot=/mnt/c/msys64/clangarm64 \
  -resource-dir=/home/desktop/haotian-mesa/rtdir \
  -march=armv8.2-a+lse \
  -O3 -Wall -Wextra -Werror \
  -I/mnt/c/msys64/clangarm64/include \
  -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
  -shared \
  -rtlib=compiler-rt -unwindlib=libunwind \
  -fuse-ld=lld-18 \
  -L/mnt/c/msys64/clangarm64/lib \
  haotiand3d12.c haotiand3d12.def build/haotiand3d12_res.o \
  -o build/haotiand3d12.dll \
  -lkernel32 -lgdi32

llvm-objdump-18 -p build/haotiand3d12.dll | grep -E "file format|DLL name|OpenAdapter|Export|Resource Directory" -A 2
ls -la build/haotiand3d12.dll

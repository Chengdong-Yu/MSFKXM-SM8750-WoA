#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"
mkdir -p build

echo "[1/3] Generating import library (ntoskrnl.lib)..."
llvm-dlltool-18 -m arm64 -d ntoskrnl.def -l build/ntoskrnl.lib

CFLAGS=(
  --target=aarch64-pc-windows-msvc
  -O2
  -mgeneral-regs-only
  -Wall -Wextra -Werror
  -ffreestanding
  -fno-builtin
  -fno-stack-protector
  -funwind-tables
  -mno-outline-atomics
  -fshort-wchar
)

echo "[2/3] Compiling a830_hw.c, haotian_disp.c, haotiangpu.c, and haotiangpu.rc for aarch64-pc-windows-msvc..."
clang-18 "${CFLAGS[@]}" -c a830_hw.c -o build/a830_hw.obj
clang-18 "${CFLAGS[@]}" -c haotian_disp.c -o build/haotian_disp.obj
clang-18 "${CFLAGS[@]}" -c haotiangpu.c -o build/haotiangpu.obj
llvm-rc-18 /fo build/haotiangpu.res haotiangpu.rc

echo "[3/3] Linking haotiangpu.sys..."
lld-link-18 \
  /OUT:build/haotiangpu.sys \
  /SUBSYSTEM:NATIVE,10.0 \
  /DRIVER \
  /ENTRY:DriverEntry \
  /NODEFAULTLIB \
  /DYNAMICBASE \
  /HIGHENTROPYVA \
  /NXCOMPAT \
  /TSAWARE:NO \
  /FIXED:NO \
  /RELEASE \
  build/haotiangpu.obj \
  build/haotian_disp.obj \
  build/a830_hw.obj \
  build/haotiangpu.res \
  build/ntoskrnl.lib

llvm-objdump-18 -p build/haotiangpu.sys | head -40
ls -la build/haotiangpu.sys

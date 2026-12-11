#!/usr/bin/env bash
set -euo pipefail

DIR="/mnt/c/Users/desktop/Documents/Claude/Haotian/drivers/haotianwifi"
cd "$DIR"
mkdir -p build

echo "[1/3] Generating import libraries (ndis.lib, ntoskrnl.lib)..."
llvm-dlltool-18 -m arm64 -d ndis.def -l build/ndis.lib
llvm-dlltool-18 -m arm64 -d ntoskrnl.def -l build/ntoskrnl.lib

CFLAGS=(
  --target=aarch64-pc-windows-msvc
  -O2
  -Wall -Wextra -Werror
  -ffreestanding
  -fno-builtin
  -fno-stack-protector
  -funwind-tables
  -mno-outline-atomics
  -fshort-wchar
)

echo "[2/3] Compiling peach_hw.c and haotianwifi.c for aarch64-pc-windows-msvc..."
clang-18 "${CFLAGS[@]}" -c peach_hw.c -o build/peach_hw.obj
clang-18 "${CFLAGS[@]}" -c haotianwifi.c -o build/haotianwifi.obj

echo "[3/3] Linking haotianwifi.sys..."
lld-link-18 \
  /OUT:build/haotianwifi.sys \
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
  build/haotianwifi.obj \
  build/peach_hw.obj \
  build/ndis.lib \
  build/ntoskrnl.lib

llvm-objdump-18 -p build/haotianwifi.sys | head -40 || true
ls -la build/haotianwifi.sys

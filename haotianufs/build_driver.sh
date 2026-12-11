#!/usr/bin/env bash
set -euo pipefail

DIR="/mnt/c/Users/desktop/Documents/Claude/Haotian/drivers/haotianufs"
cd "$DIR"
mkdir -p build

echo "[1/3] Generating import libraries (storport.lib, ntoskrnl.lib)..."
llvm-dlltool-18 -m arm64 -d storport.def -l build/storport.lib
llvm-dlltool-18 -m arm64 -d ntoskrnl.def -l build/ntoskrnl.lib

echo "[2/3] Compiling haotianufs.c for aarch64-pc-windows-msvc..."
clang-18 \
  --target=aarch64-pc-windows-msvc \
  -O2 \
  -Wall -Wextra -Werror \
  -ffreestanding \
  -fno-builtin \
  -fno-stack-protector \
  -funwind-tables \
  -mno-outline-atomics \
  -fshort-wchar \
  -c haotianufs.c \
  -o build/haotianufs.obj

echo "[3/3] Linking haotianufs.sys..."
lld-link-18 \
  /OUT:build/haotianufs.sys \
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
  build/haotianufs.obj \
  build/storport.lib \
  build/ntoskrnl.lib

llvm-objdump-18 -p build/haotianufs.sys
ls -la build/haotianufs.sys

#!/usr/bin/env bash
set -euo pipefail

DIR="/mnt/c/Users/desktop/Documents/Claude/Haotian/drivers/haotianbuttons"
cd "$DIR"
mkdir -p build

echo "[1/3] Generating import libraries (hidclass.lib, ntoskrnl.lib)..."
llvm-dlltool-18 -m arm64 -d hidclass.def -l build/hidclass.lib
llvm-dlltool-18 -m arm64 -d ntoskrnl.def -l build/ntoskrnl.lib

echo "[2/3] Compiling haotianbuttons.c for aarch64-pc-windows-msvc..."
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
  -c haotianbuttons.c \
  -o build/haotianbuttons.obj

echo "[3/3] Linking haotianbuttons.sys..."
lld-link-18 \
  /OUT:build/haotianbuttons.sys \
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
  build/haotianbuttons.obj \
  build/hidclass.lib \
  build/ntoskrnl.lib

llvm-objdump-18 -p build/haotianbuttons.sys | head -n 45 || true
ls -la build/haotianbuttons.sys

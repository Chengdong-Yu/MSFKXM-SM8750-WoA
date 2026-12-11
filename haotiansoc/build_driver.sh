#!/usr/bin/env bash
set -euo pipefail

DIR="/mnt/c/Users/desktop/Documents/Claude/Haotian/drivers/haotiansoc"
cd "$DIR"
mkdir -p build

echo "[1/3] Generating import library (ntoskrnl.lib)..."
llvm-dlltool-18 -m arm64 -d ntoskrnl.def -l build/ntoskrnl.lib

echo "[2/3] Compiling haotiansoc.c for aarch64-pc-windows-msvc..."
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
  -c haotiansoc.c \
  -o build/haotiansoc.obj

echo "[3/3] Linking haotiansoc.sys..."
lld-link-18 \
  /OUT:build/haotiansoc.sys \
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
  build/haotiansoc.obj \
  build/ntoskrnl.lib

llvm-objdump-18 -p build/haotiansoc.sys | head -n 45
ls -la build/haotiansoc.sys

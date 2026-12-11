#!/usr/bin/env bash
# Shared ARM64 build helpers for Haotian kernel-mode (.sys) and user-mode (.dll) drivers.
set -euo pipefail

SCRIPTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DRIVERS_ROOT="$(cd "$SCRIPTS_DIR/.." && pwd)"

# Compile and link a freestanding ARM64 WDK kernel driver (.sys).
# Usage: build_kmd_driver <rel_dir> <out_name> "<def_names>" "<src_files>" "<extra_cflags>" "<rc_file_or_empty>"
build_kmd_driver() {
  local rel_dir="$1"
  local out_name="$2"
  local def_names="$3"
  local src_files="$4"
  local extra_cflags="${5:-}"
  local rc_file="${6:-}"

  local drv_dir="$DRIVERS_ROOT/$rel_dir"
  cd "$drv_dir"
  mkdir -p build

  echo "[$out_name] [1/3] Generating import libraries ($def_names)..."
  local lib_inputs=()
  local d
  for d in $def_names; do
    llvm-dlltool-18 -m arm64 -d "${d}.def" -l "build/${d}.lib"
    lib_inputs+=("build/${d}.lib")
  done

  local cflags=(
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
  if [[ -n "$extra_cflags" ]]; then
    local f
    for f in $extra_cflags; do
      cflags+=("$f")
    done
  fi

  echo "[$out_name] [2/3] Compiling ($src_files${rc_file:+, $rc_file}) for aarch64-pc-windows-msvc..."
  local link_objs=()
  local s stem
  for s in $src_files; do
    stem="${s%.c}"
    clang-18 "${cflags[@]}" -c "$s" -o "build/${stem}.obj"
    link_objs+=("build/${stem}.obj")
  done
  if [[ -n "$rc_file" ]]; then
    local rc_stem="${rc_file%.rc}"
    llvm-rc-18 /fo "build/${rc_stem}.res" "$rc_file"
    link_objs+=("build/${rc_stem}.res")
  fi

  echo "[$out_name] [3/3] Linking build/${out_name}.sys..."
  lld-link-18 \
    "/OUT:build/${out_name}.sys" \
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
    "${link_objs[@]}" \
    "${lib_inputs[@]}"

  llvm-objdump-18 -p "build/${out_name}.sys" | head -n 40 || true
  ls -la "build/${out_name}.sys"
}

# Compile and link a clangarm64 User-Mode Driver (.dll).
# Usage: build_umd_dll <rel_dir> <out_name> "<src_files>" "<extra_cflags>" "<link_libs>"
build_umd_dll() {
  local rel_dir="$1"
  local out_name="$2"
  local src_files="$3"
  local extra_cflags="${4:-}"
  local link_libs="${5:--lkernel32}"

  local drv_dir="$DRIVERS_ROOT/$rel_dir"
  cd "$drv_dir"
  mkdir -p build

  llvm-rc-18 /fo "build/${out_name}.res" "${out_name}.rc"
  llvm-cvtres-18 /MACHINE:ARM64 "/OUT:build/${out_name}_res.o" "build/${out_name}.res"

  local cflags=(
    --target=aarch64-w64-mingw32
    --sysroot=/mnt/c/msys64/clangarm64
    -resource-dir=/home/desktop/haotian-mesa/rtdir
    -march=armv8.2-a+lse
    -O3 -Wall -Wextra -Werror
    -I/mnt/c/msys64/clangarm64/include
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
    -shared
    -rtlib=compiler-rt -unwindlib=libunwind
    -fuse-ld=lld-18
    -L/mnt/c/msys64/clangarm64/lib
  )
  if [[ -n "$extra_cflags" ]]; then
    local f
    for f in $extra_cflags; do
      cflags+=("$f")
    done
  fi

  local srcs=($src_files)
  local libs=($link_libs)

  echo "[$out_name] Compiling and linking build/${out_name}.dll..."
  clang-18 "${cflags[@]}" \
    "${srcs[@]}" "${out_name}.def" "build/${out_name}_res.o" \
    -o "build/${out_name}.dll" \
    "${libs[@]}"

  llvm-objdump-18 -p "build/${out_name}.dll" | grep -E "file format|DLL name|OpenAdapter|Export|Resource Directory" -A 2
  ls -la "build/${out_name}.dll"
}

#!/usr/bin/env bash
# Shared ARM64 build helpers for Haotian kernel-mode (.sys) and user-mode (.dll) drivers.
set -euo pipefail

SCRIPTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPTS_DIR/.." && pwd)"
DRIVERS_ROOT="$REPO_ROOT/drivers"

pick_llvm_tool() {
  local base="$1"
  local env_name="$2"
  if [[ -n "${!env_name:-}" ]]; then
    echo "${!env_name}"
    return 0
  fi
  local candidate
  for candidate in "${base}-18" "${base}-19" "${base}-20" "${base}-21" "${base}-22" "$base"; do
    if command -v "$candidate" >/dev/null 2>&1; then
      echo "$candidate"
      return 0
    fi
  done
  echo "Error: required tool '$base' not found in PATH (set $env_name)." >&2
  return 1
}

resolve_clangarm64_sysroot() {
  local cand
  for cand in "${HAOTIAN_SYSROOT:-}" "${CLANGARM64_SYSROOT:-}"; do
    if [[ -n "$cand" && -f "$cand/include/windows.h" ]]; then
      echo "$cand"
      return 0
    fi
  done

  if command -v aarch64-w64-mingw32-gcc >/dev/null 2>&1; then
    local mingw_prefix
    mingw_prefix="$(cd "$(dirname "$(command -v aarch64-w64-mingw32-gcc)")/.." && pwd)/aarch64-w64-mingw32"
    if [[ -f "$mingw_prefix/include/windows.h" ]]; then
      echo "$mingw_prefix"
      return 0
    fi
  fi

  shopt -s nullglob
  for cand in /mnt/*/msys64/clangarm64 /*/msys64/clangarm64 /clangarm64 /opt/llvm-mingw/aarch64-w64-mingw32 /usr/aarch64-w64-mingw32; do
    if [[ -f "$cand/include/windows.h" ]]; then
      shopt -u nullglob
      echo "$cand"
      return 0
    fi
  done
  shopt -u nullglob

  echo "Error: ARM64 MinGW sysroot (clangarm64) not found; set CLANGARM64_SYSROOT or HAOTIAN_SYSROOT." >&2
  return 1
}

resolve_clang_resource_dir() {
  local clang_bin="$1"
  local sysroot="$2"
  local build_dir="$3"

  local default_res
  default_res="$("$clang_bin" -print-resource-dir)"
  if [[ -f "$default_res/lib/windows/libclang_rt.builtins-aarch64.a" ]]; then
    echo ""
    return 0
  fi
  if [[ -n "${HAOTIAN_RTDIR:-}" && -f "${HAOTIAN_RTDIR}/lib/windows/libclang_rt.builtins-aarch64.a" ]]; then
    echo "${HAOTIAN_RTDIR}"
    return 0
  fi

  local builtins_a="" cand
  shopt -s nullglob
  for cand in \
    "$sysroot"/lib/clang/*/lib/windows/libclang_rt.builtins-aarch64.a \
    /usr/lib/llvm-*/lib/clang/*/lib/windows/libclang_rt.builtins-aarch64.a \
    /usr/lib/clang/*/lib/windows/libclang_rt.builtins-aarch64.a; do
    if [[ -f "$cand" ]]; then
      builtins_a="$cand"
      break
    fi
  done
  shopt -u nullglob

  if [[ -z "$builtins_a" ]]; then
    echo "Error: libclang_rt.builtins-aarch64.a not found; set HAOTIAN_RTDIR." >&2
    return 1
  fi

  local rtdir="$build_dir/.rtdir"
  mkdir -p "$rtdir/lib/windows"
  ln -sfn "$default_res/include" "$rtdir/include"
  ln -sfn "$builtins_a" "$rtdir/lib/windows/libclang_rt.builtins-aarch64.a"
  echo "$rtdir"
}

# Compile and link a freestanding ARM64 WDK kernel driver (.sys).
# Usage: build_kmd_driver <rel_dir> <out_name> "<def_names>" "<src_files>" "<extra_cflags>" "<rc_file_or_empty>"
build_kmd_driver() {
  local rel_dir="$1"
  local out_name="$2"
  local def_names="$3"
  local src_files="$4"
  local extra_cflags="${5:-}"
  local rc_file="${6:-}"

  local clang_bin dlltool_bin lld_link_bin objdump_bin rc_bin
  clang_bin="$(pick_llvm_tool clang CLANG)"
  dlltool_bin="$(pick_llvm_tool llvm-dlltool LLVM_DLLTOOL)"
  lld_link_bin="$(pick_llvm_tool lld-link LLD_LINK)"
  objdump_bin="$(pick_llvm_tool llvm-objdump LLVM_OBJDUMP)"
  if [[ -n "$rc_file" ]]; then
    rc_bin="$(pick_llvm_tool llvm-rc LLVM_RC)"
  fi

  local drv_dir="$DRIVERS_ROOT/$rel_dir"
  cd "$drv_dir"
  mkdir -p build

  echo "[$out_name] [1/3] Generating import libraries ($def_names)..."
  local lib_inputs=()
  local d
  for d in $def_names; do
    "$dlltool_bin" -m arm64 -d "${d}.def" -l "build/${d}.lib"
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
    "$clang_bin" "${cflags[@]}" -c "$s" -o "build/${stem}.obj"
    link_objs+=("build/${stem}.obj")
  done
  if [[ -n "$rc_file" ]]; then
    local rc_stem="${rc_file%.rc}"
    "$rc_bin" /fo "build/${rc_stem}.res" "$rc_file"
    link_objs+=("build/${rc_stem}.res")
  fi

  echo "[$out_name] [3/3] Linking build/${out_name}.sys..."
  "$lld_link_bin" \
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

  "$objdump_bin" -p "build/${out_name}.sys" | head -n 40 || true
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

  local clang_bin rc_bin cvtres_bin objdump_bin lld_bin
  clang_bin="$(pick_llvm_tool clang CLANG)"
  rc_bin="$(pick_llvm_tool llvm-rc LLVM_RC)"
  cvtres_bin="$(pick_llvm_tool llvm-cvtres LLVM_CVTRES)"
  objdump_bin="$(pick_llvm_tool llvm-objdump LLVM_OBJDUMP)"
  lld_bin="$(pick_llvm_tool lld LLD)"

  local sysroot
  sysroot="$(resolve_clangarm64_sysroot)"

  local drv_dir="$DRIVERS_ROOT/$rel_dir"
  cd "$drv_dir"
  mkdir -p build

  local rtdir
  rtdir="$(resolve_clang_resource_dir "$clang_bin" "$sysroot" "$drv_dir/build")"

  "$rc_bin" /fo "build/${out_name}.res" "${out_name}.rc"
  "$cvtres_bin" /MACHINE:ARM64 "/OUT:build/${out_name}_res.o" "build/${out_name}.res"

  local cflags=(
    --target=aarch64-w64-mingw32
    "--sysroot=${sysroot}"
    -march=armv8.2-a+lse
    -O3 -Wall -Wextra -Werror
    "-I${sysroot}/include"
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
    -shared
    -rtlib=compiler-rt -unwindlib=libunwind
    "-fuse-ld=${lld_bin}"
    "-L${sysroot}/lib"
  )
  if [[ -n "$rtdir" ]]; then
    cflags+=("-resource-dir=${rtdir}")
  fi
  if [[ -n "$extra_cflags" ]]; then
    local f
    for f in $extra_cflags; do
      cflags+=("$f")
    done
  fi

  local srcs=($src_files)
  local libs=($link_libs)

  echo "[$out_name] Compiling and linking build/${out_name}.dll (sysroot=$sysroot)..."
  "$clang_bin" "${cflags[@]}" \
    "${srcs[@]}" "${out_name}.def" "build/${out_name}_res.o" \
    -o "build/${out_name}.dll" \
    "${libs[@]}"

  "$objdump_bin" -p "build/${out_name}.dll" | grep -E "file format|DLL name|OpenAdapter|Export|Resource Directory" -A 2
  ls -la "build/${out_name}.dll"
}

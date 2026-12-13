#!/usr/bin/env bash
# STEP ARP: expose JieLi's Linux toolchain under the file names that
# sdk/Build.ps1 expects (bin/clang.exe, bin/pi32v2-ld.exe, ...).
# Usage: tools/linux-toolchain.sh <extracted toolchain dir> <shim dir>
set -euo pipefail
src="$1"; shim="$2"
mkdir -p "$shim/bin"
echo "== Toolchain layout (3 levels) =="
for d in "$src"/*/pi32v2/bin "$src"/*/common/bin; do echo "-- $d"; ls "$d" 2>/dev/null | tr '\n' ' '; echo; done
find "$src" -maxdepth 3 -type d | sort | head -60
# Prefer files inside a pi32v2 folder, then any match.
pick() {
  local name
  for name in "$@"; do
    local all
    all=$(find -L "$src" -type f -name "$name" 2>/dev/null | sort || true)
    [ -z "$all" ] && continue
    local best
    best=$(printf '%s\n' "$all" | grep -i 'pi32v2' | head -1 || true)
    [ -z "$best" ] && best=$(printf '%s\n' "$all" | head -1)
    echo "$best"; return 0
  done
  return 1
}
link() { # <shim name> <candidate names...>
  local target="$1"; shift
  local found
  if found=$(pick "$@"); then
    ln -sf "$found" "$shim/bin/$target"; echo "$target -> $found"
  else
    echo "MISSING: $target (looked for: $*)"; return 1
  fi
}
link clang.exe clang
link pi32v2-ld.exe pi32v2-ld 'pi32v2*-ld' ld.lld ld
link LLVMgold.dll LLVMgold.so
# nm/objcopy only read ELF files, so the runner's own LLVM tools also work.
system_tool() { # <shim name> <tool>
  local t
  for t in "$2" "$2-18" "$2-17" "$2-16" "$2-15" "$2-14"; do
    if command -v "$t" >/dev/null; then ln -sf "$(command -v "$t")" "$shim/bin/$1"; echo "$1 -> $(command -v "$t") (system)"; return 0; fi
  done
  return 1
}
link llvm-nm.exe llvm-nm nm || system_tool llvm-nm.exe llvm-nm
link llvm-objcopy.exe llvm-objcopy objcopy || system_tool llvm-objcopy.exe llvm-objcopy
link llvm-ar.exe llvm-ar ar || true
# clang finds its built-in headers next to the real executable; also expose them here.
clang_dir=$(dirname "$(readlink -f "$shim/bin/clang.exe")")
if [ -d "$clang_dir/../lib" ]; then ln -sfn "$(readlink -f "$clang_dir/../lib")" "$shim/lib"; fi
echo "== Versions =="
"$shim/bin/clang.exe" --version || true
"$shim/bin/pi32v2-ld.exe" --version 2>&1 | head -2 || true

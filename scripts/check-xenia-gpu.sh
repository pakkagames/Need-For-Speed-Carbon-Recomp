#!/bin/sh
# Syntax-checks the vendored Xenia GPU sources with mingw-w64 (Linux workspace only; the real build is clang-cl).
# Usage: check-xenia-gpu.sh [file.cc ...]   (default: all)
V="$(dirname "$0")/../third_party/xenia-gpu"
cd "$V" || exit 1
files="$*"
[ -z "$files" ] && files="$(find src/xenia nfsc -name "*.cc" | sort)"
fail=0
for f in $files; do
  out=$(x86_64-w64-mingw32-g++ -std=c++20 -fsyntax-only -w -fpermissive -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DXE_ENABLE_TRACE_WRITER_INSTRUMENTATION=0 \
        -I shim -I src -I . -I third_party/disruptorplus/include -I third_party/DirectX-Headers/include -I third_party/DirectXShaderCompiler/include -I /tmp/stubinc "$f" 2>&1 | grep -E "error" | head -${ERRS:-3})
  if [ -n "$out" ]; then echo "== $f"; echo "$out"; fail=$((fail+1)); fi
done
echo "files with errors: $fail"

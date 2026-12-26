#!/data/data/com.termux/files/usr/bin/bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
target=aarch64-linux-android29
so=out/zip/zygisk/arm64-v8a.so
rm -rf out && mkdir -p out/zip/zygisk

clang++ --target=$target -std=c++20 -Os -fPIC -fno-exceptions -fno-rtti -fno-threadsafe-statics \
  -fvisibility=hidden -ffunction-sections -Wall -Wextra -c src/module.cpp -o out/module.o

# Termux's clang adds a RUNPATH when it links, so call the linker directly.
crt="$(dirname "$(clang++ --target=$target -print-file-name=crtbegin_so.o)")"
ld.lld -shared --no-undefined -soname libfpfixes.so --hash-style=both --gc-sections -s \
  -z now -z relro -z noexecstack -z max-page-size=16384 -o "$so" \
  "$crt/crtbegin_so.o" out/module.o -L/system/lib64 -llog -lc \
  "$(clang++ --target=$target -print-libgcc-file-name)" "$crt/crtend_so.o"
if llvm-readelf -d "$so" | grep -E 'RUNPATH|RPATH'; then exit 1; fi

cp -r module/. out/zip/
version="$(sed -n 's/^version=v//p' module/module.prop)"
(cd out/zip && zip -qr9 "../FpFixes-$version.zip" .)
ls -l out/*.zip

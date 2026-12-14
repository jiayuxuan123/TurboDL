#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
out="${1:-$root/../../build/linux-x64}"
if [[ $(uname -sm) != "Linux x86_64" ]]; then echo "Linux x86_64 required" >&2; exit 2; fi
cmake -S "$root" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTD_USE_SYSTEM_DEPS=ON -DTD_ENABLE_BITTORRENT=ON -DTD_ENABLE_MEDIA=ON \
    -DTD_BUILD_CLI=ON -DBUILD_TESTING=ON
cmake --build "$out" --parallel "${JOBS:-2}"
ctest --test-dir "$out" --output-on-failure
cmake --install "$out" --prefix "$out/package"
export TD_ENGINE_LIBRARY="$out/package/lib/libturbodl_engine.so"
"$out/package/bin/tdl-vnext" --capabilities
for suite in test_cli.py test_ed2k_peer.py; do
    TD_ENGINE_LIBRARY="$out/libturbodl_engine.so" python3 -m unittest discover -s "$root/tests" -p "$suite"
done
tar -C "$out/package" -czf "$out/turbodl-linux-x64.tar.gz" bin include lib

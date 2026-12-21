#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd)"
out="${1:-$root/../../build/linux-x64}"
version="${TD_VERSION:-0.7.0}"
jobs="${JOBS:-$(nproc 2>/dev/null || echo 2)}"

if [[ "$(uname -sm)" != "Linux x86_64" ]]; then
    echo "Linux x86_64 required" >&2
    exit 2
fi

mkdir -p "$out/dist"

write_installer() {
    local pkg_dir="$1"
    local variant="$2"
    cat > "$pkg_dir/install.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

PREFIX="/usr/local"
UNINSTALL=0
for arg in "$@"; do
    case "$arg" in
        --prefix=*) PREFIX="${arg#*=}" ;;
        --user) PREFIX="${HOME}/.local" ;;
        --uninstall) UNINSTALL=1 ;;
        -h|--help)
            echo "Usage: ./install.sh [--prefix=/usr/local | --user] [--uninstall]"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

SRC="$(cd "$(dirname "$0")" && pwd)"
if [[ "$UNINSTALL" -eq 1 ]]; then
    rm -f "$PREFIX/bin/tdl-vnext" "$PREFIX/bin/tdl-ed2k" "$PREFIX/include/turbodl/engine.h"
    rm -f "$PREFIX/lib/libturbodl_engine.so" "$PREFIX/lib/libpugixml.so"*
    if [[ "$(id -u)" -eq 0 && "$PREFIX" == "/usr/local" ]] && command -v ldconfig >/dev/null 2>&1; then
        ldconfig || true
    fi
    echo "TurboDL uninstalled from $PREFIX"
    exit 0
fi

install -d "$PREFIX/bin" "$PREFIX/lib" "$PREFIX/include/turbodl"
install -m 755 "$SRC/bin/tdl-vnext" "$PREFIX/bin/tdl-vnext"
install -m 755 "$SRC/bin/tdl-ed2k" "$PREFIX/bin/tdl-ed2k"
cp -a "$SRC/lib/"*.so* "$PREFIX/lib/"
install -m 644 "$SRC/include/turbodl/engine.h" "$PREFIX/include/turbodl/engine.h"

if [[ "$(id -u)" -eq 0 && "$PREFIX" == "/usr/local" ]] && command -v ldconfig >/dev/null 2>&1; then
    ldconfig || true
fi

echo "Installed TurboDL to $PREFIX"
if ! "$PREFIX/bin/tdl-vnext" --version; then
    echo "Warning: missing runtime shared library. Run: ldd $PREFIX/bin/tdl-vnext" >&2
    exit 1
fi
EOF
    chmod +x "$pkg_dir/install.sh"

    cat > "$pkg_dir/README-LINUX.md" <<EOF
# TurboDL v${version} — Linux x64 (${variant})

## Quick Install

System-wide install (requires root):
\`\`\`bash
sudo ./install.sh
tdl-vnext --version
tdl-vnext --capabilities
\`\`\`

User-local install (no root required):
\`\`\`bash
./install.sh --user
export PATH="\$HOME/.local/bin:\$PATH"
tdl-vnext --version
\`\`\`

Uninstall:
\`\`\`bash
sudo ./install.sh --uninstall
# or: ./install.sh --user --uninstall
\`\`\`

## Direct Run Without Installing

\`tdl-vnext\` embeds \`RPATH=\$ORIGIN/../lib\`, so you can run it straight from the extracted directory:
\`\`\`bash
./bin/tdl-vnext --version
./bin/tdl-vnext https://example.com/file.iso -o file.iso --connections 16 --auto-concurrency
\`\`\`
EOF
}

echo "=== [1/3] Building FULL-PROTOCOL Linux x64 (HTTP/1.1/2/3, FTP/SFTP, ED2K, Metalink, HLS/DASH, BitTorrent) ==="
full_build="$out/full"
full_pkg="$out/stage-full/TurboDL-v${version}-linux-x64-full"
rm -rf "$full_pkg"
cmake -S "$root" -B "$full_build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTD_USE_SYSTEM_DEPS=ON -DTD_ENABLE_BITTORRENT=ON -DTD_ENABLE_MEDIA=ON \
    -DTD_BUILD_CLI=ON -DBUILD_TESTING=ON
cmake --build "$full_build" --parallel "$jobs"
ctest --test-dir "$full_build" --output-on-failure

for suite in test_cli.py test_contracts.py test_repair.py test_mirrors.py test_source_credentials.py test_metalink.py test_ed2k_peer.py; do
    echo "--- Running $suite (full) ---"
    TD_ENGINE_LIBRARY="$full_build/libturbodl_engine.so" \
        python3 -m unittest discover -s "$root/tests" -p "$suite"
done
echo "--- Running test_torrent.py (full) ---"
TD_ENGINE_LIBRARY="$full_build/libturbodl_engine.so" \
TD_TORRENT_FIXTURE="$full_build/td-torrent-fixture" \
TD_TORRENT_TEST_ROOT="$out/bt-tmp" \
    python3 -m unittest discover -s "$root/tests" -p "test_torrent.py"

cmake --install "$full_build" --prefix "$full_pkg"
write_installer "$full_pkg" "Full Protocol — Ubuntu 24.04"
"$full_pkg/bin/tdl-vnext" --version
"$full_pkg/bin/tdl-vnext" --capabilities
tar -C "$out/stage-full" -czf "$out/dist/TurboDL-v${version}-linux-x64-full.tar.gz" "TurboDL-v${version}-linux-x64-full"

echo "=== [2/3] Building Debian/Ubuntu .deb package (Ubuntu 24.04 full-protocol) ==="
deb_work="$out/deb-work"
deb_root="$deb_work/pkg"
rm -rf "$deb_work"
mkdir -p "$deb_root/DEBIAN" "$deb_root/usr/bin" "$deb_root/usr/lib/x86_64-linux-gnu" "$deb_root/usr/include/turbodl" "$deb_work/debian"
install -m 755 "$full_pkg/bin/tdl-vnext" "$deb_root/usr/bin/tdl-vnext"
install -m 755 "$full_pkg/bin/tdl-ed2k" "$deb_root/usr/bin/tdl-ed2k"
install -m 644 "$full_pkg/lib/libturbodl_engine.so" "$deb_root/usr/lib/x86_64-linux-gnu/libturbodl_engine.so"
install -m 644 "$full_pkg/include/turbodl/engine.h" "$deb_root/usr/include/turbodl/engine.h"

cat > "$deb_work/debian/control" <<EOF
Source: turbodl
Section: net
Priority: optional
Maintainer: TurboDL Maintainers <jiayuxuan123@users.noreply.github.com>

Package: turbodl
Architecture: amd64
Description: TurboDL C++20 multi-protocol native download engine
EOF
echo "libturbodl_engine 0" > "$deb_work/debian/shlibs.local"

shlibs_line="$(cd "$deb_work" && dpkg-shlibdeps -O -l"$deb_root/usr/lib/x86_64-linux-gnu" --ignore-missing-info \
    "$deb_root/usr/bin/tdl-vnext" \
    "$deb_root/usr/bin/tdl-ed2k" \
    "$deb_root/usr/lib/x86_64-linux-gnu/libturbodl_engine.so" | sed -n 's/^shlibs:Depends=//p')"

installed_kb="$(du -sk "$deb_root/usr" | awk '{print $1}')"
cat > "$deb_root/DEBIAN/control" <<EOF
Package: turbodl
Version: ${version}
Section: net
Priority: optional
Architecture: amd64
Installed-Size: ${installed_kb}
Depends: ${shlibs_line}
Maintainer: TurboDL Maintainers <jiayuxuan123@users.noreply.github.com>
Homepage: https://turbodl.yunl.us.ci/
Description: TurboDL universal C++20 multi-protocol download engine & CLI
 High-performance native download engine supporting HTTP/1.1, HTTP/2, HTTP/3,
 FTP, SFTP, Metalink, ED2K HTTP sources, HLS/DASH media muxing, BitTorrent,
 selective block-level recovery, and adaptive concurrency control.
EOF

cat > "$deb_root/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    ldconfig || true
fi
EOF
cat > "$deb_root/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    ldconfig || true
fi
EOF
chmod 755 "$deb_root/DEBIAN/postinst" "$deb_root/DEBIAN/postrm"

deb_file="$out/dist/TurboDL-v${version}-linux-x64-ubuntu24.04.deb"
dpkg-deb --root-owner-group --build "$deb_root" "$deb_file"
dpkg-deb --info "$deb_file"
dpkg-deb --contents "$deb_file"

echo "=== [3/3] Building UNIVERSAL PORTABLE Linux x64 core (Ubuntu 24.04 / Debian 13+ compatible) ==="
port_build="$out/portable"
port_pkg="$out/stage-portable/TurboDL-v${version}-linux-x64"
rm -rf "$port_pkg"
cmake -S "$root" -B "$port_build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTD_USE_SYSTEM_DEPS=ON -DTD_ENABLE_BITTORRENT=OFF -DTD_ENABLE_MEDIA=OFF \
    -DTD_BUILD_CLI=ON -DBUILD_TESTING=ON
cmake --build "$port_build" --parallel "$jobs"
ctest --test-dir "$port_build" --output-on-failure

for suite in test_cli.py test_contracts.py test_repair.py test_metalink.py; do
    echo "--- Running $suite (portable) ---"
    TD_ENGINE_LIBRARY="$port_build/libturbodl_engine.so" \
        python3 -m unittest discover -s "$root/tests" -p "$suite"
done

cmake --install "$port_build" --prefix "$port_pkg"
# Bundle libpugixml beside libturbodl_engine.so (RPATH=$ORIGIN) so only universal
# glibc/libcurl/libssl/libsqlite3 system libs are required across Linux distros.
pugi_so="$(ldd "$port_pkg/lib/libturbodl_engine.so" | awk '/libpugixml/{print $3}' | head -n1 || true)"
if [[ -n "$pugi_so" && -f "$pugi_so" ]]; then
    cp -L "$pugi_so" "$port_pkg/lib/$(basename "$pugi_so")"
fi
write_installer "$port_pkg" "Universal Portable Core — HTTP/1.1/2/3, FTP/SFTP, Metalink, ED2K"
echo "--- Portable ldd check ---"
ldd "$port_pkg/bin/tdl-vnext"
ldd "$port_pkg/lib/libturbodl_engine.so"
"$port_pkg/bin/tdl-vnext" --version
"$port_pkg/bin/tdl-vnext" --capabilities
tar -C "$out/stage-portable" -czf "$out/dist/TurboDL-v${version}-linux-x64.tar.gz" "TurboDL-v${version}-linux-x64"

(
    cd "$out/dist"
    sha256sum "TurboDL-v${version}-linux-x64.tar.gz" \
              "TurboDL-v${version}-linux-x64-full.tar.gz" \
              "TurboDL-v${version}-linux-x64-ubuntu24.04.deb" > linux-SHA256SUMS.txt
    cat linux-SHA256SUMS.txt
)

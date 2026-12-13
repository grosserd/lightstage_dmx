#!/bin/sh
# Builds the Linux package LightStage-<version>-linux-x86_64.tar.gz (run on Linux from the repository root):
#   sh packaging/linux/make_package.sh 2.3 <folder with Showcases/*.lightstage> <folder with THIRD_PARTY_LICENSES.txt>
# Build on the oldest distribution that should be supported (glibc version = minimum; Ubuntu 24.04 -> glibc 2.38).
set -e
VER="${1:-2.3}"; SHOWS="${2:-Showcases}"; TPL="${3:-.}"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
P="dist/LightStage-$VER-linux-x86_64"
rm -rf "$P"; mkdir -p "$P/Showcases"
strip -o "$P/LightStage" build/LightStage/LightStage
strip -o "$P/lightstage-mcp" build/LightStage/lightstage-mcp   # 2.3: MCP server for AI clients
cp -r build/LightStage/assets build/LightStage/library "$P/"
rm -f "$P/assets/lightstage.ico"
cp "$SHOWS"/*.lightstage "$P/Showcases/" 2>/dev/null || true
cp LICENSE.txt COPYING.txt "$P/" 2>/dev/null || true
cp "$TPL/THIRD_PARTY_LICENSES.txt" "$P/" 2>/dev/null || true
cp packaging/linux/README-LINUX.txt packaging/linux/install-desktop-entry.sh "$P/"
chmod +x "$P/LightStage" "$P/lightstage-mcp" "$P/install-desktop-entry.sh"
tar czf "dist/LightStage-$VER-linux-x86_64.tar.gz" --owner=0 --group=0 -C dist "LightStage-$VER-linux-x86_64"
echo "dist/LightStage-$VER-linux-x86_64.tar.gz"

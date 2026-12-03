#!/bin/bash
# SPDX-License-Identifier: MIT
# Builds OpenSSL and libssh for this Mac's architecture and fetches DuckDB's universal library into <prefix>, each at a
# pinned version checked by SHA-256. MACOSX_DEPLOYMENT_TARGET sets the oldest macOS they run on.
#   .github/scripts/macos-deps.sh <prefix>
set -euo pipefail

openssl=openssl-3.5.10
libssh=libssh-0.12.2
duckdb=v2.0.1
pins=(
    "https://github.com/openssl/openssl/releases/download/$openssl/$openssl.tar.gz 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03"
    "https://www.libssh.org/files/0.12/$libssh.tar.xz 49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f"
    "https://github.com/duckdb/duckdb/releases/download/$duckdb/duckdb-shared-libs-osx-universal.tar.gz 9a4be5a2a31ad5bb8c92bf37f18d59b9c10a79b392d7848cabd6eb2e05837449"
)

mkdir -p "$1/lib"
prefix=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for pin in "${pins[@]}"; do
    read -r url sha <<<"$pin"
    file="$work/${url##*/}"
    curl -fsSL --retry 3 "$url" -o "$file"
    echo "$sha  $file" | shasum -a 256 -c -
    tar -xf "$file" -C "$work"
done

jobs=$(sysctl -n hw.ncpu)
(cd "$work/$openssl" && ./Configure no-apps no-docs no-tests "--prefix=$prefix" --libdir=lib && make -j"$jobs" && make install_sw)

cmake -S "$work/$libssh" -B "$work/libssh-build" -DCMAKE_BUILD_TYPE=Release "-DOPENSSL_ROOT_DIR=$prefix" \
    "-DCMAKE_INSTALL_PREFIX=$prefix" -DWITH_ZLIB=OFF -DWITH_GSSAPI=OFF -DWITH_SERVER=OFF -DWITH_EXAMPLES=OFF
cmake --build "$work/libssh-build" -j"$jobs"
cmake --install "$work/libssh-build"

# Fūin loads libduckdb at run time only, so the library is all it needs.
cp "$work/libduckdb.dylib" "$prefix/lib"

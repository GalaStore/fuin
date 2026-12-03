# SPDX-License-Identifier: MIT
# Builds libssh against a static Mbed TLS and fetches DuckDB's prebuilt library into <Prefix>, each at a pinned version
# checked by SHA-256. Run it from a Visual Studio developer shell (cl, cmake and ninja on PATH).
#   pwsh .github/scripts/windows-deps.ps1 <Prefix>
param([Parameter(Mandatory)][string]$Prefix)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# libssh 0.12 has no Mbed TLS 4 support, hence the 3.6 LTS branch.
$mbedtls = 'mbedtls-3.6.8'
$libssh = 'libssh-0.12.2'
$duckdb = 'v2.0.1'
$pins = @{
    "https://github.com/Mbed-TLS/mbedtls/releases/download/$mbedtls/$mbedtls.tar.bz2" = 'bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b'
    "https://www.libssh.org/files/0.12/$libssh.tar.xz" = '49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f'
    "https://github.com/duckdb/duckdb/releases/download/$duckdb/duckdb-shared-libs-windows-amd64.tar.gz" = 'd51f23831423b82418ee1d5bae324484f9fbe4a2c2424fa5b6be3392453c62ce'
}

$Prefix = [IO.Path]::GetFullPath($Prefix)
$work = Join-Path ([IO.Path]::GetTempPath()) "fuin-deps-$PID"
New-Item -ItemType Directory -Force $work, "$Prefix/bin" | Out-Null
foreach ($url in $pins.Keys) {
    $file = Join-Path $work (Split-Path $url -Leaf)
    Invoke-WebRequest $url -OutFile $file
    $hash = (Get-FileHash $file -Algorithm SHA256).Hash
    if ($hash -ne $pins[$url]) { throw "$url has SHA-256 $hash, expected $($pins[$url])" }
    cmake -E chdir $work cmake -E tar xf $file
}

$common = '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release'
cmake -S "$work/$mbedtls" -B "$work/mbedtls-build" @common "-DCMAKE_INSTALL_PREFIX=$work/mbedtls" `
    -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DMBEDTLS_FATAL_WARNINGS=OFF
cmake --build "$work/mbedtls-build"
cmake --install "$work/mbedtls-build"

# Mbed TLS gathers entropy with BCryptGenRandom, which libssh does not link itself.
cmake -S "$work/$libssh" -B "$work/libssh-build" @common "-DCMAKE_INSTALL_PREFIX=$Prefix" `
    -DWITH_MBEDTLS=ON "-DMBEDTLS_ROOT_DIR=$work/mbedtls" -DCMAKE_SHARED_LINKER_FLAGS=bcrypt.lib `
    -DWITH_ZLIB=OFF -DWITH_GSSAPI=OFF -DWITH_SERVER=OFF -DWITH_EXAMPLES=OFF -DWITH_NACL=OFF
cmake --build "$work/libssh-build"
cmake --install "$work/libssh-build"

# Fūin loads duckdb.dll at run time only, so the DLL is all it needs.
Copy-Item "$work/duckdb.dll" "$Prefix/bin"
Remove-Item -Recurse -Force $work

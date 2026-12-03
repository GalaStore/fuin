# SPDX-License-Identifier: MIT
# Builds OpenSSL and libssh and fetches DuckDB's prebuilt library into <Prefix>, each at a pinned version
# checked by SHA-256. Run it from a Visual Studio developer shell (cl, nmake, cmake and ninja on PATH) with Perl on PATH.
#   pwsh .github/scripts/windows-deps.ps1 <Prefix>
param([Parameter(Mandatory)][string]$Prefix)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$openssl = 'openssl-3.5.10'
$libssh = 'libssh-0.12.2'
$duckdb = 'v2.0.1'
$pins = @{
    "https://github.com/openssl/openssl/releases/download/$openssl/$openssl.tar.gz" = '809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03'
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

# No NASM on the runners, hence no-asm. The default OPENSSLDIR stays, under Program Files, where only admins can plant
# an openssl.cnf; a folder of this build machine could belong to anyone on the user's.
Push-Location "$work/$openssl"
perl Configure VC-WIN64A no-asm no-apps no-docs no-tests "--prefix=$Prefix"
nmake install_sw
Pop-Location

cmake -S "$work/$libssh" -B "$work/libssh-build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DOPENSSL_ROOT_DIR=$Prefix" `
    "-DCMAKE_INSTALL_PREFIX=$Prefix" -DWITH_ZLIB=OFF -DWITH_GSSAPI=OFF -DWITH_SERVER=OFF -DWITH_EXAMPLES=OFF
cmake --build "$work/libssh-build"
cmake --install "$work/libssh-build"

# Fūin loads duckdb.dll at run time only, so the DLL is all it needs.
Copy-Item "$work/duckdb.dll" "$Prefix/bin"
Remove-Item -Recurse -Force $work

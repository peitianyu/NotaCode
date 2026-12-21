# build_hax_core.ps1 - build hax_core.dll with MinGW gcc
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File build\hax\build_hax_core.ps1
#
# Requires C:\msys64\mingw64 (set HAX_GCC to override).
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $Root

$Gcc = if ($env:HAX_GCC) { $env:HAX_GCC } else { 'C:\msys64\mingw64\bin\gcc.exe' }
$MingwRoot = Split-Path -Parent $Gcc
$MingwInc = Join-Path $MingwRoot 'include'
$MingwLib = Join-Path $MingwRoot 'lib'

$HaxList = Join-Path $Root 'build\hax\hax_sources.txt'
$ObjDir = Join-Path $Root 'build\hax\obj'
$OutDir = if ($env:HAX_OUT_DIR) { $env:HAX_OUT_DIR } else { Join-Path $Root 'build\bin\Release\x64' }
$Dll = Join-Path $OutDir 'hax_core.dll'

function To-Fwd([string]$p) { return ($p -replace '\\', '/') }
$RootF = To-Fwd $Root
$MingwIncF = To-Fwd $MingwInc
$MingwLibF = To-Fwd $MingwLib

if (-not (Test-Path $Gcc)) { throw "gcc not found: $Gcc (set HAX_GCC)" }
if (-not (Test-Path $HaxList)) { throw "manifest not found: $HaxList" }

function Invoke-Tool([string]$exe, [string[]]$arguments) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $out = & $exe @arguments 2>&1
    $code = $LASTEXITCODE
    $ErrorActionPreference = $prev
    if ($code -ne 0) {
        $out | ForEach-Object { Write-Host "  $_" }
        throw "command failed (exit $code): $exe"
    }
}

$srcs = @(Get-Content $HaxList | Where-Object { $_.Trim() -ne '' -and -not $_.TrimStart().StartsWith('#') })
New-Item -ItemType Directory -Force $ObjDir, $OutDir | Out-Null

$inc = @(
    '-I', "$RootF/3rd/hax/src",
    '-I', "$RootF/3rd/jansson",
    '-I', "$RootF/3rd/hax/win/shim",
    '-I', "$RootF/3rd/hax/win",
    '-I', "$RootF/src/HaxHost",
    '-I', $MingwIncF
)
$common = @('-std=c11', '-O2', '-DHAVE_CONFIG_H', '-DCURL_STATICLIB', '-DHAX_CORE_BUILD')

$objs = @(); $rebuilt = 0; $skipped = 0
foreach ($s in $srcs) {
    $rel = $s.Trim() -replace '/', '\'
    $src = Join-Path $Root $rel
    if (-not (Test-Path $src)) { throw "source not found: $src" }
    $obj = Join-Path $ObjDir (($rel -replace '[\\/]', '_') + '.o')
    $need = $true
    if (Test-Path $obj) {
        if ((Get-Item $obj).LastWriteTimeUtc -ge (Get-Item $src).LastWriteTimeUtc) { $need = $false }
    }
    if ($need) {
        $flags = @($common)
        if ($s -notlike '3rd/hax/win/*' -and $s -notlike '3rd/jansson/*') {
            $flags += @('-include', "$RootF/3rd/hax/win/hax_win_compat.h")
        }
        Invoke-Tool $Gcc (@($flags) + $inc + @('-c', "$RootF/$s", '-o', $obj))
        $rebuilt++
    } else { $skipped++ }
    $objs += $obj
}
Write-Host "hax_core ($($srcs.Count) files): $rebuilt compiled, $skipped up to date"

$libs = @(
    '-L', $MingwLibF,
    '-Wl,--start-group',
    '-lcurl', '-lssl', '-lcrypto', '-lz', '-lbrotlidec', '-lbrotlicommon', '-lzstd',
    '-lnghttp2', '-lngtcp2_crypto_ossl', '-lngtcp2', '-lnghttp3', '-lpsl', '-lunistring',
    '-liconv', '-lidn2', '-lssh2', '-lz', '-lzstd', '-lcrypto', '-lssl', '-lws2_32',
    '-Wl,--end-group',
    '-lwldap32', '-lbcrypt', '-ladvapi32', '-lcrypt32',
    '-lsecur32', '-lws2_32', '-liphlpapi', '-lgdi32', '-lpthread', '-luser32', '-lshell32'
)
Invoke-Tool $Gcc (@('-shared', '-static', '-o', $Dll) + $objs + $libs)
Write-Host ("  -> " + $Dll + " (" + [math]::Round((Get-Item $Dll).Length / 1KB) + " KB)")

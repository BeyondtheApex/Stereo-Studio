# Standalone tool. No driver install, no GPU tuning and no player dependency.
param([string]$Source,[switch]$Fetch)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../env.ps1')
$rev='58f816d5e2d362cdd8ab6962bda0d16d0705d79f'
if (-not $Source) { $Source=Join-Path $workspace 'deps/adlx' }
if (-not (Test-Path -LiteralPath $Source) -and $Fetch) {
    git clone --filter=blob:none --no-checkout https://github.com/GPUOpen-LibrariesAndSDKs/ADLX.git $Source
    if ($LASTEXITCODE) { throw 'ADLX clone failed' }
    git -C $Source sparse-checkout set SDK/Include SDK/ADLXHelper/Windows/Cpp SDK/Platform
    if ($LASTEXITCODE) { throw 'ADLX sparse checkout failed' }
    git -C $Source checkout --detach $rev
    if ($LASTEXITCODE) { throw 'ADLX revision unavailable' }
}
if (-not (Test-Path -LiteralPath $Source)) { throw 'Use -Fetch or supply -Source with an existing ADLX checkout' }
if ((git -C $Source rev-parse HEAD) -ne $rev) { throw "Use ADLX $rev in a separate directory" }
$src=(Resolve-Path -LiteralPath (Join-Path $Source 'SDK')).Path
$out=Join-Path $workspace 'build/telemetry'
New-Item -ItemType Directory -Path $out -Force | Out-Null
Push-Location -LiteralPath $out
try {
    & cl.exe /nologo /O2 /EHsc /std:c++23 /utf-8 /I"$src" /Fe:amd-sample.exe "$PSScriptRoot/amd.cpp" "$src/ADLXHelper/Windows/Cpp/ADLXHelper.cpp" "$src/Platform/Windows/WinAPIs.cpp"
    if ($LASTEXITCODE) { throw 'ADLX sampler build failed' }
    Write-Output (Join-Path $out 'amd-sample.exe')
} finally {
    Pop-Location
}

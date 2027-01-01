#Requires -Version 7.2
[CmdletBinding()]
param(
    [ValidateSet('install','prepare','plans','smoke','inspect','benchmark')]
    [string]$Stage = 'smoke',
    [string]$Root,
    [string]$Tag = (Get-Date -Format 'yyyyMMdd-HHmmss')
)
$ErrorActionPreference = 'Stop'
function Invoke-NativeBistro {
    param([string]$Tool)
    & $Tool @args
    if ($LASTEXITCODE -ne 0) { throw "$Tool returned $LASTEXITCODE" }
}
$engine = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location $engine
try {
    . ./tools/env.ps1
    if (-not $Root) { $Root = Join-Path $workspace 'benchmarks/public-scenes/bistro-native' }
    $Root = [IO.Path]::GetFullPath($Root)
    $env:FRAME_WORK = $workspace
    $env:PYTHONPATH = Join-Path $Root 'py'
    $env:PYTHONDONTWRITEBYTECODE = '1'
    $p = $PSScriptRoot
    $build = Join-Path $Root 'build'
    $asset = '2bdb6a410f8ebd475d3737e7c8e038ed2b00b02e'
    if ($Stage -eq 'install') {
        [IO.Directory]::CreateDirectory($Root) | Out-Null
        Invoke-NativeBistro python -B tools/fetch.py --renderer-only
        Invoke-NativeBistro python -B -m pip install --target "$Root/py" --only-binary=:all: -r "$p/requirements.txt"
        Invoke-NativeBistro python -B "$p/fetch.py" $Root --only assets
    }
    if ($Stage -in @('install','prepare')) {
        Invoke-NativeBistro cmake -S . -B $build -G Ninja -DSTUDIO_RENDERER_ONLY=ON -DCMAKE_BUILD_TYPE=Release "-DSTUDIO_WORK=$workspace" "-DSTUDIO_RENDERER_PROJECT=$p" "-DFSR_KIT:PATH="
        Invoke-NativeBistro cmake --build $build --target bistro -j 8
        Invoke-NativeBistro node "$p/convert.ts" "$Root/$asset/bistro.gltf" "$Root/scene"
        Invoke-NativeBistro node "$p/sky.ts" "$Root/scene"
    }
    if ($Stage -in @('install','prepare','plans')) {
        Invoke-NativeBistro python -B "$p/bake_field.py" $Root
        Invoke-NativeBistro python -B "$p/bake.py" $Root --width 1920 --height 1080 --mono --name native
        Invoke-NativeBistro python -B "$p/bake.py" $Root --width 1920 --height 1080 --vr --name stereo
    }
    if ($Stage -in @('install','smoke')) {
        foreach ($mode in @('native','stereo')) {
            $run = "$Tag-$mode"
            Invoke-NativeBistro python -B "$p/run.py" $Root $mode $run --camera counter --frames 24 --validate
            $stats = Get-Content -Raw -LiteralPath "$Root/runs/$run/run.json" | ConvertFrom-Json
            if ($stats.errors -or $stats.warnings) { throw "Check $Root/runs/$run/player.log" }
            Get-ChildItem -LiteralPath "$Root/runs/$run" -Filter '*.png' | Select-Object -ExpandProperty FullName
        }
    }
    if ($Stage -eq 'inspect') {
        Invoke-NativeBistro python -B "$p/bake.py" $Root --width 1920 --height 1080 --mono --name inspect --diagnostics labels graph timing resources
        Invoke-NativeBistro python -B "$p/run.py" $Root inspect "$Tag-inspect" --camera counter --frames 24 --capture none
        $file = "$Root/runs/$Tag-inspect/inspection.json"
        $null = Get-Content -Raw -LiteralPath $file | ConvertFrom-Json -Depth 100
        Write-Host "Inspect $file"
    }
    if ($Stage -eq 'benchmark') {
        foreach ($id in @('native-a','stereo-a','stereo-b','native-b')) {
            $mode = $id.Split('-')[0]
            Invoke-NativeBistro python -B "$p/run.py" $Root $mode "$Tag-$id" --camera route --warmup 120 --frames 1800 --capture none
        }
    }
    Write-Host "Bistro $Stage completed in $Root"
} finally {
    Pop-Location
}

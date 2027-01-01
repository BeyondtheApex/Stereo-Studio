#Requires -Version 7.2
[CmdletBinding()]
param(
    [string]$Root,
    [ValidateSet("install","prepare","plans","validate","capture","stereo","features","reference","performance","repeat","grid","video","report","all")]
    [string]$Stage="validate",
    [string]$Blender
)
$ErrorActionPreference="Stop"
$engine=Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location $engine
try {
    . ./tools/env.ps1
    if (-not $Root) { $Root=Join-Path $workspace "benchmarks/public-scenes/bistro" }
    $Root=[IO.Path]::GetFullPath($Root)
    $env:FRAME_WORK=$workspace
    $env:PYTHONPATH=Join-Path $Root "py"
    $env:PYTHONDONTWRITEBYTECODE="1"
    $project=$PSScriptRoot
    $sdk="7539ae8b6568ad29ed78a753404351daf3b5cca7"
    $asset="2bdb6a410f8ebd475d3737e7c8e038ed2b00b02e"
    $kit=Join-Path $Root "$sdk/Kits/FidelityFX"
    $dll=Join-Path $kit "signedbin/amd_fidelityfx_upscaler_dx12.dll"
    $build=Join-Path $Root "build"
    function Invoke-BistroTool {
        param([string]$Command)
        & $Command @args
        if ($LASTEXITCODE -ne 0) { throw "$Command returned $LASTEXITCODE" }
    }
    if ($Stage -in @("all","install")) {
        [IO.Directory]::CreateDirectory($Root) | Out-Null
        Invoke-BistroTool python -B tools/fetch.py --renderer-only
        Invoke-BistroTool python -B -m pip install --target "$Root/py" --only-binary=:all: -r "$project/requirements.txt"
        Invoke-BistroTool python -B "$project/fetch.py" $Root
        if (-not $Blender) { Invoke-BistroTool python -B "$project/fetch.py" $Root --only blender }
    }
    if ($Stage -in @("all","install","prepare")) {
        $digest=(Get-FileHash -Algorithm SHA256 -LiteralPath $dll).Hash
        if ($digest -ne "aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace") {
            throw "Unexpected FidelityFX provider DLL"
        }
        $signature=Get-AuthenticodeSignature -LiteralPath $dll
        if ($signature.Status -ne "Valid" -or $signature.SignerCertificate.Subject -notlike "*Advanced Micro Devices*") {
            throw "Could not verify AMD signature"
        }
        Invoke-BistroTool cmake -S . -B $build -G Ninja -DSTUDIO_RENDERER_ONLY=ON -DCMAKE_BUILD_TYPE=Release "-DSTUDIO_WORK=$workspace" "-DSTUDIO_RENDERER_PROJECT=$project" "-DFSR_KIT=$kit"
        Invoke-BistroTool cmake --build $build --target bistro bistro_fsr4 -j 8
        Invoke-BistroTool python -B "$project/package.py" "$Root/package" "$build/bin/bistro_fsr4.dll" $dll
        Invoke-BistroTool node "$project/convert.ts" "$Root/$asset/bistro.gltf" "$Root/scene"
        Invoke-BistroTool node "$project/sky.ts" "$Root/scene"
        if ($Stage -ne "all") { Invoke-BistroTool python -B "$project/accept.py" $Root plans }
    }
    if ($Stage -in @("performance","all")) {
        $cpu=Get-CimInstance -ClassName Win32_Processor | Select-Object -First 1
        $ram=Get-CimInstance -ClassName Win32_ComputerSystem
        $drivers=Get-CimInstance -ClassName Win32_VideoController | Select-Object Name,DriverVersion
        [ordered]@{
            cpu=$cpu.Name.Trim()
            threads=$cpu.NumberOfLogicalProcessors
            memoryGiB=[Math]::Round($ram.TotalPhysicalMemory/1GB,1)
            drivers=@($drivers)
            os=[System.Environment]::OSVersion.VersionString
            builtUtc=[DateTime]::UtcNow.ToString("o")
            vulkanSdk=(Split-Path $env:VULKAN_SDK -Leaf)
            node=(& node --version)
            msvc=$env:VCToolsVersion
        } | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 -LiteralPath "$Root/system.json"
    }
    if ($Stage -notin @("prepare","install")) {
        $extra=@()
        if ($Blender) { $extra=@("--blender",$Blender) }
        Invoke-BistroTool python -B "$project/accept.py" $Root $Stage @extra
    }
} finally {
    Pop-Location
}

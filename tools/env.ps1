param([switch]$WithoutVulkan)
$ErrorActionPreference = 'Stop'
$sourceRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$workspace = if ($env:FRAME_WORK) { $env:FRAME_WORK } else { Join-Path (Split-Path $sourceRoot) 'engine-work' }
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "VS with MSVC x64 was not found" }
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}
if (-not $WithoutVulkan) {
    if (-not $env:VULKAN_SDK) { $env:VULKAN_SDK = 'D:\VulkanSDK\1.4.350.0' }
    if (-not (Test-Path -LiteralPath "$env:VULKAN_SDK\Bin\slangc.exe")) { throw "Set VULKAN_SDK to a compatible SDK containing slangc.exe" }
    $env:Path = "$env:VULKAN_SDK\Bin;$env:Path"
    $env:VK_ADD_LAYER_PATH = "$env:VULKAN_SDK\Bin"
}
$env:GIT_LFS_SKIP_SMUDGE = '1'

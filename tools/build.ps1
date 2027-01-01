param([int]$Jobs=5,[switch]$Fresh,[switch]$SkipDeps,[string]$Target,[switch]$Configure,
      [switch]$RendererOnly,[switch]$RuntimeOnly,[switch]$ControlPort,
      [ValidateSet("MODULE","BUILTIN","NONE")][string]$PhysicsProvider="MODULE")
if ($RendererOnly -and $RuntimeOnly) { throw 'Select one standalone build or use the default integrated build' }
if ($ControlPort -and -not $RendererOnly) { throw 'Use -ControlPort with -RendererOnly' }
. "$PSScriptRoot/env.ps1" -WithoutVulkan:$RuntimeOnly
$folder = 'studio'
$selected = @()
if($RendererOnly) {
    if ($ControlPort) {
        $folder = 'renderer-control'
        $selected += '--renderer-control'
    } else {
        $folder = 'renderer'
        $selected += '--renderer-only'
    }
} elseif ($RuntimeOnly) {
    $folder = 'runtime'
    $selected += '--runtime-only'
} elseif ($PhysicsProvider -eq 'NONE') {
    $folder = 'studio-no-physics'
    $selected += '--without-physics'
} elseif ($PhysicsProvider -eq 'BUILTIN') {
    $folder = 'studio-builtin'
}
if(-not $Target) { $Target = if ($RuntimeOnly -or $RendererOnly) { 'all' } else { 'studio' } }
if(-not $SkipDeps) {
    python -B "$sourceRoot/tools/fetch.py" @selected
    if ($LASTEXITCODE) { throw 'Dependency check failed' }
    if(-not $selected.Count) { & "$PSScriptRoot/physics-build.ps1" -Jobs $Jobs }
}
$binDir = Join-Path $workspace "build/$folder"
$options = @('-S',$sourceRoot,'-B',$binDir,'-G','Ninja','-DCMAKE_BUILD_TYPE=Release',"-DSTUDIO_WORK=$workspace")
if ($RendererOnly) { $options += '-DSTUDIO_RENDERER_ONLY=ON' }
if ($ControlPort) { $options += '-DSTUDIO_RENDERER_CONTROL=ON' }
if ($RuntimeOnly) { $options += '-DSTUDIO_RUNTIME_ONLY=ON' }
if (-not $RendererOnly -and -not $RuntimeOnly) {
    $options += "-DSTUDIO_PHYSICS_PROVIDER=$($PhysicsProvider.ToUpperInvariant())"
}
if ($Fresh) { $options += '--fresh' }
if ($Configure -or $Fresh -or -not (Test-Path "$binDir/build.ninja")) {
    cmake @options
    if ($LASTEXITCODE) { throw 'Studio configure failed' }
}
cmake --build $binDir --target $Target --parallel $Jobs
if ($LASTEXITCODE) { throw 'Studio build failed' }

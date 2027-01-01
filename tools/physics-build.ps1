param([int]$Jobs=6)
. "$PSScriptRoot/env.ps1"
$px = Join-Path $workspace 'deps/px'
$buildDir = (Join-Path $workspace 'build/px').Replace('\','/')
python -B "$PSScriptRoot/build_sdk.py" $px $buildDir --jobs $Jobs --pinned
if ($LASTEXITCODE) { throw "PhysX compile or revision verification failed" }

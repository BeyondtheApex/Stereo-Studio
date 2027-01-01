param(
    [Parameter(Mandatory=$true)][string]$Binary,
    [Parameter(Mandatory=$true)][string]$Output,
    [ValidateSet('full','base','quiet','ball','rim','pad','water','relay','handless','visual','cadence')][string]$Mode='pad',
    [switch]$Prewarm,
    [ValidateRange(1,4096)][int]$Bodies=129,
    [switch]$Frozen,
    [switch]$Reuse,
    [ValidateRange(.1,1.0)][double]$Spacing=.2
)
$ErrorActionPreference='Stop'
if ($Mode -eq 'cadence') {
    if ($Prewarm) {throw 'Cadence traces keep their own fixed warmup'}
    if ($Frozen -and $Reuse) {throw 'Choose either -Frozen or -Reuse'}
} elseif ($Frozen -or $Reuse -or $PSBoundParameters.ContainsKey('Spacing')) {
    throw 'These reader options require a cadence trace'
}
$program=(Resolve-Path -LiteralPath $Binary).Path
$folder=[System.IO.Path]::GetFullPath($Output)
[System.IO.Directory]::CreateDirectory($folder) | Out-Null
$vars=@('VK_LAYER_SETTINGS_PATH','VK_ADD_LAYER_PATH','VK_INSTANCE_LAYERS','VK_APIDUMP_LOG_FILENAME',
        'VK_APIDUMP_TIMESTAMP','VK_APIDUMP_DETAILED','VK_APIDUMP_FLUSH')
$previous=@{}
foreach ($key in $vars) {$previous[$key]=[System.Environment]::GetEnvironmentVariable($key,'Process')}

try {
    $env:VK_LAYER_SETTINGS_PATH=$folder
    $env:VK_ADD_LAYER_PATH=Join-Path $env:VULKAN_SDK 'Bin'
    $env:VK_INSTANCE_LAYERS='VK_LAYER_LUNARG_api_dump'
    $env:VK_APIDUMP_LOG_FILENAME=Join-Path $folder 'api.txt'
    $env:VK_APIDUMP_TIMESTAMP='TRUE'
    $env:VK_APIDUMP_DETAILED='FALSE'
    $env:VK_APIDUMP_FLUSH='FALSE'
    $settings=Join-Path $folder 'vk_layer_settings.txt'
    if ((Test-Path -LiteralPath $settings) -or (Test-Path -LiteralPath $env:VK_APIDUMP_LOG_FILENAME)) {
        throw "Choose a new trace folder to preserve existing evidence"
    }
    Set-Content -LiteralPath $settings -Encoding ascii -Value @(
        'lunarg_api_dump.file = true',
        "lunarg_api_dump.log_filename = $env:VK_APIDUMP_LOG_FILENAME",
        'lunarg_api_dump.timestamp = true',
        'lunarg_api_dump.detailed = false',
        'lunarg_api_dump.flush = false'
    )
    if ($Mode -eq 'cadence') {
        $policy=if ($Reuse) {'--cadence-reuse'} elseif ($Frozen) {'--cadence-frozen'} else {'--cadence-direct'}
        $options=@($policy,$Bodies,(Join-Path $folder 'timings.csv'),'--trace')
        if ($PSBoundParameters.ContainsKey('Spacing')) {
            $options+=$Spacing.ToString([System.Globalization.CultureInfo]::InvariantCulture)
        }
    } else {
        $options=@('--trace','--once','--mode',$Mode,'--csv',(Join-Path $folder 'timings.csv'))
        if ($Prewarm) {$options+='--prewarm'}
    }
    & $program @options | Tee-Object -FilePath (Join-Path $folder 'run.log')
    if ($LASTEXITCODE) {throw "Replay failed ($LASTEXITCODE)"}
    $tick=-1
    $scene=0
    $created=$false
    $events=@(Select-String -LiteralPath $env:VK_APIDUMP_LOG_FILENAME -Pattern '^vk(GetDeviceQueue|CreateComputePipelines|DestroyPipeline)\(' | ForEach-Object {
        if ($_.Line.Contains('GetDeviceQueue')) {$tick++}
        elseif ($_.Line.Contains('DestroyPipeline')) {$created=$false}
        else {
            if (!$created) {$scene++}
            $created=$true
            [PSCustomObject]@{scene=$scene;tick=$tick;line=$_.LineNumber}
        }
    })
    $steps=@(Import-Csv -LiteralPath (Join-Path $folder 'timings.csv'))
    $expected=if ($Mode -eq 'cadence') {[int]$steps[-1].tick} else {$steps.Count}
    if ($tick -ne $expected) {throw "Queue marker count $tick differs from $expected simulated steps"}
    $events | Export-Csv -LiteralPath (Join-Path $folder 'pipelines.csv') -Encoding utf8
    $events | Group-Object scene,tick | Select-Object Name,Count
    if ($Mode -eq 'cadence') {
        python -B (Join-Path $PSScriptRoot 'trace_allocations.py') $env:VK_APIDUMP_LOG_FILENAME --ticks $expected
        if ($LASTEXITCODE) {throw 'Allocation trace parsing failed'}
    }
} finally {
    foreach ($key in $vars) {[System.Environment]::SetEnvironmentVariable($key,$previous[$key],'Process')}
}

# 用一个 DLL 提供多个渲染 Pass

把 `pass.json` 和实现 DLL 放在同一目录。清单版本 2 的 `passes` 数组声明每项功能。项目在每个 `g.external(...)` 步骤中填写同一条 `extension.manifest` 路径，用 `extension.name` 选择其中一项。名称区分大小写，在整份清单中唯一。一个功能可以创建多个实例。

## 声明模块

下面的 PowerShell 示例为已有的 `effects.dll` 写清单。假设降噪和超分使用宿主命令缓冲，插帧使用独立的 D3D12 队列。请按实现填写端口和配置版本、视图能力、设备要求与依赖。

~~~powershell
$dir = Resolve-Path ./filters/effects
$hash = (Get-FileHash -LiteralPath "$dir/effects.dll" -Algorithm SHA256).Hash.ToLowerInvariant()
$single = @{ mode = 'single'; maxBatch = 1; history = $true }
$batch = @{ mode = 'batch'; maxBatch = 2; history = $true }
@{
    format = 'studio-render-pass'; version = 2
    platform = 'windows'; architecture = 'x64'; implementation = '1.0.0'
    library = @{ file = 'effects.dll'; sha256 = $hash }; dependencies = @()
    passes = @(
        @{ name = 'denoise'; entry = 'studioRenderPassByName'; abi = 1
           contract = 1; configVersion = 1; views = $single; requires = @(); failure = 'reject' }
        @{ name = 'upscale'; entry = 'studioRenderPassByName'; abi = 1
           contract = 2; configVersion = 3; views = $batch; requires = @('shaderFloat16'); failure = 'reject' }
        @{ name = 'frameGenerate'; entry = 'studioSubmitPassByName'; abi = 1
           contract = 4; configVersion = 1; views = $batch
           requires = @('D3D12_RESOURCE','D3D12_FENCE'); failure = 'reject' }
    )
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$dir/pass.json" -Encoding utf8NoBOM
~~~

每份清单共用一套 DLL、依赖与实现版本。离线检查会验证所有条目的结构和名称。运行时只为图中用到的 Pass 检查设备能力、查询接口并创建实例。所有 DLL 导入依赖都必须可用。只加载可信库。

## 实现查询入口

| 执行方式 | 清单中的 `entry` 与 DLL 导出符号 | 返回的 ABI 1 接口表 |
| --- | --- | --- |
| 宿主录制 | `studioRenderPassByName` | [StudioRenderPassApi](RenderPass.h) |
| 独立队列提交 | `studioSubmitPassByName` | [StudioSubmitPassApi](SubmitPass.h) |

只需导出所提供的执行方式。两个入口可共存。下面假设各接口表已静态初始化。

~~~cpp
extern "C" __declspec(dllexport) const StudioRenderPassApi*
studioRenderPassByName(uint32_t abi, const char* name) {
    if (abi != STUDIO_RENDER_PASS_ABI || !name) return nullptr;
    if (std::strcmp(name, "denoise") == 0) return &denoiseApi;
    if (std::strcmp(name, "upscale") == 0) return &upscaleApi;
    return nullptr;
}

extern "C" __declspec(dllexport) const StudioSubmitPassApi*
studioSubmitPassByName(uint32_t abi, const char* name) {
    if (abi != STUDIO_SUBMIT_PASS_ABI || !name) return nullptr;
    return std::strcmp(name, "frameGenerate") == 0 ? &frameGenerateApi : nullptr;
}
~~~

查询时借用的名称仅在调用期间有效。接口表及其名称字符串须保持有效且不可变，直到 DLL 卸载。宿主核对返回表中的名称、版本和视图能力。同一实例改选另一个 Pass 时，即使端口、配置和视图完全相同，也会重新创建上下文并重置历史。最后一个使用者及在途命令退役后才卸载 DLL。

旧版单 Pass 清单保留 `version: 1`，仍使用单参数的 `studioRenderPass` 或 `studioSubmitPass`。新旧查询符号严格分开。版本 2 清单继续使用原有的 ABI 1 回调布局。

## 在 TypeScript 中选择功能

~~~ts
import type {PassPackage} from 'studio/renderer'

const manifest = 'filters/effects/pass.json' // 相对于 IR 所在目录
export const denoise: PassPackage = {
    manifest, name: 'denoise', contract: 1, configVersion: 1,
    views: {mode: 'single', maxBatch: 1, history: true}
}
export const upscale: PassPackage = {
    manifest, name: 'upscale', contract: 2, configVersion: 3,
    views: {mode: 'batch', maxBatch: 2, history: true}
}
export const frameGenerate: PassPackage = {
    manifest, name: 'frameGenerate', execution: 'external', contract: 4, configVersion: 1,
    views: {mode: 'batch', maxBatch: 2, history: true}
}
~~~

将选好的对象传给 `g.external({name, extension, bindings, config})`。外层 `name` 是图节点名，`instance` 默认取节点名，在图内必须唯一。各步骤分别声明输入输出和私有参数。插件负责算法，项目负责帧的生产、调度和展示。声明插帧 Pass 不会自动提高显示频率。

## 验证和打包

[示例 DLL](../../tests/gpu/renderer/pass/Suite.cpp) 和 [TS 封装](../../tests/gpu/renderer/pass/filters/index.ts) 使用可逐像素核对的测试滤镜。构建独立渲染器后运行下面的命令。测试覆盖同库多次调用、两种执行方式、跨功能切换、双眼历史与异地运行。

~~~powershell
. ./tools/env.ps1
./tools/build.ps1 -RendererOnly -Target all -Configure
ctest --test-dir "$workspace/build/renderer" -R '^studio\.renderer\.(named_passes|external|interop|packages)$' --output-on-failure
~~~

用 `python -B tools/renderer_packages.py ./program.ir.json --out ./release` 打包，用 `python -B tools/renderer_packages.py ./release --verify` 复核。发布记录按清单路径汇总，`names` 只列出项目引用的名称，保留完整的原始清单，DLL 和可再分发的依赖各复制一次。

# Stereo Studio

Stereo Studio 是面向实时动画、物理模拟和双目渲染的引擎。TypeScript 编写场景和渲染管线，C++23 运行播放器，Slang 着色器通过 Vulkan 1.4 执行。

## 示例渲染

| [Bistro · 室内光照](projects/bistro) | [Bistro Paint · 街角夜景](projects/bistro-paint) | [Planet · 行星云层](projects/planet) |
| :---: | :---: | :---: |
| [![Bistro 的木质吧台和暖色吊灯](projects/bistro/preview.png)](projects/bistro) | [![Bistro Paint 夜色中的街灯和咖啡馆](projects/bistro-paint/preview.png)](projects/bistro-paint) | [![从轨道俯瞰 Planet 的旋涡状云系](projects/planet/preview.png)](projects/planet) |

## 构建与运行

在 Windows x64 上使用 PowerShell 7.2+。准备 Visual Studio 的 MSVC x64 工具和 Windows SDK、CMake 3.28+、Ninja、Git、Python 3.14、Node.js 26 及 npm。设置 VULKAN_SDK 指向已安装的 Vulkan 1.4 SDK，包含 Slang、SPIR-V 工具、SDL3 和 GLM。首次构建需要联网获取依赖。

从仓库根目录运行以下命令。依赖、编译结果和场景缓存在相邻的 engine-work 目录，可通过 FRAME_WORK 指定其他目录。

~~~powershell
$env:FRAME_WORK = [IO.Path]::GetFullPath('../engine-work')
./tools/build.ps1 -Target all -Configure
node authoring/build.mjs creation/late-train.ts
& "$env:FRAME_WORK/build/studio/bin/studio.exe" --program creation/late-train.ir.json --watch --view pair
~~~

在另一个终端重新编译同一份场景，播放器会自动加载更新。仅构建独立运行时可用 ./tools/build.ps1 -RuntimeOnly。仅构建渲染器可用 ./tools/build.ps1 -RendererOnly。

### 一个 DLL 提供多个渲染 Pass

超分、插帧、降噪等功能可以共用一个 DLL 和一份清单。项目用 `extension.name` 选取功能，每个节点独立配置、绑定资源和维护历史。参见[多 Pass 接口和打包示例](src/renderer/ExternalPasses.md)。

### 独立宿主的控制通道与上传测试

Windows 上需要本机遥测和配置时，用 `-RendererOnly -ControlPort` 构建 `studio_control_port`。它只负责命名管道、排队及现有协议编解码。宿主创建 `studio::control::Port` 并在自己的更新循环中调用 `poll`，自行决定可用命令、状态与回执。参见 [最小宿主](tests/runtime/ControlHost.cpp) 和 [订阅与重连测试](tests/runtime/standalone_control.py)。默认独立渲染器保持原有依赖。

~~~powershell
. ./tools/env.ps1
./tools/build.ps1 -RendererOnly -ControlPort -Target studio_control_host -Configure
./tools/build.ps1 -RendererOnly -ControlPort -Target studio_upload_ranges
$b = Join-Path $workspace 'build/renderer-control'
ctest --test-dir $b -R '^studio\.(renderer\.control|gpu\.upload_ranges)$' --output-on-failure
& "$b/bin/studio_upload_ranges.exe" --measure "$b/ranges.json"
~~~

用外部项目接入时，先执行 `python -B tools/fetch.py --renderer-control`，在 `-DSTUDIO_RENDERER_ONLY=ON` 基础上增加 `-DSTUDIO_RENDERER_CONTROL=ON`，用 `target_link_libraries(my_host PRIVATE studio_renderer studio_control_port)` 链接。传输层头文件是 `runtime/control/Port.hpp`。通道名称由宿主显式指定。

`studio_upload_ranges` 也可在普通渲染器构建中运行。四组实验每次写入 16 KiB，分别检查连续写、相邻段合并、256 个离散段逐段写和单命令多区域复制。在三个槽位退役后逐字节核对目标与未改动的间隔。默认启用校验层。`--measure` 关闭校验层，记录四次预热后的 64 个样本及复制节点数、容量迁移、槽位重试和 CPU、GPU 用时。最后三次校验读回不计入计时。

## 示例项目

| 入口 | 内容 |
| --- | --- |
| [creation](creation) | 角色动画、抓握、物理交互和摄影示例 |
| [authoring/examples](authoring/examples) | TypeScript 创作接口示例 |
| [Bistro](projects/bistro) | 场景导入、光照、单目与双目渲染 |
| [Bistro Paint](projects/bistro-paint) | 基于 Bistro 的风格化日景和夜景 |
| [Planet](projects/planet) | 行星大气、云层、降雨与闪电 |

以下三个项目需要支持 Ray Query 和 Multiview 的显卡。静态场景数据和视频不随源码分发。

### Bistro 和 Bistro Paint

首次安装会下载约 2.15 GB 的 Bistro 场景资源、编译宿主、烘焙光照并渲染单目和双目画面。后两条命令复用同一份缓存。输出位于 FRAME_WORK 下的 benchmarks/public-scenes 目录。

~~~powershell
. ./tools/env.ps1
./projects/bistro/native.ps1 -Stage install
$b = Join-Path $workspace 'benchmarks/public-scenes/bistro-native'
python -B projects/bistro-paint/project.py --source $b --camera counter --frames 24
python -B projects/bistro-paint/project.py --source $b --night --camera street --frames 24
~~~

### Planet

~~~powershell
. ./tools/env.ps1
$p = Join-Path $sourceRoot 'projects/planet'
$r = Join-Path $workspace 'benchmarks/planet-storm'
$env:PYTHONPATH = "$r/py"
python -B tools/fetch.py --renderer-only
python -B -m pip install --target "$r/py" --only-binary=:all: -r "$p/requirements.txt"
cmake -S . -B "$r/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTUDIO_RENDERER_ONLY=ON "-DSTUDIO_WORK=$workspace" "-DSTUDIO_RENDERER_PROJECT=$p"
cmake --build "$r/build" --target planet --parallel 6
node "$p/weather.ts" "$r/scene" 1471
node "$p/station.ts" "$r/scene"
python -B "$p/bake.py" $r --name pair --stereo
$tag = Get-Date -Format yyyyMMdd-HHmmss
python -B "$p/run.py" $r pair "pair-$tag" --start 55 --frames 24 --validate
~~~

## 资源许可

[角色资产来源与许可](assets/characters/README.md) · [Bistro 与第三方组件声明](projects/bistro/NOTICE.txt)

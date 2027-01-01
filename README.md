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

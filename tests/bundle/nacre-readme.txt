甲光   N A C R E
双目角色摄影作品 · 6.35 秒

完整解压到本机可写文件夹，在 Nacre 目录中双击以下入口。首次启动会编译本机图形管线。
Play.cmd       窗口循环预览左眼，双目渲染每眼 1600×900。按 Esc 退出。
Stereo.cmd     左右眼并排循环预览，每眼 1280×720。按 Esc 退出。
Photos.cmd     离线生成五组 1920×1080 双目照片，耗时取决于 GPU 与磁盘。无预览窗口。

两个预览入口关闭自动拍照，避免循环写盘。照片入口每次新建 Photographs\take-* 目录，
约需 353 MB，建议至少留出 500 MB 可用空间。每张照片以九次渲染合成，左右眼独立。
拍摄时刻为 1.50、1.80、2.05、2.25、2.55 秒。可逐张查看左右眼 PNG 预览，
也可用支持相应格式的工具读取场景线性多部件 EXR、锚点 Z 和合成传感器 DNG。
清单 manifest.jsonl 记录曝光、时钟、视角顺序及写入状态。DNG 来自可编程感光模型。

需要 Windows x64、适用于本程序的 Microsoft Visual C++ v14 x64 运行库、
支持 Vulkan 1.4 和原生 multiview 的显卡及驱动、系统 Vulkan 加载器。
无需 Node、Python、SDK、编辑器或头显。入口不会安装软件或修改系统设置。
如果系统禁用了批处理文件，可以在此文件夹的 PowerShell 中执行
.\player\studio.exe --view left --loop --prepare-loop --prewarm --no-capture --size 1600x900 --window 1280x720
直接运行 player\studio.exe 会使用播放器默认界面和自动拍照设置，可能在当前工作目录连续写入 captures。

阅读 player\README.txt、player\licenses 和 player\bundle.json 了解依赖、授权和版本。
本包供本地离线试放，未授予额外素材或软件分发权。播放器、作品和依赖清单保留在 player 目录。
SHA256SUMS.txt 可用于完整性核对，不具备签名效力。

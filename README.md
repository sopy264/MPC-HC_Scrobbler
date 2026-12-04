# MPCHC-Scrobbler

[English](README_EN.md)

一个用 C17 和原生 Win32 界面编写的 ListenBrainz 客户端。它连接正在运行的 MPC-HC，显示当前曲目、播放状态和进度，在实际播放达到门槛后提交收听记录。支持 Windows x86、x86_64 和 ARM64。

## 使用

1. 选择与 Windows 匹配的架构。MSI 为当前用户安装并创建开始菜单快捷方式。便携版请完整解压 ZIP 到可写目录，保留程序旁的 `portable.flag`。
2. 启动 `MPCHC-Scrobbler.exe`，打开「设置 → ListenBrainz」，粘贴 ListenBrainz 用户 Token，点击「验证并启用」。Token 可从 [ListenBrainz 账号设置](https://listenbrainz.org/settings/) 获取。
3. 用 MPC-HC 播放有曲名和艺术家的音乐。程序会自动连接，也可以通过「视图 → WM_COPYDATA API 面板」启动播放器或检查各实例的原始消息。两个程序通常都以普通用户身份运行即可。
4. 如需从文件读取专辑，程序不再通过 `PATH` 查找 `ffprobe.exe`。请把 `ffprobe.exe` 放在 EXE 同目录，或放到 `%ProgramFiles%\ffmpeg\bin`，也可以用 `FfprobePath` 设置指定完整路径：注册表 `HKCU\Software\MPCHC-Scrobbler` 下的 `FfprobePath` 值，便携版则是 `data\settings.ini` 中的 `FfprobePath` 键。只有文件提供专辑标签时才会向 ListenBrainz 发送专辑。发行包不内置 FFmpeg。

## 上报规则与实现

| 情况 | 程序行为 |
| --- | --- |
| 开始播放、切歌、恢复 | 通过 WinHTTP 向 ListenBrainz 发送 `playing_now`。没有符合条件的实例在播放时，清除本客户端的正在播放状态。 |
| 达到收听门槛 | 按实例累计观察到的播放时间，达到 **总时长的一半或 4 分钟，两者取短**就将一条 `single` 加入队列。未知总时长按 4 分钟。3:30 的曲目需要听满 1:45，拖动进度条不增加累计时间。已知时，`duration_ms` 填整首曲目的时长。 |
| 多个实例 | 同一文件、曲名、艺术家和播放状态，且位置相差不超过 2 秒时，共享一次提交。暂停、切歌或位置分歧后各自累计，已经共享提交的收听不会因拆分而再提交。账号只显示一个正在播放的曲目。 |
| 中断后续播 | 每个实例独占会话检查点。24 小时内以同一账号打开同一文件，已知时长一致、位置相差不超过 5 秒时可恢复。中断时间不计入收听。 |
| 查看结果 | 主窗口记录 `playing_now` 和 `single` 的请求结果。最近 1000 条保存在 UTF-8 文本日志中，更早的记录用 Zstandard 归档。可隐藏日志、框选多行并复制。 |

在「设置 → Experimental → 启用 Apple Music」打开默认关闭的选项后，右栏通过 SMTC 显示 Windows 版 Apple Music。MPC-HC 播放音乐时优先上报，Apple Music 在此期间暂停累计；MPC-HC 暂停、停止或播放视频后，Apple Music 可继续累计并上报。Apple Music 的收听计时保存在内存中。

[mpcapi.c](mpcapi.c) 通过 MPC-HC 的 `/slave` 和 `WM_COPYDATA` 接收事件，并定期查询播放位置。[smtc.c](smtc.c) 读取 Windows 媒体会话的 `PlaybackType`，结合播放器路径、曲名和艺术家匹配实例。[media.c](media.c) 使用可选的 ffprobe 读取专辑并检查音视频流，封面图不算视频轨。[listenbrainz.c](listenbrainz.c) 负责计时、JSON 请求和网络重试。[ui_strings.def](ui_strings.def) 定义稳定的文案标识和内置英文默认值。[lang](lang) 中的 JSON 文件按标识提供翻译，缺失条目或格式占位符不兼容时显示英文。

## 功能边界

- 支持 MPC-HC 和 Windows 版 Apple Music 向 ListenBrainz 提交。Last.fm、其他播放器和历史收听导入尚未实现。
- `CMD_NOWPLAYING` 不提供专辑，而且可能返回播放列表标签。缺少可读文件路径时无法从文件补专辑。缺少曲名或艺术家时无法提交。
- GSMTC 不公开播放器 PID。同名会话无法唯一匹配时会参考本地文件；已确认的视频会排除。独立实例类型未知时暂停上报。两个同步、缺乏类型信息的实例在探测结束后可以临时合并，因此无法保证所有提交都是音乐。纯音频播客也可能被识别为 Music。
- 计时依据播放器状态，无法检测扬声器是否静音或用户是否在听。网络请求队列保存在内存里；程序在入队后、服务器确认前退出时，可能漏报。

## 数据位置

| 数据 | 安装版 | 便携版 |
| --- | --- | --- |
| Token、文本日志、压缩归档 | `%APPDATA%\MPCHC-Scrobbler\` | 程序旁的 `data\` |
| 界面和语言偏好 | `HKCU\Software\MPCHC-Scrobbler` | `data\settings.ini` |
| 续播检查点 | `%TEMP%\MPCHC-Scrobbler-sessions\` | `data\MPCHC-Scrobbler-sessions\` |

Token 使用 Windows DPAPI 按用户加密。把便携目录移到另一台电脑或另一个 Windows 账号后，需要重新输入 Token。

## 从源码构建

使用 Visual Studio 2026，安装「使用 C++ 的桌面开发」、MSVC v145、Windows SDK（本项目构建使用 10.0.26100）和 vcpkg。要在 x64 Windows 上交叉编译 ARM64，请加装 **MSVC ARM64/ARM64EC 构建工具**。第一次构建需要网络来还原 [vcpkg.json](vcpkg.json) 固定基线的依赖。[微软组件列表](https://learn.microsoft.com/en-us/visualstudio/install/workload-component-id-vs-community?view=vs-2026)

打开 `MPCHC-Scrobbler.slnx`，选择配置和解决方案平台后生成。命令行可从 **Developer PowerShell for VS** 进入仓库根目录，按需执行其中一行。

~~~powershell
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x86
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x64
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=ARM64
~~~

| 目标 CPU | 解决方案 / 工程平台 | vcpkg triplet | 默认 Release 目录 |
| --- | --- | --- | --- |
| x86 | x86 / Win32 | `x86-windows-static` | `x86\Release\` |
| x86_64 | x64 / x64 | `x64-windows-static` | `x64\Release\` |
| ARM64 | ARM64 / ARM64 | `arm64-windows-static` | `ARM64\Release\` |

将 `Release` 改为 `Debug` 可启用字体、日志行高调节菜单。运行时只需 EXE。cJSON、zstd 和 C 运行库静态链接，中英文语言包内嵌；发行包的 `lang\` 目录中带有 `README.txt` 占位说明，把自定义语言包（JSON）放进该目录即可启用。

### 生成 MSI 和便携 ZIP

安装 WiX Toolset 3（已使用 3.14.1）。运行仓库根目录的发行脚本即可为每个架构生成单 EXE、MSI 和便携 ZIP。若 WiX 未配置到 `WIX` 环境变量，可用 `-WixBin` 指定包含 `candle.exe`、`light.exe` 和 `WixUIExtension.dll` 的目录；两处都没有时，脚本会调用 `tools/fetch-wix.ps1` 下载固定版本的 WiX 发行包。该脚本会校验 SHA-256：在 `$env:WIX_SHA256` 中给出期望值即可通过校验，否则必须显式加上 `-AllowUnverified` 才会继续使用未校验的下载。[WiX 3.14.1 工具包](https://www.nuget.org/packages/WiX/3.14.1)

~~~powershell
.\build-releases.ps1
# 仅生成 ARM64，明确指定 WiX 目录
.\build-releases.ps1 -Architecture arm64 -WixBin 'C:\Tools\WiX3\bin'
# 打包 Debug 构建
.\build-releases.ps1 -Configuration Debug
~~~

版本号默认取自 `vcpkg.json`，也可用 `-Version 0.2.0` 指定。发行文件集中在 `artifacts/releases/<版本>/`，独立构建目录在 `artifacts/build/`，两者都由 Git 忽略；每次运行会先清空该版本目录，避免残留其他架构的旧产物。脚本会核对 EXE 的 PE 架构，并检查 MSI 与便携 ZIP 是否完整。只想打包已有 Release 时可以运行 `.\packaging\build.ps1 -Architecture x64 -ReleaseDir <生成目录>`，产物位于 `x64/packages/`。打包参数接受 `x86_64` 作为 `x64` 的别名。第三方许可证随包附在 `ThirdPartyNotices.txt`。

三个目标的 Release 均已在 x64 Windows 上构建，已核对各 MSI 的目标平台和便携包内 EXE 的架构。ARM64 为交叉编译，尚未在 ARM64 设备上验证播放和上报。

## 依赖与致谢

| 项目 | 用途 |
| --- | --- |
| [MPC-HC 与项目贡献者](https://github.com/clsid2/mpc-hc) | 播放器和 WM_COPYDATA 控制协议 |
| [ListenBrainz / MetaBrainz](https://listenbrainz.readthedocs.io/en/latest/users/api/) | Token 验证、正在播放和收听提交 API |
| [cJSON / Dave Gamble 与贡献者](https://github.com/DaveGamble/cJSON) | C 语言 JSON 编解码 |
| [Zstandard / Meta 与贡献者](https://github.com/facebook/zstd) | 文本日志压缩归档 |
| [FFmpeg / ffprobe](https://ffmpeg.org/ffprobe.html) | 可选的文件元数据与音视频流探测 |
| [Microsoft Windows SDK](https://developer.microsoft.com/windows/downloads/windows-sdk/) · [vcpkg](https://github.com/microsoft/vcpkg) | Win32、GSMTC、WinHTTP、DPAPI，以及原生依赖构建 |
| [WiX Toolset](https://wixtoolset.org/) | 生成 Windows Installer 安装包 |

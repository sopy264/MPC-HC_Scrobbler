# MPCHC-Scrobbler

[English](README_EN.md)

一个用 C17 和原生 Win32 界面编写的 ListenBrainz 客户端。它连接正在运行的 MPC-HC，显示当前曲目、播放状态和进度，在实际播放达到门槛后提交收听记录。支持 Windows x86、x86_64 和 ARM64。

## 使用

1. 选择与 Windows 匹配的架构。MSI 为当前用户安装并创建开始菜单快捷方式。便携版请完整解压 ZIP 到可写目录，保留程序旁的 `portable.flag`。
2. 启动 `MPCHC-Scrobbler.exe`，打开「设置 → ListenBrainz」，粘贴 ListenBrainz 用户 Token，点击「验证并启用」。Token 可从 [ListenBrainz 账号设置](https://listenbrainz.org/settings/) 获取。
3. 用 MPC-HC 播放有曲名和艺术家的音乐。程序会自动连接，也可以通过「视图 → WM_COPYDATA API 面板」启动播放器或检查各实例的原始消息。两个程序通常都以普通用户身份运行即可。
4. 在「设置 → 专辑探测」中可以选择 ffprobe.exe，或清除自定义路径。未指定路径时按 PATH 顺序查找本地绝对目录中的 ffprobe.exe。找不到 ffprobe 时仍可上报收听记录，专辑留空；可勾选“不再提示”。


## 功能边界

- 支持 MPC-HC 和 Windows 版 Apple Music 向 ListenBrainz 提交。Last.fm、其他播放器和历史收听导入尚未实现。
- `CMD_NOWPLAYING` 不提供专辑，而且可能返回播放列表标签。缺少可读文件路径时无法从文件补专辑。缺少曲名或艺术家时无法提交。
- GSMTC 不公开播放器 PID。同名会话无法唯一匹配时会参考本地文件；已确认的视频会排除。独立实例类型未知时暂停上报。两个同步、缺乏类型信息的实例在探测结束后可以临时合并，因此无法保证所有提交都是音乐。纯音频播客也可能被识别为 Music。

## 数据位置

| 数据 | 安装版 | 便携版 |
| --- | --- | --- |
| Token、文本日志、压缩归档 | `%APPDATA%\MPCHC-Scrobbler\` | 程序旁的 `data\` |
| 界面和语言偏好 | `HKCU\Software\MPCHC-Scrobbler` | `data\settings.ini` |
| 续播检查点 | `%TEMP%\MPCHC-Scrobbler-sessions\` | `data\MPCHC-Scrobbler-sessions\` |

Token 使用 Windows DPAPI 按用户加密。把便携目录移到另一台电脑或另一个 Windows 账号后，需要重新输入 Token。

## 从源码构建


1. 确保已安装 Visual Studio 2026 社区版
   - 或 Visual Studio 2022 (需 17.0 以上版本)
   - 包含「使用 C++ 的桌面开发」工作负荷

2. Clone 仓库并打开
   ```powershell
   git clone https://github.com/sopy264/MPCHC-Scrobbler.git
   cd MPCHC-Scrobbler
   MPCHC-Scrobbler.slnx    # 用 Visual Studio 打开
   ```

3. 编译
   - 在 Visual Studio 中：生成 → 生成解决方案
   - 或命令行 (需 Developer PowerShell)：
     ```powershell
     msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x64
     ```
   - 首次编译会自动下载和编译 vcpkg 依赖 (cjson, zstd, libcue) ，耗时 2-5 分钟
   - 输出：`x64\Release\MPCHC-Scrobbler.exe`

## 依赖与致谢

| 项目 | 用途 |
| --- | --- |
| [MPC-HC 与项目贡献者](https://github.com/clsid2/mpc-hc) | 播放器和 WM_COPYDATA 控制协议 |
| [ListenBrainz / MetaBrainz](https://listenbrainz.readthedocs.io/en/latest/users/api/) | Token 验证、正在播放和收听提交 API |
| [cJSON / Dave Gamble 与贡献者](https://github.com/DaveGamble/cJSON) | C 语言 JSON 编解码 |
| [Zstandard / Meta 与贡献者](https://github.com/facebook/zstd) | 文本日志压缩归档 |
| [libcue / Jochen Keil, Svend Sorensen 与贡献者](https://github.com/lipnitsk/libcue) | CUE 分轨表解析 |
| [FFmpeg / ffprobe](https://ffmpeg.org/ffprobe.html) | 可选的文件元数据与音视频流探测 |
| [Microsoft Windows SDK](https://developer.microsoft.com/windows/downloads/windows-sdk/) · [vcpkg](https://github.com/microsoft/vcpkg) | Win32、GSMTC、WinHTTP、DPAPI，以及原生依赖构建 |
| [WiX Toolset](https://wixtoolset.org/) | 生成 Windows Installer 安装包 |

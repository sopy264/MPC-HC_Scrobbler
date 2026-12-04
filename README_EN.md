# MPCHC-Scrobbler

[简体中文](README.md)

A C17 desktop client that connects MPC-HC to ListenBrainz. Its native Win32 window displays the current track, playback state and position. It submits a listen once the player has spent enough time playing the track. Builds target Windows x86, x86_64 and ARM64.

## Getting started

1. Choose the package for your Windows architecture. The MSI installs for the current user and creates a Start menu shortcut. For portable use, extract the entire ZIP to a writable folder and keep `portable.flag` next to the executable.
2. Launch `MPCHC-Scrobbler.exe`, open **Settings → ListenBrainz**, enter your ListenBrainz user token and click **Verify**. You can find your token in [ListenBrainz settings](https://listenbrainz.org/settings/).
3. Play a track with a title and artist in MPC-HC. The client attaches automatically. The WM_COPYDATA API panel under **View** can launch the player and show the raw messages from each instance. Both applications can normally run as the same standard user.
4. To read album tags from files, the client no longer looks up `ffprobe.exe` through `PATH`. Place `ffprobe.exe` next to the executable, or in `%ProgramFiles%\ffmpeg\bin`, or point the `FfprobePath` setting at it: the `FfprobePath` value under `HKCU\Software\MPCHC-Scrobbler`, or the `FfprobePath` key of the portable `data\settings.ini`. The release packages omit FFmpeg. ListenBrainz receives an album name when a readable file provides the tag.

## How reporting works

| Event | Behavior |
| --- | --- |
| Start, change track or resume | The client sends `playing_now` through WinHTTP. When no eligible instance is playing, it clears this client's presence. |
| Reach the listening threshold | Each instance accumulates observed playing time. A `single` listen enters the queue at **half the track duration or four minutes, whichever comes first**. The threshold for unknown duration is four minutes. A 3:30 track needs 1:45 of playback. Seeking past that position adds no listening time. When known, `duration_ms` is the full track length. |
| Play in multiple instances | Instances sharing a file, title, artist and state, with positions within two seconds, share a submission. A pause, track change or larger position difference separates them. Their individual clocks continue, and a previously shared listen stays marked as submitted. The account has one now-playing track. |
| Resume after interruption | Each instance holds an exclusive checkpoint. Within 24 hours, the same account and file can recover it if the new position is within five seconds and the durations agree when both are known. Time spent disconnected does not count. |
| Inspect results | The main window logs request outcomes for `playing_now` and `single`. The newest 1,000 lines stay in a UTF-8 text file. Older lines go to a Zstandard archive. You can hide the log or select and copy multiple entries. |

Enable **Settings → Experimental → Enable Apple Music** (off by default) to show the right pane. It reads Apple Music for Windows over SMTC. While MPC-HC plays music it takes priority and Apple Music listening time is suspended. When MPC-HC pauses, stops, or plays video, Apple Music can resume counting and submitting. Its listening time is kept in memory.

[mpcapi.c](mpcapi.c) attaches through MPC-HC's `/slave` interface, receives playback events over `WM_COPYDATA` and periodically requests position. [smtc.c](smtc.c) reads Windows media session `PlaybackType` and matches sessions using player path, title and artist. [media.c](media.c) optionally invokes ffprobe for album tags and stream types, excluding cover art from video detection. [listenbrainz.c](listenbrainz.c) handles timing, JSON requests and network retries. [ui_strings.def](ui_strings.def) defines the stable string IDs and built-in English defaults. Language files in [lang](lang) use these IDs as JSON keys. Missing entries and incompatible format placeholders fall back to English.

## Limitations

- The client submits listens from MPC-HC and Apple Music for Windows to ListenBrainz. Last.fm, other players and historical listen imports are outside the current implementation.
- MPC-HC's `CMD_NOWPLAYING` omits album data and may return a playlist label instead of a path. File-based album lookup requires a readable path. Submissions require both a title and an artist.
- GSMTC exposes no player PID. When sessions are ambiguous, the client can use local file evidence. It excludes confirmed video and suspends reporting for a lone instance of unknown type. Two synchronized, untyped instances can report together after probing finishes. Audio-only podcasts may also qualify as Music.
- The clock observes player state and cannot tell whether a listener is present or the output is muted. The network queue is in memory. Exiting after enqueue but before server acknowledgement can lose a listen.

## Storage

| Data | Installed | Portable |
| --- | --- | --- |
| Token, text log and archive | `%APPDATA%\MPCHC-Scrobbler\` | `data\` next to the executable |
| UI and language preferences | `HKCU\Software\MPCHC-Scrobbler` | `data\settings.ini` |
| Resume checkpoints | `%TEMP%\MPCHC-Scrobbler-sessions\` | `data\MPCHC-Scrobbler-sessions\` |

Windows DPAPI protects the token for the current user. Enter it again after moving the portable folder to a different computer or Windows account.

## Build from source

Install Visual Studio 2026 with **Desktop development with C++**, MSVC v145, a Windows SDK (tested with 10.0.26100) and vcpkg. To cross-compile ARM64 from x64 Windows, also install **MSVC Build Tools for ARM64/ARM64EC**. The first build needs network access to restore dependencies at the baseline pinned in [vcpkg.json](vcpkg.json). [Visual Studio component list](https://learn.microsoft.com/en-us/visualstudio/install/workload-component-id-vs-community?view=vs-2026)

Open `MPCHC-Scrobbler.slnx` in Visual Studio, choose the configuration and solution platform, and build. Alternatively, run the desired command from the repository root in **Developer PowerShell for VS**.

~~~powershell
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x86
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x64
msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=ARM64
~~~

| Target CPU | Solution / project platform | vcpkg triplet | Default Release folder |
| --- | --- | --- | --- |
| x86 | x86 / Win32 | `x86-windows-static` | `x86\Release\` |
| x86_64 | x64 / x64 | `x64-windows-static` | `x64\Release\` |
| ARM64 | ARM64 / ARM64 | `arm64-windows-static` | `ARM64\Release\` |

Use `Debug` in place of `Release` for the font and log row height controls. The EXE runs on its own. It statically links cJSON, zstd and the C runtime and embeds the English and Simplified Chinese language packs. The shipped packages contain a `lang\` folder next to the EXE with a `README.txt` placeholder; drop your own JSON language packs into it to use them.

### Build release packages

Install WiX Toolset 3 (tested with 3.14.1). The release script builds all three architectures, then creates a standalone EXE, a per-user MSI and a portable ZIP for each. If WiX is outside the `WIX` environment path, pass the directory containing `candle.exe`, `light.exe` and `WixUIExtension.dll` using `-WixBin`. When neither is set, the script calls `tools/fetch-wix.ps1`, which downloads the pinned WiX release asset. That script verifies a SHA-256: set `$env:WIX_SHA256` to the expected value, or pass `-AllowUnverified` to accept a download that cannot be checked. [WiX 3.14.1 tools](https://www.nuget.org/packages/WiX/3.14.1)

~~~powershell
.\build-releases.ps1
# Build only ARM64 with an explicit WiX tools directory
.\build-releases.ps1 -Architecture arm64 -WixBin 'C:\Tools\WiX3\bin'
# Package a Debug build
.\build-releases.ps1 -Configuration Debug
~~~

The version defaults to the value in `vcpkg.json`. Override it with e.g. `-Version 0.2.0`. Find the release files under `artifacts/releases/<version>/` and intermediate builds under `artifacts/build/`. Git ignores both directories. Each run clears the version directory first, so a partial rebuild cannot leave artifacts of another architecture behind. Packaging checks the PE architecture of the executable and verifies the produced MSI and portable ZIP. To package an existing build, run `.\packaging\build.ps1 -Architecture x64 -ReleaseDir <output-folder>`; this writes to `x64/packages/`. Both scripts accept `x86_64` as an alias for `x64`. Each package includes `ThirdPartyNotices.txt`.

Release builds for all three targets were produced on x64 Windows. The MSI target platforms and the architectures of the packaged executables were checked. The ARM64 build was cross-compiled; playback and submission on an ARM64 device have not been tested.

## Dependencies and credits

| Project | Contribution |
| --- | --- |
| [MPC-HC and its contributors](https://github.com/clsid2/mpc-hc) | Media player and WM_COPYDATA control protocol |
| [ListenBrainz / MetaBrainz](https://listenbrainz.readthedocs.io/en/latest/users/api/) | Token validation, now-playing and listen submission APIs |
| [cJSON / Dave Gamble and contributors](https://github.com/DaveGamble/cJSON) | JSON parsing and serialization in C |
| [Zstandard / Meta and contributors](https://github.com/facebook/zstd) | Compression for archived log entries |
| [FFmpeg / ffprobe](https://ffmpeg.org/ffprobe.html) | Optional file metadata and stream inspection |
| [Microsoft Windows SDK](https://developer.microsoft.com/windows/downloads/windows-sdk/) and [vcpkg](https://github.com/microsoft/vcpkg) | Win32, GSMTC, WinHTTP, DPAPI and native dependency builds |
| [WiX Toolset](https://wixtoolset.org/) | Windows Installer package generation |

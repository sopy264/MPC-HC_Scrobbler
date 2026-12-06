# MPCHC-Scrobbler

[简体中文](README.md)

MPCHC-Scrobbler is a ListenBrainz client written in C17 with a native Win32 interface. It connects to a running MPC-HC player, displays the current track, playback state and progress, and submits a listen once the track has played long enough. It supports x86, x86_64 and ARM64 Windows systems.

## Getting started

1. Download the standalone EXE for your Windows architecture and run it directly. By default it uses standard mode (storing data in your user profile). To use portable mode, place the EXE in a writable folder and create an empty `portable.flag` file next to it.
2. Start `MPCHC-Scrobbler.exe`, open **Settings → ListenBrainz**, paste your user token and click **Verify** to enable submissions. You can find your token in your [ListenBrainz account settings](https://listenbrainz.org/settings/).
3. Play a track with a title and artist in MPC-HC. The client connects automatically. You can also open **View → WM_COPYDATA API panel** to launch the player or inspect raw messages from each instance. Both applications can normally run under the same standard Windows account.
4. Open **Settings → Album probe** to select `ffprobe.exe` or clear a custom path. With no custom path set, the client checks directories in `PATH` in order, using only absolute paths to local directories. If it cannot find ffprobe, it still submits listens with the album field empty. Select **Do not show this warning again** to hide future reminders.

## Limitations

- The client submits listens from MPC-HC and Apple Music for Windows to ListenBrainz. It does not yet support Last.fm, other players or importing past listens.
- MPC-HC's `CMD_NOWPLAYING` message omits the album and may return a playlist label. Looking up the album from the file requires a readable file path. Submitting a listen requires both a track title and an artist.
- GSMTC does not expose the player's process ID. When the client cannot distinguish between sessions with the same name, it checks the local file. It excludes confirmed video and suspends reporting for a standalone instance whose media type is unknown. After probing, it may temporarily treat two synchronized instances of unknown type as one, so some submissions may include non-music content. Audio-only podcasts can also be classified as music.

## Storage

| Data | Standard | Portable |
| --- | --- | --- |
| Token, text logs, compressed archives and CUE cache | `%APPDATA%\MPCHC-Scrobbler\` | `data\` next to the executable |
| UI and language preferences | `HKCU\Software\MPCHC-Scrobbler` | `data\settings.ini` |
| Resume checkpoints | `%TEMP%\MPCHC-Scrobbler-sessions\` | `data\MPCHC-Scrobbler-sessions\` |

Windows DPAPI encrypts the token for the current user. Enter it again after moving the portable folder to a different computer or Windows account. If **Start at login** is enabled, it still registers under the current user's Windows Run registry key.

## Build from source

1. Install Visual Studio 2026 Community with the **Desktop development with C++** workload. The project targets the MSVC v145 toolset. If you use Visual Studio 2022 (17.0 or later), check that your setup supports the solution format and toolset.

2. Clone the repository and open the solution in Visual Studio.

   ```powershell
   git clone https://github.com/sopy264/MPCHC-Scrobbler.git
   cd MPCHC-Scrobbler
   .\MPCHC-Scrobbler.slnx
   ```

3. In Visual Studio, choose **Build → Build Solution**. To build the x64 Release configuration from Developer PowerShell for Visual Studio, run the following command.

   ```powershell
   msbuild MPCHC-Scrobbler.slnx /m /p:Configuration=Release /p:Platform=x64
   ```

   On the first build, vcpkg automatically downloads and builds cJSON, zstd and libcue. Allow about 2–5 minutes. The x64 Release executable is written to `x64\Release\MPCHC-Scrobbler.exe`.

## Dependencies and credits

| Project | Role |
| --- | --- |
| [MPC-HC and its contributors](https://github.com/clsid2/mpc-hc) | Media player and WM_COPYDATA control protocol |
| [ListenBrainz / MetaBrainz](https://listenbrainz.readthedocs.io/en/latest/users/api/) | Token validation, now-playing updates and listen submissions |
| [cJSON / Dave Gamble and contributors](https://github.com/DaveGamble/cJSON) | JSON parsing and serialization in C |
| [Zstandard / Meta and contributors](https://github.com/facebook/zstd) | Compression for archived text logs |
| [libcue / Jochen Keil, Svend Sorensen and contributors](https://github.com/lipnitsk/libcue) | CUE sheet parsing |
| [FFmpeg / ffprobe](https://ffmpeg.org/ffprobe.html) | Optional inspection of file metadata and audio/video streams |
| [Microsoft Windows SDK](https://developer.microsoft.com/windows/downloads/windows-sdk/) and [vcpkg](https://github.com/microsoft/vcpkg) | Win32, GSMTC, WinHTTP, DPAPI and native dependency builds |

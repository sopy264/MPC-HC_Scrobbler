# Vendored MPC-HC reference sources

These files are a **read-only reference copy** of the MPC-HC (clsid2/mpc-hc)
sources that define the `WM_COPYDATA` protocol this project speaks. They are
committed so the protocol constants in `mpcapi.c` can be checked against the
upstream implementation.

| File | Upstream origin |
|---|---|
| `ApiBridge.cpp`, `ApiBridge.h` | `src/ApiBridge.cpp`, `src/ApiBridge.h` |
| `MainFrm.cpp`, `MainFrm.h` | `src/MainFrm.cpp`, `src/MainFrm.h` |
| `MediaTransControls.cpp`, `MediaTransControls.h` | `src/MediaTransControls.cpp`, `src/MediaTransControls.h` |
| `mplayerc.cpp` | `src/mplayerc.cpp` |
| `WebServer.cpp` | `src/WebServer.cpp` |
| `MpcApi.h` | `src/MpcApi.h` — the protocol definition (command and response IDs) |

## Licence

Upstream MPC-HC is distributed under the **GNU General Public License v3 or
later**. The full licence text is in [`COPYING.txt`](COPYING.txt), copied
verbatim from <https://github.com/clsid2/mpc-hc> (`COPYING.txt`, master).

Only unmodified upstream files are kept here. Do not edit them: they exist for
reference and are not compiled into `MPCHC-Scrobbler`. Local changes to this
project live in the parent directory.

## Protocol facts relied upon by this project

`MpcApi.h` defines two independent ID spaces:

- **Requests** the host sends to the player, `0xA0003000` and above
  (`CMD_GETVERSION = 0xA0003006`, `CMD_GETNOWPLAYING = 0xA0003002`,
  `CMD_GETCURRENTPOSITION = 0xA0003004`, …).
- **Responses** the player sends back, `0x50000000` and above
  (`CMD_CONNECT = 0x50000000`, `CMD_STATE = 0x50000001`,
  `CMD_PLAYMODE = 0x50000002`, `CMD_NOWPLAYING = 0x50000003`, … through
  `CMD_CURRENTMUTE = 0x5000000F`).

`mpcapi.c` mirrors the response space as `enum Field` and the request space as
the `MPC_CMD_GET*` constants.

`ApiBridge.cpp` is the reason the player replies on **its own thread**: both
`CApiBridge::SendAPICommand` (`::SendMessage(s.hMasterWnd, WM_COPYDATA, …)`)
and `CApiBridge::SendAPIStringTo` (`SendMessageTimeout`) deliver the reply
synchronously, so the host's window procedure runs on the player's thread. The
host therefore copies every reply and applies it on its own interface thread.

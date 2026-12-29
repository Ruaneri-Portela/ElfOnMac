# i386 applications in MOM

**Historical i386 evidence.** Results below do not validate PPC or native-host Unicorn on both architectures. See [Engines](ENGINES.md) for the current matrix.

[Português (BR)](MOM_APPS.pt-BR.md) · [Build and references](MOM.md)

These are local checks on Apple Silicon using MOM with FEX, not full playthroughs.
The games and app bundles are supplied separately. Run from the repository root.

| Application | Observed | Remaining check |
| --- | --- | --- |
| Portal | `testchmb_a_00`: map, changing frames, nonzero PCM and movement | Physical controller and full playthrough |
| Half-Life 2 | `d1_trainstation_02`: map, changing frames, nonzero PCM and movement | Physical controller and full playthrough |
| Team Fortress 2 | Offline `ctf_2fort` reaches `Spawn Server` and `SV_ActivateServer` in Release. Requires an i386 `hl2_osx` launcher. | Fault during `CNavArea::PostLoad` before `getpos`; no playable map confirmed |
| Halo 2.0.4 (MacSoft) | Fullscreen 2560×1440 guest, centered on a 3024×1898 drawable, nonzero audio, virtual pad input | Incomplete texture during startup; physical controller and full campaign |
| Firefox 3.6.28 | Loads XUL and resolves bundle resources | Browser window not confirmed |
| VLC 1.1.12 | Loads libvlc and 256 plugins, including TagLib | No window or playback confirmed |

## Reproduce

```sh
games="$HOME/Library/Application Support/Steam/steamapps/common"
python3 tests/mom_portal_smoke.py --audio --joystick
python3 tests/mom_portal_smoke.py --game "$games/Half-Life 2" --map d1_trainstation_02 --audio --joystick
SteamAppId=440 timeout -k 2 420 build/mom run --engine fex --cpu i386 -- "$games/Team Fortress 2" -noip -nomaster +sv_lan 1 -novid -insecure -windowed -condebug +developer 1 +joystick 1 +mat_picmip 2 +mat_reducefillrate 1 +r_rootlod 2 -no_texture_stream +map ctf_2fort +wait 900 +getpos +quit
MOM_FULLSCREEN=1 MOM_AGL_TRACE=1 MRC_LOG_LEVEL=debug timeout -k 2 90 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Halo 2.0.4.app"
MOZ_CRASHREPORTER_DISABLE=1 timeout -k 2 60 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Firefox.app" -no-remote about:blank
timeout -k 2 60 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/VLC.app" -vv
```

Replace `--joystick` with `--pad-motion` to check virtual controller movement.
This mode requires two stable `getpos` readings, left-stick deflection and release
events from the same SDL controller, then a changed position without `+forward`.
The default Source test compares two `getpos` readings around `+forward`; `--joystick`
enables input but does not prove movement came from a pad. `--audio` requests a
button sound and requires nonzero PCM. A timeout is not a successful exit.

For SDL ≥2.0.14, `MOM_TEST_PAD=300:8` attaches a virtual controller and holds
left-stick up and D-pad down for eight frames starting at frame 300. Use
`MOM_INPUT_TRACE=1 MRC_LOG_LEVEL=debug` to see the events. On Carbon, the
left stick maps to WASD, D-pad to arrows, and A/B/X/Y to Return/Escape/E/Space.
F11 toggles fullscreen. `MOM_GL_TRACE_TEX=1` checks texture dimensions on draws.

"""Run a Source map in MOM and check rendering, movement and optional audio."""

import argparse
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mom", default="build/mom")
    parser.add_argument("--engine", choices=("fex", "rosetta"), default="fex")
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--frames", type=int, default=1800)
    parser.add_argument("--audio", action="store_true", help="require nonzero PCM playback")
    parser.add_argument("--map", default="testchmb_a_00", help="map in the selected game")
    parser.add_argument("--joystick", action="store_true", help="enable Source controller input")
    parser.add_argument("--pad-motion", action="store_true", help="move only with a virtual left stick")
    parser.add_argument("--game", type=Path, default=Path.home() /
                        "Library/Application Support/Steam/steamapps/common/Portal")
    args = parser.parse_args()
    if args.pad_motion:
        args.joystick = True
    if args.frames < 1 or args.timeout < 1:
        parser.error("frames and timeout must be positive")
    if not (args.game / "hl2_osx").is_file():
        parser.error(f"missing hl2_osx in {args.game}")

    command = [
        "timeout", "-k", "2", str(args.timeout), args.mom, "run",
        "--engine", args.engine, "--cpu", "i386", "--", str(args.game),
        "-novid", *([] if args.audio else ["-nosound"]), "-windowed", "-nobreakpad", "-nominidumps",
        *(["+joystick", "1"] if args.joystick else ["-nojoy"]),
        *(["+snd_mute_losefocus", "0"] if args.audio else []),
        "+developer", "1", "+map", args.map, "+echo",
        "MAP_AFTER", "+wait", str(args.frames),
        *(["+play", "buttons/button14.wav"] if args.audio else []),
        "+getpos", *(["+wait", "100", "+getpos"] if args.pad_motion else ["++forward"]),
        "+wait", "350" if args.pad_motion else "155",
        *([] if args.pad_motion else ["+-forward"]), "+getpos", "+quit",
    ]
    env = dict(os.environ, MOM_MAC32="/nonexistent", MOM_LIBSYSTEM_SHIM="",
               MOM_GL_TRACE_FRAMES="1", MOM_SDL_CONSOLE="1", MRC_LOG_LEVEL="debug")
    engine = "rosetta-unicorn" if args.engine == "rosetta" else "fex"
    required = [f"engine={engine} ", "SDL_GL_CreateContext: created",
                "server.dylib loaded", "MAP_AFTER", "Host_NewGame",
                 f"Spawn Server: {args.map}", "Game started", f"Map: {args.map}"]
    required.append("CoreText glyph U+")
    if args.audio:
        required.append("nonzero PCM")
    if args.pad_motion:
        required.extend(["controller=1", "stick pressed", "stick released"])
    with tempfile.TemporaryDirectory() as tmp:
        trigger = Path(tmp) / "move"
        if args.pad_motion:
            env.update(MOM_TEST_PAD="1:80", MOM_TEST_PAD_TRIGGER=str(trigger), MOM_INPUT_TRACE="1",
                       SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS="1")
        return run(command, env, args, required, trigger)


def run(command, env, args, required, trigger):
    seen, hashes, positions = set(), set(), []
    frames = particle_errors = 0
    pad = None
    with subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace") as proc:
        for line in proc.stdout:
            if args.pad_motion and ("test pad" in line or "SDL input type=0x650" in line):
                print(line.strip(), flush=True)
                match = re.search(r"test pad instance=(\d+) .*requestedY=-28000", line)
                if match:
                    pad = match[1]
                if pad and f"SDL input type=0x650 instance={pad} control=1 " in line:
                    if "value=-28000" in line:
                        seen.add("stick pressed")
                    elif "value=0" in line and "stick pressed" in seen:
                        seen.add("stick released")
            if "Unable to read particle definition" in line or "unknown particle system" in line:
                particle_errors += 1
                if particle_errors == 1:
                    print(line.strip(), file=sys.stderr)
            if "CoreText loaded " in line:
                print(line.strip(), flush=True)
            if args.audio and "nonzero PCM" not in seen and re.search(
                    r"AudioQueue played=\d+ nonzero=[1-9]", line):
                seen.add("nonzero PCM")
                print(line.strip(), flush=True)
            for marker in required:
                if marker not in seen and marker in line:
                    print(marker.strip(), flush=True)
                    seen.add(marker)
            if any(msg in line for msg in ("called unresolved", "fatal signal",
                                           "mom: i386 pc=", "SDL message:", "Host_Error")):
                print(line.strip()[:200], file=sys.stderr)
            if f"Map: {args.map}" not in seen:
                continue
            match = re.match(r"setpos ([-.\d]+) ([-.\d]+) ([-.\d]+);setang ", line)
            if match:
                positions.append(tuple(map(float, match.groups())))
                if args.pad_motion and len(positions) == 2:
                    trigger.touch()
                print(line.strip(), flush=True)
            match = re.search(r"GL back buffer .*different=(\d+)/15 hash=(\w+)", line)
            if match and int(match[1]):
                frames += 1
                hashes.add(match[2])
        status = proc.wait()
    print(f"nonuniform frames after map={frames}, distinct samples={len(hashes)}, exit={status}")
    missing = [marker for marker in required if marker not in seen]
    if missing:
        print("missing:", ", ".join(missing), file=sys.stderr)
    moved = len(positions) >= 2 and math.dist(positions[-2], positions[-1]) > 1
    if args.pad_motion:
        moved = moved and len(positions) == 3 and math.dist(*positions[:2]) < 1
    print(f"position changed after {'left stick' if args.pad_motion else '+forward'}: {moved}")
    print(f"particle errors: {particle_errors}")
    return int(bool(status or missing or not moved or len(hashes) < 2 or particle_errors))


if __name__ == "__main__":
    sys.exit(main())

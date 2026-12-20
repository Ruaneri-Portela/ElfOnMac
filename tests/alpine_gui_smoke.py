#!/usr/bin/env python3
"""Check that installed Alpine desktop entries open viewable X11 windows."""
import argparse
import configparser
import os
from pathlib import Path
import re
import shlex
import signal
import subprocess
import time


WINDOW = re.compile(r'^\s+(0x[\da-f]+) "([^"]*)": \("([^"]*)" "([^"]*)"\)\s+(\d+)x(\d+)\+')
MEDIA = "/mnt/eom-gui"


def desktop_entries(rootfs):
    for path in sorted((rootfs / "usr/share/applications").glob("*.desktop")):
        config = configparser.ConfigParser(interpolation=None, strict=False)
        config.read(path, encoding="utf-8")
        entry = config["Desktop Entry"]
        if entry.get("Type") != "Application" or entry.getboolean("Terminal", fallback=False):
            continue
        command = [part for part in shlex.split(entry["Exec"]) if not part.startswith("%")]
        yield path.stem, command
    yield "ffplay", ["ffplay"]


def process_tree(pid):
    """The pid and all its descendants, to attribute X windows to the app."""
    output = subprocess.run(["ps", "-axo", "pid=,ppid="], text=True,
                            capture_output=True).stdout
    children = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 2:
            children.setdefault(int(fields[1]), []).append(int(fields[0]))
    seen, todo = set(), [pid]
    while todo:
        current = todo.pop()
        if current in seen:
            continue
        seen.add(current)
        todo.extend(children.get(current, ()))
    return seen


def window_pid(xprop, xid):
    output = subprocess.run([xprop, "-id", xid, "_NET_WM_PID"], text=True,
                            timeout=4, capture_output=True).stdout
    match = re.search(r"=\s*(\d+)", output)
    return int(match.group(1)) if match else None


def visible_windows(xwininfo, xprop, before, classes, tree):
    # XQuartz can destroy a window while xwininfo walks the tree. Its partial
    # listing still contains valid candidates, checked with -id below.
    output = subprocess.run([xwininfo, "-root", "-tree"], text=True, timeout=4,
                            capture_output=True).stdout
    for line in output.splitlines():
        match = WINDOW.match(line)
        if not match:
            continue
        xid, title, name, klass, width, height = match.groups()
        if min(int(width), int(height)) < 32 or (xid, title) in before:
            continue
        pid = window_pid(xprop, xid)
        if pid is not None:
            # A foreign app can map its window during the test; only windows
            # from this app's process tree count.
            if tree is not None and pid not in tree:
                continue
        elif classes and not ({name.lower(), klass.lower()} & classes):
            continue
        info = subprocess.run([xwininfo, "-id", xid, "-stats"], text=True, timeout=4,
                              capture_output=True)
        if "Map State: IsViewable" in info.stdout:
            yield xid, title


def app_command(rootfs, desktop, command):
    app = Path(command[0]).name
    args = command[1:]
    if app == "ffplay":
        args = ["-autoexit", f"{MEDIA}/clip.mp4"]
    elif app == "mpv":
        args = ["--no-config", "--vo=gpu", "--gpu-context=x11egl", f"{MEDIA}/clip.mp4"]
    elif app == "parole":
        args = ["--no-plugins", f"{MEDIA}/clip.webm"]
    elif app == "hardinfo2":
        args += ["--skip-benchmarks"]
    elif app == "chromium":
        # The sweep runs as root: chromium refuses to start without this.
        # The GPU process cannot initialize CGL after the guest fork, so
        # software rendering keeps the browser usable.
        args += ["--no-sandbox", "--disable-gpu"]
    elif desktop in ("pcmanfm", "pcmanfm-qt", "thunar"):
        args += ["/usr/share"]
    elif desktop == "xfce4-terminal":
        args = ["--disable-server", "--hold", "-e", "/bin/echo ElfOnMac-terminal"]
    elif app == "lxshortcut":
        args = ["-o", f"{MEDIA}/shortcut.desktop"]
    # Respect the desktop entry's executable. Replacing an absolute Exec
    # with a same-named PATH wrapper adds an unintended fork/exec path.
    if Path(command[0]).is_absolute():
        host = rootfs / command[0].lstrip("/")
        if host.is_file() or host.is_symlink():
            return [command[0], *args]
        raise FileNotFoundError(command[0])
    for directory in ("/usr/local/bin", "/usr/bin", "/bin"):
        candidate = f"{directory}/{app}"
        host = rootfs / candidate.lstrip("/")
        if host.is_file() or host.is_symlink():
            return [candidate, *args]
    raise FileNotFoundError(app)


def stop(process):
    # Clean up the guest process group, including dbus-run-session's children.
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(process.pid, sig)
        except ProcessLookupError:
            break
        try:
            process.wait(timeout=3)
            break
        except subprocess.TimeoutExpired:
            continue


def exit_state(process):
    """Return the exit code, or None when the app is still running."""
    return process.poll()


def run_app(options, base, desktop, command, env):
    app = Path(command[0]).name
    classes = {app.lower()}
    aliases = {"thunar-settings": {"thunar"}, "uxterm": {"xterm"},
               "mousepad": {"org.xfce.mousepad"},
               "xfce4-taskmanager": {"xfce-taskmanager", "taskmanager"}}
    classes.update(aliases.get(app, ()))
    if app in {"lxshortcut", "libfm-pref-apps", "thunar-settings"}:
        # Dialog-only applications can use the WM_CLASS of the parent toolkit.
        classes = set()
    before = set(visible_windows(options.xwininfo, options.xprop, set(), classes, None))
    args = app_command(options.rootfs, desktop, command)
    if app == "mpv":
        args.insert(1, "--ao=pulse" if options.pulseaudio else "--ao=null")
    if app == "ffplay":
        env = dict(env, SDL_RENDER_DRIVER=env.get("SDL_RENDER_DRIVER", "software"))
    if app == "parole":
        env = dict(env, GST_REGISTRY_FORK="no", GST_REGISTRY=f"{MEDIA}/gst-registry.bin")
        base = [part for part in base if part != "--gpu"]
    if app in {"parole", "thunar", "thunar-settings", "pcmanfm-qt", "xfce4-terminal"}:
        args = ["/usr/bin/dbus-run-session", *args]
    log = options.output / f"{desktop}.log"
    seen = set()
    exit_code = None
    media_exit = app in {"ffplay", "mpv"}
    with log.open("wb") as stream:
        process = subprocess.Popen([*base, *args], start_new_session=True, env=env,
                                   stdout=stream, stderr=subprocess.STDOUT)
        started = time.monotonic()
        try:
            while time.monotonic() - started < options.seconds:
                seen.update(visible_windows(options.xwininfo, options.xprop, before,
                                            classes, process_tree(process.pid)))
                exit_code = process.poll()
                if exit_code is not None:
                    break
                if seen and not media_exit and time.monotonic() - started >= 3:
                    break
                time.sleep(0.2)
        finally:
            stop(process)
    passed = bool(seen) and (exit_code == 0 if media_exit else exit_code in (None, 0))
    titles = ", ".join(sorted({title for _, title in seen})) or "no viewable window"
    print(f"{'PASS' if passed else 'FAIL'} {desktop}: {titles} (exit={exit_code}, {log})",
          flush=True)
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=lambda p: Path(p).resolve())
    parser.add_argument("rootfs", type=lambda p: Path(p).resolve())
    parser.add_argument("shims", type=lambda p: Path(p).resolve())
    parser.add_argument("output", type=lambda p: Path(p).resolve())
    parser.add_argument("--xwininfo", default="/opt/X11/bin/xwininfo")
    parser.add_argument("--xprop", default="/opt/X11/bin/xprop")
    parser.add_argument("--app", action="append", help="Desktop entry ID; repeat to select multiple")
    parser.add_argument("--seconds", type=int, default=20)
    parser.add_argument("--retries", type=int, default=0,
                        help="retry a failing case this many times (flaky apps)")
    parser.add_argument("--pulseaudio", action="store_true")
    options = parser.parse_args()
    if options.seconds < 4:
        parser.error("--seconds must be at least 4")
    options.output.mkdir(parents=True, exist_ok=True)
    subprocess.run([options.xwininfo, "-root", "-stats"], check=True,
                   stdout=subprocess.DEVNULL, timeout=4)
    for name, encoder in (("clip.mp4", ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac"]),
                          ("clip.webm", ["-c:v", "libvpx", "-deadline", "realtime", "-c:a", "libopus"])):
        subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                        "testsrc2=size=320x240:rate=25", "-f", "lavfi", "-i", "sine=frequency=440",
                        "-t", "5", *encoder, options.output / name], check=True, timeout=30)
    base = ["timeout", "-k", "1", str(options.seconds + 5), options.launcher,
            "--root", options.rootfs, "--x11", "--gpu", "--bind", f"{options.output}:{MEDIA}"]
    if options.pulseaudio:
        base.append("--pulseaudio")
    env = dict(os.environ, ELFONMAC_LIB_PATH=str(options.shims), NO_AT_BRIDGE="1")
    if not options.pulseaudio:
        # Keep the fixture's audio track; the SDL/mpv audio clocks can run without
        # a physical output device in the window smoke test.
        env.update(SDL_AUDIODRIVER="dummy", AUDIODEV="null")
    entries = dict(desktop_entries(options.rootfs))
    selected = options.app or list(entries)
    unknown = set(selected) - entries.keys()
    if unknown:
        parser.error(f"unknown desktop entries: {', '.join(sorted(unknown))}")
    results = []
    for desktop in selected:
        ok = False
        for attempt in range(options.retries + 1):
            try:
                ok = run_app(options, base, desktop, entries[desktop], env)
            except FileNotFoundError as err:
                print(f"FAIL {desktop}: missing {err}", flush=True)
                ok = False
                break
            if ok:
                break
            if attempt < options.retries:
                print(f"RETRY {desktop} ({attempt + 1}/{options.retries})", flush=True)
        results.append(ok)
    print(f"{sum(results)}/{len(results)} desktop cases passed")
    return 0 if results and all(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())

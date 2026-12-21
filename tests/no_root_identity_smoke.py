#!/usr/bin/env python3
"""Verify --no-root forwards the invoking user into a --root session, and that
chroot proc/mount views never expose host paths."""
import os
import pwd
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def guest(loader, bind_dir, busybox_name, root, forward, script):
    command = ["timeout", "-k", "1", "8", str(loader), "--root", str(root)]
    if forward:
        command.append("--no-root")
    command += ["--bind", f"{bind_dir}:/usr/bin", "--exec",
                f"/usr/bin/{busybox_name}", "sh", "-c", script]
    return subprocess.run(command, text=True, capture_output=True, timeout=12)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER BUSYBOX.ELF")
    loader = Path(sys.argv[1]).resolve(strict=True)
    source = Path(sys.argv[2]).resolve(strict=True)
    tmpdir = os.environ.get("TMPDIR")
    with tempfile.TemporaryDirectory(prefix="eom-no-root-", dir=tmpdir) as tmp:
        root = Path(tmp)
        bind_dir = root / "usr/bin"
        bind_dir.mkdir(parents=True)
        busybox = bind_dir / source.name
        shutil.copy2(source, busybox)
        busybox.chmod(0o755)
        bb = f"/usr/bin/{busybox.name}"

        result = guest(loader, bind_dir, busybox.name, root, False,
                       f"{bb} id -u; {bb} cat /proc/mounts")
        assert result.returncode == 0 and result.stdout.splitlines()[0] == "0", (
            result.returncode, result.stdout, result.stderr)
        assert all(line.startswith("/dev/eom ") for line in result.stdout.splitlines()[1:]), (
            result.stdout)

        script = (f"{bb} id -u; {bb} whoami; {bb} cat /proc/mounts; "
                  f"{bb} tr '\\0' '\\n' < /proc/self/environ")
        result = guest(loader, bind_dir, busybox.name, root, True, script)
        assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
        lines = result.stdout.splitlines()
        assert lines[0] == str(os.getuid()), lines[:2]
        assert lines[1] == pwd.getpwuid(os.getuid()).pw_name, lines[:2]
        env_at = next(i for i, line in enumerate(lines) if "=" in line)
        mounts = lines[2:env_at]
        assert mounts and all(line.startswith("/dev/eom ") for line in mounts), mounts
        environ = "\n".join(lines[env_at:])
        assert "EOM_" not in environ, environ
        assert f"HOME={Path.home()}" not in environ, environ
        assert "HOME=" in environ and "TMPDIR=/tmp" in environ, environ
        whole = "\n".join(lines)
        assert str(root) not in whole and str(bind_dir) not in whole, whole
        print("PASS: --no-root forwards uid/gid/name and hides host paths")


if __name__ == "__main__":
    main()

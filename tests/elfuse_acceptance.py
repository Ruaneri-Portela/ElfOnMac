#!/usr/bin/env python3
"""Run the standalone ElfOnMac BusyBox parity acceptance matrix.

Results are emitted as JSON Lines. Guest timings are launch-to-exit samples;
artifact sizes and signature verification are measurements, not threshold
assertions.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import time
import unittest
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[1]
SMOKE_CASES = (
    ("echo", ("echo", "elfuse-parity"), "elfuse-parity\n"),
    ("printf", ("printf", "%s:%d\n", "elfuse", "7"), "elfuse:7\n"),
    ("true", ("true",), ""),
    ("uname", ("uname", "-s"), "Linux\n"),
)
DEFAULT_NATIVE_LAUNCHER = REPO_ROOT / "build/eom"
DEFAULT_NATIVE_GUEST = REPO_ROOT / "assets/busybox.elf"
DEFAULT_ROSETTA_GUEST = REPO_ROOT / "tests/linux_amd64/busybox-linux-x64"


@dataclass(frozen=True)
class CaseOutcome:
    status: str
    returncode: int | None
    stdout: str
    stderr: str
    elapsed_ms: float | None
    message: str = ""


def compare_results(left: CaseOutcome, right: CaseOutcome) -> tuple[str, str]:
    """Compare successful guest results, excluding host-specific timing."""
    if left.status != "PASS" or right.status != "PASS":
        return "SKIP", "both backends must pass before their outputs can be compared"
    if left.returncode != right.returncode:
        return "FAIL", f"exit codes differ: {left.returncode} != {right.returncode}"
    if left.stdout != right.stdout:
        return "FAIL", "stdout differs"
    return "PASS", "exit code and stdout match"


def emit(status: str, name: str, **fields: Any) -> None:
    print(json.dumps({"type": "result", "status": status, "name": name, **fields},
                     sort_keys=True, ensure_ascii=False))


def emit_measurement(name: str, **fields: Any) -> None:
    print(json.dumps({"type": "measurement", "name": name, **fields},
                     sort_keys=True, ensure_ascii=False))


def resolved_path(value: str | None) -> Path | None:
    return Path(value).expanduser().resolve() if value else None


def resolve_executable(value: str | None) -> Path | None:
    if not value:
        return None
    discovered = shutil.which(value)
    if discovered:
        return Path(discovered).resolve()
    return Path(value).expanduser().resolve()


def find_busybox(rootfs: Path, configured: str | None) -> tuple[Path, str] | None:
    """Return a host path and guest-visible path for a BusyBox inside rootfs."""
    candidates = [configured] if configured else [
        "/bin/busybox",
        "/usr/bin/busybox",
        "/usr/local/bin/busybox",
    ]
    for candidate in candidates:
        if not candidate:
            continue
        path = Path(candidate).expanduser()
        if path.is_absolute() and path.is_file():
            try:
                guest_path = "/" + path.resolve().relative_to(rootfs).as_posix()
            except ValueError:
                continue
            return path.resolve(), guest_path
        guest_path = "/" + candidate.lstrip("/")
        host_path = rootfs / guest_path.lstrip("/")
        if host_path.is_file():
            return host_path.resolve(), guest_path
    return None


def run_guest(command: list[str], timeout_seconds: float,
              expected_stdout: str) -> CaseOutcome:
    start = time.monotonic()
    try:
        completed = subprocess.run(
            command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_seconds,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        elapsed_ms = (time.monotonic() - start) * 1000
        return CaseOutcome(
            "FAIL", None,
            _as_text(exc.stdout), _as_text(exc.stderr), elapsed_ms,
            f"guest invocation exceeded {timeout_seconds:g}s timeout",
        )
    except OSError as exc:
        elapsed_ms = (time.monotonic() - start) * 1000
        return CaseOutcome("FAIL", None, "", "", elapsed_ms,
                           f"could not start guest invocation: {exc}")

    elapsed_ms = (time.monotonic() - start) * 1000
    status = "PASS" if completed.returncode == 0 and completed.stdout == expected_stdout else "FAIL"
    if status == "PASS":
        message = "exit code and expected stdout match"
    elif completed.returncode != 0:
        message = f"guest exited with status {completed.returncode}"
    else:
        message = "stdout did not match the expected output"
    return CaseOutcome(status, completed.returncode, completed.stdout,
                       completed.stderr, elapsed_ms, message)


def _as_text(value: str | bytes | None) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value


def publish_outcome(name: str, outcome: CaseOutcome,
                    expected_stdout: str) -> None:
    fields: dict[str, Any] = {
        "message": outcome.message,
        "returncode": outcome.returncode,
        "stdout": outcome.stdout,
        "stderr": outcome.stderr,
        "expected_stdout": expected_stdout,
    }
    if outcome.elapsed_ms is not None:
        fields["startup_ms"] = round(outcome.elapsed_ms, 3)
        fields["timing_definition"] = "process launch through guest exit"
    emit(outcome.status, name, **fields)


def skipped_backend(backend: str, reason: str) -> dict[str, CaseOutcome]:
    outcomes: dict[str, CaseOutcome] = {}
    for case_name, _argv, expected in SMOKE_CASES:
        emit("SKIP", f"{backend}/{case_name}", message=reason)
        outcomes[case_name] = CaseOutcome("SKIP", None, "", "", None, reason)
    return outcomes


def failed_backend(backend: str, reason: str) -> dict[str, CaseOutcome]:
    outcomes: dict[str, CaseOutcome] = {}
    for case_name, _argv, expected in SMOKE_CASES:
        emit("FAIL", f"{backend}/{case_name}", message=reason,
             expected_stdout=expected)
        outcomes[case_name] = CaseOutcome("FAIL", None, "", "", None, reason)
    return outcomes


def run_matrix(backend: str, command_for_case: Any,
               timeout_seconds: float) -> dict[str, CaseOutcome]:
    outcomes: dict[str, CaseOutcome] = {}
    for case_name, argv, expected in SMOKE_CASES:
        outcome = run_guest(command_for_case(argv), timeout_seconds, expected)
        publish_outcome(f"{backend}/{case_name}", outcome, expected)
        outcomes[case_name] = outcome
    return outcomes


def compare_matrices(left_name: str, left: dict[str, CaseOutcome],
                     right_name: str, right: dict[str, CaseOutcome]) -> None:
    for case_name, _argv, _expected in SMOKE_CASES:
        status, message = compare_results(left[case_name], right[case_name])
        emit(status, f"compare/{left_name}-vs-{right_name}/{case_name}",
             message=message)


def parse_otool_rpaths(output: str) -> list[str]:
    rpaths: list[str] = []
    in_rpath = False
    for line in output.splitlines():
        stripped = line.strip()
        if stripped.startswith("cmd "):
            in_rpath = stripped == "cmd LC_RPATH"
        elif in_rpath:
            match = re.match(r"path\s+(.+?)\s+\(offset", stripped)
            if match:
                rpaths.append(match.group(1))
                in_rpath = False
    return rpaths


def expand_install_name(name: str, launcher: Path,
                        rpaths: list[str]) -> list[Path]:
    parent = launcher.parent
    if name.startswith("@loader_path/") or name.startswith("@executable_path/"):
        return [parent / name.split("/", 1)[1]]
    if name.startswith("@rpath/"):
        suffix = name[len("@rpath/"):]
        paths = []
        for rpath in rpaths:
            base = rpath.replace("@loader_path", str(parent))
            base = base.replace("@executable_path", str(parent))
            paths.append(Path(base) / suffix)
        return paths
    return [Path(name)]


def artifact_metrics(launcher: Path, label: str) -> None:
    record: dict[str, Any] = {
        "launcher": str(launcher),
        "launcher_bytes": launcher.stat().st_size,
        "codesign_verified": None,
        "runtime_dependencies": [],
        "runtime_dependencies_resolved_bytes": 0,
        "unresolved_dependency_count": 0,
        "target_assessment": "measurement only; no size threshold evaluated",
    }
    codesign = shutil.which("codesign")
    if codesign:
        try:
            checked = subprocess.run(
                [codesign, "--verify", "--strict", str(launcher)],
                capture_output=True, text=True, timeout=10, check=False,
            )
            record["codesign_verified"] = checked.returncode == 0
            if checked.returncode:
                record["codesign_message"] = (checked.stderr or checked.stdout).strip()
        except (OSError, subprocess.TimeoutExpired) as exc:
            record["codesign_message"] = str(exc)
    else:
        record["codesign_message"] = "codesign tool unavailable"

    otool = shutil.which("otool")
    if otool:
        try:
            libraries = subprocess.run(
                [otool, "-L", str(launcher)],
                capture_output=True, text=True, timeout=10, check=False,
            )
            load_commands = subprocess.run(
                [otool, "-l", str(launcher)],
                capture_output=True, text=True, timeout=10, check=False,
            )
            if libraries.returncode == 0:
                rpaths = parse_otool_rpaths(load_commands.stdout)
                for line in libraries.stdout.splitlines()[1:]:
                    match = re.match(r"\s*(.+?)\s+\(compatibility version", line)
                    if not match:
                        continue
                    install_name = match.group(1)
                    resolved = next(
                        (candidate.resolve() for candidate in
                         expand_install_name(install_name, launcher, rpaths)
                         if candidate.is_file()),
                        None,
                    )
                    size = resolved.stat().st_size if resolved else None
                    record["runtime_dependencies"].append({
                        "install_name": install_name,
                        "resolved_path": str(resolved) if resolved else None,
                        "file_bytes": size,
                    })
                    if size is None:
                        record["unresolved_dependency_count"] += 1
                    else:
                        record["runtime_dependencies_resolved_bytes"] += size
            else:
                record["dependency_scan_message"] = (
                    libraries.stderr or libraries.stdout
                ).strip()
        except (OSError, subprocess.TimeoutExpired) as exc:
            record["dependency_scan_message"] = str(exc)
    else:
        record["dependency_scan_message"] = "otool tool unavailable"
    emit_measurement(f"{label}/artifact-sizes-and-signature", **record)


def run_rosetta(args: argparse.Namespace, native_launcher: Path | None,
                timeout_seconds: float) -> dict[str, CaseOutcome]:
    if sys.platform != "darwin":
        return skipped_backend("rosetta", "Rosetta launcher path requires macOS")
    configured_launcher = args.rosetta_launcher
    launcher = resolved_path(configured_launcher) if configured_launcher else native_launcher
    if launcher is None or not launcher.is_file() or not os.access(launcher, os.X_OK):
        return skipped_backend("rosetta", "universal launcher is unavailable")

    lipo = shutil.which("lipo")
    if not lipo:
        return skipped_backend("rosetta", "lipo tool unavailable; cannot inspect launcher slices")
    try:
        slices = subprocess.run(
            [lipo, "-archs", str(launcher)], capture_output=True, text=True,
            timeout=10, check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return skipped_backend("rosetta", f"could not inspect launcher slices: {exc}")
    if slices.returncode != 0:
        return skipped_backend("rosetta", "launcher architecture slices could not be inspected")
    if "x86_64" not in slices.stdout.split():
        return skipped_backend("rosetta", "launcher is missing the x86_64 slice")
    artifact_metrics(launcher, "rosetta-launcher")

    arch = "/usr/bin/arch"
    if not Path(arch).is_file():
        return skipped_backend("rosetta", "/usr/bin/arch is unavailable")
    try:
        probe = subprocess.run(
            [arch, "-x86_64", "/usr/bin/true"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=5, check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        return skipped_backend("rosetta", "Rosetta x86_64 execution is unavailable")
    if probe.returncode != 0:
        return skipped_backend("rosetta", "Rosetta x86_64 execution is unavailable")

    rootfs = resolved_path(args.rosetta_rootfs)
    if args.rosetta_rootfs and (rootfs is None or not rootfs.is_dir()):
        return skipped_backend("rosetta", "configured Rosetta rootfs is unavailable")
    guest_setting = args.rosetta_guest
    if rootfs:
        guest_info = find_busybox(rootfs, guest_setting)
        if guest_info is None:
            return skipped_backend("rosetta", "x86_64 BusyBox is unavailable in the configured rootfs")
        _host_guest, guest_path = guest_info
        prefix = [str(launcher), "--root", str(rootfs), guest_path]
    else:
        guest = resolved_path(guest_setting) if guest_setting else DEFAULT_ROSETTA_GUEST
        if not guest.is_file():
            return skipped_backend("rosetta", "x86_64 BusyBox guest fixture is unavailable")
        prefix = [str(launcher), str(guest)]

    return run_matrix("rosetta", lambda argv: prefix + list(argv), timeout_seconds)


def run_qemu(args: argparse.Namespace,
             timeout_seconds: float) -> dict[str, CaseOutcome]:
    rootfs_configured = bool(args.qemu_rootfs)
    if not rootfs_configured:
        return skipped_backend("qemu", "QEMU rootfs not configured")
    rootfs = resolved_path(args.qemu_rootfs)
    if rootfs is None or not rootfs.is_dir():
        reason = "configured QEMU rootfs does not exist or is not a directory"
        return failed_backend("qemu", reason)

    if args.qemu_binary:
        binary = resolve_executable(args.qemu_binary)
    else:
        discovered = shutil.which("qemu-aarch64")
        binary = Path(discovered).resolve() if discovered else None
    if binary is None or not binary.is_file() or not os.access(binary, os.X_OK):
        return skipped_backend("qemu", "QEMU user-mode executable is unavailable")

    busybox = find_busybox(rootfs, args.qemu_busybox)
    if busybox is None:
        return failed_backend(
            "qemu", "BusyBox guest is unavailable in the configured QEMU rootfs")
    host_guest, _guest_path = busybox
    return run_matrix(
        "qemu",
        lambda argv: [str(binary), "-L", str(rootfs), str(host_guest), *argv],
        timeout_seconds,
    )


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Run deterministic BusyBox cases through ElfOnMac, optionally "
            "compare with QEMU user-mode, and exercise the x86-64 Rosetta route."
        ),
        epilog=(
            "Environment: ELFUSE_NATIVE_LAUNCHER, ELFUSE_NATIVE_GUEST, "
            "ELFUSE_QEMU_BINARY, ELFUSE_QEMU_ROOTFS, ELFUSE_QEMU_BUSYBOX, "
            "ELFUSE_ROSETTA_LAUNCHER, ELFUSE_ROSETTA_ROOTFS, "
            "ELFUSE_ROSETTA_GUEST, ELFUSE_TIMEOUT_SECONDS. Results are JSON Lines."
        ),
    )
    parser.add_argument("--native-launcher", default=os.environ.get(
        "ELFUSE_NATIVE_LAUNCHER", str(DEFAULT_NATIVE_LAUNCHER)),
        help="ElfOnMac launcher (default: build/eom; env: ELFUSE_NATIVE_LAUNCHER)")
    parser.add_argument("--native-guest", default=os.environ.get(
        "ELFUSE_NATIVE_GUEST", str(DEFAULT_NATIVE_GUEST)),
        help="standalone native-architecture BusyBox ELF")
    parser.add_argument("--qemu-binary", default=os.environ.get("ELFUSE_QEMU_BINARY"),
                        help="QEMU user-mode binary (default: qemu-aarch64 from PATH)")
    parser.add_argument("--qemu-rootfs", default=os.environ.get("ELFUSE_QEMU_ROOTFS"),
                        help="QEMU guest rootfs; enables the QEMU matrix")
    parser.add_argument("--qemu-busybox", default=os.environ.get("ELFUSE_QEMU_BUSYBOX"),
                        help="BusyBox path inside the QEMU rootfs")
    parser.add_argument("--rosetta-launcher", default=os.environ.get(
        "ELFUSE_ROSETTA_LAUNCHER"),
        help="universal ElfOnMac launcher (defaults to --native-launcher)")
    parser.add_argument("--rosetta-rootfs", default=os.environ.get(
        "ELFUSE_ROSETTA_ROOTFS"),
        help="optional x86-64 Linux rootfs for Rosetta BusyBox")
    parser.add_argument("--rosetta-guest", default=os.environ.get(
        "ELFUSE_ROSETTA_GUEST"),
        help="x86-64 BusyBox ELF, or path inside --rosetta-rootfs")
    parser.add_argument("--timeout", type=float, default=float(os.environ.get(
        "ELFUSE_TIMEOUT_SECONDS", "10")),
        help="timeout for each guest invocation in seconds (default: 10)")
    parser.add_argument("--self-check", action="store_true",
                        help="run built-in helper/result-comparison unit tests and exit")
    return parser


class HelperTests(unittest.TestCase):
    def test_equal_successful_results_ignore_timings_and_stderr(self) -> None:
        left = CaseOutcome("PASS", 0, "same\n", "left warning", 1.0)
        right = CaseOutcome("PASS", 0, "same\n", "right warning", 9.0)
        self.assertEqual(compare_results(left, right)[0], "PASS")

    def test_different_stdout_fails_comparison(self) -> None:
        left = CaseOutcome("PASS", 0, "one\n", "", 1.0)
        right = CaseOutcome("PASS", 0, "two\n", "", 1.0)
        self.assertEqual(compare_results(left, right)[0], "FAIL")

    def test_different_exit_status_fails_comparison(self) -> None:
        left = CaseOutcome("PASS", 0, "", "", 1.0)
        right = CaseOutcome("PASS", 1, "", "", 1.0)
        self.assertEqual(compare_results(left, right)[0], "FAIL")

    def test_unavailable_result_is_not_reported_as_parity(self) -> None:
        passed = CaseOutcome("PASS", 0, "", "", 1.0)
        skipped = CaseOutcome("SKIP", None, "", "", None)
        self.assertEqual(compare_results(passed, skipped)[0], "SKIP")

    def test_rootfs_busybox_resolution(self) -> None:
        # A non-existent fixture is enough to confirm the resolver returns no
        # accidental host executable when a configured rootfs has no BusyBox.
        self.assertIsNone(find_busybox(REPO_ROOT / "tests", "/missing/busybox"))


def run_self_check() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(HelperTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


def main(argv: list[str] | None = None) -> int:
    parser = make_parser()
    args = parser.parse_args(argv)
    if args.self_check:
        return run_self_check()
    if args.timeout <= 0:
        parser.error("--timeout must be greater than zero")

    native_launcher = resolved_path(args.native_launcher)
    native_guest = resolved_path(args.native_guest)
    if native_launcher is None or not native_launcher.is_file() or not os.access(native_launcher, os.X_OK):
        native = skipped_backend("native", "ElfOnMac native launcher is unavailable")
    elif native_guest is None or not native_guest.is_file():
        native = skipped_backend("native", "native BusyBox guest fixture is unavailable")
    else:
        artifact_metrics(native_launcher, "native-launcher")
        native = run_matrix(
            "native",
            lambda argv: [str(native_launcher), str(native_guest), *argv],
            args.timeout,
        )

    qemu = run_qemu(args, args.timeout)
    compare_matrices("native", native, "qemu", qemu)

    rosetta = run_rosetta(args, native_launcher, args.timeout)
    compare_matrices("native", native, "rosetta", rosetta)

    for backend, outcomes in (("native", native), ("qemu", qemu), ("rosetta", rosetta)):
        samples = [outcome.elapsed_ms for outcome in outcomes.values()
                   if outcome.elapsed_ms is not None]
        if samples:
            emit_measurement(
                f"{backend}/startup-timing-summary",
                metric="launch-to-exit milliseconds",
                samples_ms=[round(sample, 3) for sample in samples],
                median_ms=round(statistics.median(samples), 3),
            )

    result_statuses = {"PASS": 0, "FAIL": 0, "SKIP": 0}
    execution_failures = sum(
        outcome.status == "FAIL"
        for matrix in (native, qemu, rosetta)
        for outcome in matrix.values()
    )
    comparison_statuses = [
        compare_results(left[case_name], right[case_name])[0]
        for left, right in ((native, qemu), (native, rosetta))
        for case_name, _argv, _expected in SMOKE_CASES
    ]
    for matrix in (native, qemu, rosetta):
        for outcome in matrix.values():
            if outcome.status in result_statuses:
                result_statuses[outcome.status] += 1
    for status in comparison_statuses:
        result_statuses[status] += 1
    comparison_failures = comparison_statuses.count("FAIL")
    emit_measurement(
        "summary",
        result_counts=result_statuses,
        comparison_failures=comparison_failures,
        exit_status=1 if execution_failures or comparison_failures else 0,
        note="SKIP means the optional backend or a required tool/fixture was unavailable",
    )
    return 1 if execution_failures or comparison_failures else 0


if __name__ == "__main__":
    raise SystemExit(main())

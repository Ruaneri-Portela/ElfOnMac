#!/usr/bin/env python3
"""Run a Linux rootfs's ELF executables through the ElfOnMac libc stub."""
import argparse, os, re, signal, subprocess, sys, time

ROOTFS = "assets/eom-rootfs"
LOADER = "./build/ElfOnMac"
SKIP = {
    "init", "telinit", "shutdown", "reboot", "halt", "poweroff", "kexec",
    "pivot_root", "chroot", "mount", "umount", "swapon", "swapoff", "fsck",
    "mkfs", "mke2fs", "mkswap", "fdisk", "sfdisk", "parted", "dd",
    "passwd", "useradd", "userdel", "groupadd", "sshd", "login", "su",
}

def elf_exe(path):
    try:
        if not os.path.isfile(path):
            return False
        st = os.stat(path)
        if not st.st_mode & 0o111:
            return False
        with open(path, "rb") as f:
            data = f.read(64)
            if data[:4] != b"\x7fELF" or data[4] != 2:
                return False
            etype = int.from_bytes(data[16:18], "little")
            e_phoff = int.from_bytes(data[32:40], "little")
            e_phentsize = int.from_bytes(data[54:56], "little")
            e_phnum = int.from_bytes(data[56:58], "little")
            f.seek(e_phoff)
            for _ in range(e_phnum):
                ph = f.read(e_phentsize)
                if len(ph) < 4:
                    break
                if int.from_bytes(ph[:4], "little") == 3:  # PT_INTERP
                    return True
        return etype == 2  # static ET_EXEC
    except OSError:
        return False

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--timeout", type=int, default=8)
    ap.add_argument("--start", default="")
    ap.add_argument("--out", default="/tmp/stub_sweep_report.txt")
    ap.add_argument("--arg", default="--help")
    ap.add_argument("--rootfs", default=ROOTFS,
                    help="root filesystem to sweep (default: %s)" % ROOTFS)
    ap.add_argument("--loader", default=LOADER,
                    help="ElfOnMac executable (default: %s)" % LOADER)
    a = ap.parse_args()
    rootfs = a.rootfs
    loader = a.loader

    cands = []
    for dp, dn, fn in os.walk(rootfs):
        for f in fn:
            p = os.path.join(dp, f)
            g = "/" + os.path.relpath(p, rootfs)
            if os.path.basename(g) in SKIP or ".so" in os.path.basename(g):
                continue
            if g.startswith("/opt/"):
                continue
            if elf_exe(p):
                cands.append(g)
    cands.sort()
    if a.start:
        cands = [c for c in cands if c >= a.start]
    if a.limit:
        cands = cands[: a.limit]

    results = []
    t0 = time.time()
    with open(a.out, "w") as rep:
        for i, g in enumerate(cands):
            cmd = [loader, "--root", rootfs, "--libc-stub", g]
            if a.arg:
                cmd.append(a.arg)
            try:
                p = subprocess.run(cmd, capture_output=True,
                                   timeout=a.timeout, start_new_session=True)
                rc = p.returncode
                out = (p.stdout + p.stderr).decode(errors="replace")
            except subprocess.TimeoutExpired as e:
                rc = "TIMEOUT"
                out = ((e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")) + \
                      ((e.stderr or b"").decode(errors="replace") if isinstance(e.stderr, bytes) else (e.stderr or ""))
            except Exception as e:
                rc, out = "ERROR", str(e)
            syms = sorted(set(re.findall(r"libc stub: unsupported symbol (\S+)", out)))
            deps = sorted(set(re.findall(r"libc stub: unsupported dependency (\S+)", out)))
            link = "cannot link this ELF" in out or "fallback failed" in out
            state = "OK" if rc == 0 else ("UNSUP" if syms else ("DEP" if deps else ("LINKFAIL" if link else str(rc))))
            results.append((g, state, syms))
            line = f"{g}\t{state}\trc={rc}\t{','.join(syms)}\t{','.join(deps)}"
            print(line, flush=True)
            rep.write(line + "\n")
    dt = time.time() - t0
    ok = sum(1 for r in results if r[1] == "OK")
    unsup = [r for r in results if r[1] == "UNSUP"]
    print(f"\n== {len(results)} binaries in {dt:.1f}s: OK={ok} UNSUP={len(unsup)} other={len(results)-ok-len(unsup)}")
    from collections import Counter
    c = Counter(s for r in unsup for s in r[2])
    for sym, n in c.most_common(40):
        print(f"{n:5d}  {sym}")
    deps = Counter(dep for l in open(a.out) if "\tDEP\t" in l
                   for dep in l.rstrip("\n").split("\t")[4].split(",") if dep)
    for dep, n in deps.most_common(15):
        print(f"DEP {n:5d}  {dep}")

if __name__ == "__main__":
    main()

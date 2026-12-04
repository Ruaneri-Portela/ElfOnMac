#!/bin/sh
# Gera a lista de enderecos de imediatos absolutos (via objdump) e roda
# o busybox Linux dentro do ElfOnMac.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BB="$ROOT/tests/linux_amd64/busybox-linux-x64"
LIST="$ROOT/.cache/busybox.imm"

if [ ! -f "$BB" ]; then
  echo "rode build_busybox.sh primeiro"
  exit 1
fi

python3 - "$BB" "$LIST" <<'PY'
import re, subprocess, sys
bb, out = sys.argv[1], sys.argv[2]
ph = subprocess.check_output(['x86_64-linux-readelf','-lW',bb], text=True)
loads = []
for line in ph.splitlines():
    p = re.search(r'LOAD\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)', line)
    if p:
        vaddr = int(p.group(2),16); memsz = int(p.group(5),16)
        loads.append((vaddr, vaddr+memsz))
lo = min(v[0] for v in loads); hi = max(v[1] for v in loads) + 0x10000
ops = {'mov','add','sub','and','or','xor','cmp','test'}
addrs=[]
dis = subprocess.check_output(['x86_64-linux-objdump','-d',bb], text=True)
for line in dis.splitlines():
    m = re.match(r'\s*([0-9a-f]+):\t[0-9a-f ]+\t(\S+)\s+(.*)', line)
    if not m: continue
    addr, op, args = int(m.group(1),16), m.group(2), m.group(3)
    if op not in ops: continue
    im = re.match(r'\$0x([0-9a-f]+),%', args)
    if im and lo <= int(im.group(1),16) < hi:
        addrs.append(addr)
open(out,'w').write('\n'.join('%x'%a for a in addrs)+'\n')
print('[+] %d imediatos absolutos mapeados' % len(addrs))
PY

ELFONMAC_IMM_ADDRS="$LIST" "$ROOT/build/ElfOnMac" "$BB" "$@"

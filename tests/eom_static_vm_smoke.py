"""Generate syscall/VM fixtures without cross compilers or guest libc."""
import pathlib
import struct
import subprocess
import sys
import tempfile


def x86_code(base, fd_only=False, darwin=False):
    b = bytearray()
    fix = []
    def emit(*v): b.extend(v)
    def mov(r,v): emit(0xb8+r); b.extend(struct.pack('<I',v&0xffffffff))
    def push(v): emit(0x68); b.extend(struct.pack('<I',v&0xffffffff))
    def call(n): mov(0,n); emit(0xcd,0x80)
    def cmp(v): emit(0x3d); b.extend(struct.pack('<I',v&0xffffffff))
    def bad(cc=0x85): emit(0x0f,cc); fix.append(len(b)); b.extend(bytes(4))
    def check(v): cmp(v); bad()
    def good_address(): cmp(0xfffff001); bad(0x83)
    def finish(status):
        if darwin: push(status); push(0)
        else: mov(3,status)
        call(1); emit(0xf4)
    if darwin:
        # Raw BSD syscall with the leading dummy return address; indirect write.
        push(5); push(base+0x700); push(1); push(4); push(0)
        call(0); emit(0x8d,0x64,0x24,20); bad(0x82); check(5)
        push(0x7fff); push(0); call(6); emit(0x8d,0x64,0x24,8)
        bad(0x83); check(9)
    else:
        if not fd_only:
            mov(3,0); call(45); emit(0x89,0xc7)  # edi = old brk
            emit(0x8d,0x9f,0,0x10,0,0); call(45); emit(0x39,0xd8); bad()
            emit(0xc6,0x07,0x5a,0x89,0xfb); call(45); emit(0x39,0xd8); bad()
            mov(3,0);mov(1,8192);mov(2,3);mov(6,0x22);mov(7,-1);mov(5,0)
            call(192);good_address();emit(0x89,0xc7)
            emit(0xc7,0x07,0x56,0x4d,0x4f,0x4b,0xc6,0x47,4,10)
            emit(0x83,0xbf,0,0x10,0,0,0);bad()
            emit(0x89,0xfb);mov(1,4096);mov(2,1);call(125);check(0)
        else: mov(7,base+0x700)
        mov(3,1);call(41);good_address();emit(0x89,0xc6)
        emit(0x89,0xf3,0x89,0xf9);mov(2,5);call(4);check(5)
        emit(0x89,0xf3);call(6);check(0)
        emit(0x89,0xf3,0x89,0xf9);mov(2,5);call(4);check(-9)
        if not fd_only:
            emit(0x89,0xfb);mov(1,8192);call(91);check(0)
            mov(3,1);emit(0x89,0xf9);mov(2,5);call(4);check(-14)
            emit(0x57,0x89,0xfb);mov(1,8192);mov(2,3);mov(6,0x100022);mov(7,-1);mov(5,0)
            call(192);emit(0x5f,0x39,0xf8);bad()
            emit(0x83,0x3f,0);bad()
            emit(0x89,0xfb);mov(1,8192);call(91);check(0)
    finish(0); fail=len(b);finish(7)
    for at in fix: struct.pack_into('<i',b,at,fail-at-4)
    return b


def ppc_code(wide):
    b=[]; fix=[]
    def emit(v): b.append(v)
    def li(r,v): emit(0x38000000|(r<<21)|(v&0xffff))
    def mr(dst,src): emit(0x7c000378|(src<<21)|(dst<<16)|(src<<11))
    def call(n): li(0,n);emit(0x44000002)
    def bad(op=0x40820000): fix.append((len(b),op));emit(op)
    def check(v): emit(0x2c030000|(v&0xffff));bad()
    def cmp(a,c): emit(0x7c000000|((1 if wide else 0)<<21)|(a<<16)|(c<<11));bad()
    def success(): bad(0x41830000)
    def error(n): bad(0x40830000);check(n)
    li(3,0);call(45);mr(29,3)
    emit(0x38000000|(28<<21)|(29<<16)|4096);mr(3,28);call(45);cmp(3,28)
    li(4,0x5a);emit(0x98000000|(4<<21)|(29<<16));mr(3,29);call(45);cmp(3,29)
    li(3,0);li(4,8192);li(5,3);li(6,0x22);li(7,-1);li(8,0);call(90 if wide else 192);success();mr(30,3)
    for i,v in enumerate(b'VMOK\n'):li(4,v);emit(0x98000000|(4<<21)|(30<<16)|i)
    emit(0x80000000|(4<<21)|(30<<16)|4096);emit(0x2c040000);bad()
    mr(3,30);li(4,4096);li(5,1);call(125);success();check(0)
    li(3,1);call(41);success();mr(31,3)
    mr(3,31);mr(4,30);li(5,5);call(4);success();check(5)
    mr(3,31);call(6);success();check(0)
    mr(3,31);mr(4,30);li(5,5);call(4);error(9)
    mr(3,30);li(4,8192);call(91);success();check(0)
    li(3,1);mr(4,30);li(5,5);call(4);error(14)
    li(3,0);call(1);fail=len(b);li(3,7);call(1)
    for at,op in fix:b[at]=op|(((fail-at)*4)&0xfffc)
    return struct.pack('>'+str(len(b))+'I',*b)


def image(cpu,fd_only=False,darwin=False):
    wide=cpu=='ppc64';be=cpu!='i386';order='>' if be else '<'
    base=0x100001000 if wide else 0x1000 if darwin else 0x10000
    if darwin:
        seg=struct.pack('<II16sIIIIIIII',1,56,b'__TEXT',base,4096,0,4096,5,5,0,0)
        state=[0]*16;state[10]=base+0x200
        thread=struct.pack('<IIII16I',5,80,1,16,*state)
        header=struct.pack('<7I',0xfeedface,7,3,2,2,len(seg)+len(thread),1)+seg+thread
    else:
        ident=b'\x7fELF'+bytes([2 if wide else 1,2 if be else 1,1])+bytes(9)
        machine={'i386':3,'ppc':20,'ppc64':21}[cpu]
        if wide:
            header=ident+struct.pack('>HHIQQQIHHHHHH',2,machine,1,base+0x200,64,0,2,64,56,1,0,0,0)+struct.pack('>IIQQQQQQ',1,5,0,base,base,4096,4096,4096)
        else:
            header=ident+struct.pack(order+'HHIIIIIHHHHHH',2,machine,1,base+0x200,52,0,0,52,32,1,0,0,0)+struct.pack(order+'IIIIIIII',1,0,base,base,4096,4096,5,4096)
    code=ppc_code(wide) if be else x86_code(base,fd_only,darwin)
    assert len(code)<=0x500
    out=bytearray(4096);out[:len(header)]=header;out[0x200:0x200+len(code)]=code;out[0x700:0x705]=b'VMOK\n'
    return out


def main():
    exe,engine,cpu=sys.argv[1:4];darwin='--macho' in sys.argv
    with tempfile.TemporaryDirectory() as tmp:
        p=pathlib.Path(tmp)/cpu;p.write_bytes(image(cpu,'--fd-only' in sys.argv,darwin));p.chmod(0o755)
        if exe=='native-linux': args=[str(p)]
        elif darwin: args=[exe,'run','--engine',engine,'--cpu',cpu,str(p)]
        else: args=[exe,'--backend',engine,str(p)]
        r=subprocess.run(args,capture_output=True,timeout=15)
        if darwin:
            # MOM also prints mapping and exit diagnostics on stdout.
            assert r.returncode == 0 and r.stdout.splitlines().count(b'VMOK') == 1, r
        else:
            assert r.returncode==0 and r.stdout==b'VMOK\n',r

if __name__=='__main__':main()

# gdb helper: log the calls a guest function makes, one level deep, with their return values.
#   GUEST_FUNC=0x1795130 (or GUEST_SITE=0x179524e) gdb -q -batch -x tools/gdb/calltrace.py --args out/rnc-pc ...
# Guest offsets are relative to the image at 0x800000000. Page-tracking SIGSEGVs pass through.
import os
import gdb

BASE = 0x800000000
# GUEST_SITE: a call instruction; the trace starts in the function it calls from there only.
SITE = int(os.environ['GUEST_SITE'], 16) if os.environ.get('GUEST_SITE') else None
FUNC = int(os.environ.get('GUEST_FUNC', '0'), 16)
LIMIT = int(os.environ.get('GUEST_STEPS', '20000'))
gdb.execute('set pagination off')
gdb.execute('set confirm off')
gdb.execute('handle SIGSEGV nostop noprint pass')
gdb.execute('handle SIGUSR1 SIGUSR2 SIGPIPE SIG32 SIG33 SIG34 SIG35 nostop noprint pass')
# The image is mapped once the runner enters guest code: stop there, then break in the guest.
gdb.execute('break runtime_enter_guest')
gdb.execute('run')
gdb.execute('set scheduler-locking step')
gdb.execute('delete')
gdb.execute(f'break *{BASE + (SITE if SITE is not None else FUNC):#x}')
gdb.execute('continue')
if SITE is not None:
    gdb.execute('stepi', to_string=True)
    FUNC = int(gdb.selected_frame().read_register('rip')) - BASE
frame = gdb.selected_frame()
rsp0 = int(frame.read_register('rsp'))
print(f'== entered {FUNC:#x} rdi={int(frame.read_register("rdi")):#x} rsi={int(frame.read_register("rsi")):#x}')
gdb.execute('delete')
for _ in range(LIMIT):
    pc = int(gdb.selected_frame().read_register('rip'))
    insn = gdb.selected_frame().architecture().disassemble(pc)[0]['asm']
    if insn.startswith('call'):
        gdb.execute('nexti', to_string=True)
        rax = int(gdb.selected_frame().read_register('rax'))
        print(f'  {pc - BASE:#x}: {insn.split(None, 1)[1]:<40} -> rax={rax:#x} al={rax & 0xff}')
        continue
    if insn.startswith('ret') and int(gdb.selected_frame().read_register('rsp')) >= rsp0:
        gdb.execute('stepi', to_string=True)
        rax = int(gdb.selected_frame().read_register('rax'))
        print(f'== returned rax={rax:#x} to {int(gdb.selected_frame().read_register("rip")) - BASE:#x}')
        break
    gdb.execute('stepi', to_string=True)
gdb.execute('kill')

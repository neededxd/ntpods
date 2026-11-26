"""Run a bounded hardware-validation session; append JSON commands to --commands."""
import argparse
import pathlib
import subprocess
import threading
import time

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--hci-port',required=True)
p.add_argument('--audio-port',required=True)
p.add_argument('--commands',type=pathlib.Path,required=True)
p.add_argument('--log',type=pathlib.Path,required=True)
p.add_argument('--seconds',type=int,default=600)
a=p.parse_args()
root=pathlib.Path(__file__).resolve().parents[1]
a.commands.write_text('',encoding='utf-8')
with a.log.open('w',encoding='utf-8') as log:
    child=subprocess.Popen([str(root/'dist'/'NTPods-IF820.exe'),'--hci-port',a.hci_port,'--audio-port',a.audio_port],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding='utf-8',errors='replace',creationflags=subprocess.CREATE_NO_WINDOW)
    def read():
        for line in child.stdout:
            log.write(line);log.flush()
            if not line.lstrip().startswith('@NTPODS {"event":"status"'):
                print(line,end='',flush=True)
    reader=threading.Thread(target=read,daemon=True);reader.start()
    deadline=time.monotonic()+a.seconds
    offset=0
    try:
        while child.poll() is None and time.monotonic()<deadline:
            with a.commands.open(encoding='utf-8-sig') as commands:
                commands.seek(offset)
                for line in commands:
                    if line.endswith('\n'):
                        child.stdin.write(line);child.stdin.flush()
                offset=commands.tell()
            time.sleep(.1)
    finally:
        if child.poll() is None:
            child.stdin.write('{"cmd":"quit"}\n');child.stdin.flush()
            try:child.wait(timeout=10)
            except subprocess.TimeoutExpired:child.kill();child.wait()
        reader.join(timeout=2)
    raise SystemExit(child.returncode)

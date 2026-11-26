"""Exercise HCI Reset and Read Local Version on the exact NTPods USB HCI interface."""
import argparse
import struct
import time
import winreg
import serial
from serial.tools import list_ports

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--port',required=True)
parser.add_argument('--serial',required=True,help='Expected serial of the selected NTPods USB device')
parser.add_argument('--audio-port')
parser.add_argument('--baud',type=int,default=3000000)
args=parser.parse_args()
def is_hci(port):
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,r'SYSTEM\CurrentControlSet\Enum\USB\VID_CAFE&PID_4012&MI_00') as interfaces:
        for index in range(winreg.QueryInfoKey(interfaces)[0]):
            child=winreg.EnumKey(interfaces,index)
            with winreg.OpenKey(interfaces,child+r'\Device Parameters') as parameters:
                if winreg.QueryValueEx(parameters,'PortName')[0].upper()==port.upper(): return True
    return False
matches=[p for p in list_ports.comports() if p.device.upper()==args.port.upper()
         and p.vid==0xcafe and p.pid==0x4012 and p.serial_number==args.serial
         and is_hci(p.device)]
if len(matches)!=1:
    raise SystemExit('The port does not identify the expected NTPods IF820 HCI interface.')
with serial.Serial(args.port,args.baud,timeout=3,write_timeout=3,rtscts=False) as port:
    port.dtr=False
    time.sleep(.03)
    port.dtr=True
    time.sleep(2.5)
    port.reset_input_buffer()
    for opcode,name in [(0x0c03,'HCI Reset'),(0x1001,'Read Local Version')]:
        port.write(struct.pack('<BHB',1,opcode,0))
        deadline=time.monotonic()+5
        while time.monotonic()<deadline:
            packet_type=port.read(1)
            if not packet_type:
                if args.audio_port:
                    with serial.Serial(args.audio_port,3000000,timeout=1) as audio:
                        time.sleep(.15)
                        audio.reset_input_buffer()
                        audio.write(b'NTPD\x04\x00\x00\x00\x00\x00\x00\x00')
                        data=audio.read(256)
                        offset=0
                        while offset+12<=len(data):
                            if data[offset:offset+4]!=b'NTPD': offset+=1; continue
                            length=int.from_bytes(data[offset+6:offset+8],'little')
                            if data[offset+4]==6 and length>=16 and offset+12+length<=len(data):
                                print('Firmware diagnostics:',struct.unpack('<'+'I'*(length//4),data[offset+12:offset+12+length]))
                            offset+=12+length
                raise SystemExit(f'{name}: controller timed out')
            if packet_type!=b'\x04': raise SystemExit(f'Unexpected HCI packet: {packet_type.hex()}')
            header=port.read(2)
            if len(header)!=2: raise SystemExit('Truncated HCI event')
            payload=port.read(header[1])
            if len(payload)!=header[1]: raise SystemExit('Truncated HCI payload')
            if header[0]==0x0e and len(payload)>=4 and int.from_bytes(payload[1:3],'little')==opcode:
                if payload[3]!=0: raise SystemExit(f'{name}: controller error {payload[3]}')
                print(f'{name}: PASS ({payload.hex()})')
                break
        else: raise SystemExit(f'{name}: completion timed out')

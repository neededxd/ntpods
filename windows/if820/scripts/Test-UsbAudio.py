"""Exercise only the NTPods IF820 USB sound card and its PCM serial interface.

No Bluetooth/HCI port is opened, no recording is saved, and default Windows
audio devices/settings are never changed. Run with the project Python:
  tools\\ezurio\\venv\\Scripts\\python.exe scripts\\Test-UsbAudio.py --list
  tools\\ezurio\\venv\\Scripts\\python.exe scripts\\Test-UsbAudio.py --pcm-port COM7
"""
from __future__ import annotations

import argparse
from array import array
import ctypes as C
from ctypes import wintypes as W
import json
import math
import os
import re
import struct
import sys
import threading
import time

MAGIC = b"NTPD"
HEADER = struct.Struct("<4sBBHI")
MAX_PAYLOAD = 4096
DEVICE_TOKEN = "ntpods if820"
WHDR_DONE = 1
WAVE_FORMAT_DIRECT = 8


class FrameParser:
    def __init__(self):
        self.buffer = bytearray()
        self.discarded = 0

    def feed(self, chunk: bytes):
        self.buffer.extend(chunk)
        result = []
        while len(self.buffer) >= 4:
            start = self.buffer.find(MAGIC)
            if start < 0:
                self.discarded += max(0, len(self.buffer) - 3)
                self.buffer[:] = self.buffer[-3:]
                break
            if start:
                self.discarded += start
                del self.buffer[:start]
            if len(self.buffer) < HEADER.size:
                break
            _, kind, flags, length, sequence = HEADER.unpack_from(self.buffer)
            if length > MAX_PAYLOAD or flags:
                self.discarded += 1
                del self.buffer[0]
                continue
            end = HEADER.size + length
            if len(self.buffer) < end:
                break
            result.append((kind, sequence, bytes(self.buffer[HEADER.size:end])))
            del self.buffer[:end]
        assert len(self.buffer) <= MAX_PAYLOAD + HEADER.size
        return result


class WaveFormat(C.Structure):
    _pack_ = 1
    _fields_ = [("wFormatTag", W.WORD), ("nChannels", W.WORD),
                ("nSamplesPerSec", W.DWORD), ("nAvgBytesPerSec", W.DWORD),
                ("nBlockAlign", W.WORD), ("wBitsPerSample", W.WORD),
                ("cbSize", W.WORD)]


class WaveHeader(C.Structure):
    _fields_ = [("lpData", C.c_void_p), ("dwBufferLength", W.DWORD),
                ("dwBytesRecorded", W.DWORD), ("dwUser", C.c_size_t),
                ("dwFlags", W.DWORD), ("dwLoops", W.DWORD),
                ("lpNext", C.c_void_p), ("reserved", C.c_size_t)]


class WaveOutCaps(C.Structure):
    _fields_ = [("wMid", W.WORD), ("wPid", W.WORD),
                ("vDriverVersion", W.DWORD), ("szPname", W.WCHAR * 32),
                ("dwFormats", W.DWORD), ("wChannels", W.WORD),
                ("wReserved1", W.WORD), ("dwSupport", W.DWORD)]


class WaveInCaps(C.Structure):
    _fields_ = WaveOutCaps._fields_[:-1]


def winmm():
    if os.name != "nt":
        raise RuntimeError("This diagnostic requires Windows.")
    dll = C.WinDLL("winmm", use_last_error=True)
    for direction, caps in (("Out", WaveOutCaps), ("In", WaveInCaps)):
        count = getattr(dll, f"wave{direction}GetNumDevs")
        count.argtypes, count.restype = [], W.UINT
        getcaps = getattr(dll, f"wave{direction}GetDevCapsW")
        getcaps.argtypes, getcaps.restype = [C.c_size_t, C.POINTER(caps), W.UINT], W.UINT
        opening = getattr(dll, f"wave{direction}Open")
        opening.argtypes = [C.POINTER(W.HANDLE), W.UINT, C.POINTER(WaveFormat),
                            C.c_size_t, C.c_size_t, W.DWORD]
        opening.restype = W.UINT
        for method in ("PrepareHeader", "UnprepareHeader"):
            function = getattr(dll, f"wave{direction}{method}")
            function.argtypes = [W.HANDLE, C.POINTER(WaveHeader), W.UINT]
            function.restype = W.UINT
        for method in ("Reset", "Close"):
            function = getattr(dll, f"wave{direction}{method}")
            function.argtypes, function.restype = [W.HANDLE], W.UINT
        text = getattr(dll, f"wave{direction}GetErrorTextW")
        text.argtypes, text.restype = [W.UINT, W.LPWSTR, W.UINT], W.UINT
    dll.waveOutWrite.argtypes = [W.HANDLE, C.POINTER(WaveHeader), W.UINT]
    dll.waveOutWrite.restype = W.UINT
    dll.waveInAddBuffer.argtypes = [W.HANDLE, C.POINTER(WaveHeader), W.UINT]
    dll.waveInAddBuffer.restype = W.UINT
    dll.waveInStart.argtypes = dll.waveInStop.argtypes = [W.HANDLE]
    dll.waveInStart.restype = dll.waveInStop.restype = W.UINT
    dll.timeBeginPeriod.argtypes = dll.timeEndPeriod.argtypes = [W.UINT]
    dll.timeBeginPeriod.restype = dll.timeEndPeriod.restype = W.UINT
    return dll


def check_mm(dll, code: int, operation: str, capture=False):
    if code:
        message = C.create_unicode_buffer(256)
        getattr(dll, "waveInGetErrorTextW" if capture else "waveOutGetErrorTextW")(
            code, message, len(message))
        raise RuntimeError(f"{operation}: {message.value} (MMRESULT {code})")


def devices(dll) -> dict:
    found = {"render": [], "capture": []}
    for label, direction, caps_type in (("render", "Out", WaveOutCaps),
                                        ("capture", "In", WaveInCaps)):
        for index in range(getattr(dll, f"wave{direction}GetNumDevs")()):
            caps = caps_type()
            result = getattr(dll, f"wave{direction}GetDevCapsW")(index, C.byref(caps), C.sizeof(caps))
            if not result and DEVICE_TOKEN in caps.szPname.casefold():
                found[label].append({"id": index, "name": caps.szPname,
                                     "channels": caps.wChannels})
    return found


def validate_pcm_port(name: str) -> dict:
    """Confirm the live port VID/PID and its exact registry USB interface."""
    if not re.fullmatch(r"COM[1-9][0-9]{0,5}", name, re.IGNORECASE):
        raise RuntimeError("Select a valid COM port name, e.g. COM7.")
    import winreg
    from serial.tools import list_ports
    candidates = [p for p in list_ports.comports()
                  if p.device.casefold() == name.casefold()
                  and p.vid == 0xCAFE and p.pid == 0x4012]
    if len(candidates) != 1:
        raise RuntimeError(f"{name} is not one connected NTPods IF820 (CAFE:4012) interface.")
    usb_root = r"SYSTEM\CurrentControlSet\Enum\USB"
    matches = []
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, usb_root) as usb:
        for n in range(winreg.QueryInfoKey(usb)[0]):
            hardware = winreg.EnumKey(usb, n)
            lower = hardware.casefold()
            if not ("vid_cafe" in lower and "pid_4012" in lower and "mi_02" in lower):
                continue
            with winreg.OpenKey(usb, hardware) as hw:
                for i in range(winreg.QueryInfoKey(hw)[0]):
                    instance = winreg.EnumKey(hw, i)
                    try:
                        with winreg.OpenKey(hw, instance + r"\Device Parameters") as params:
                            port, _ = winreg.QueryValueEx(params, "PortName")
                        if port.casefold() == name.casefold():
                            matches.append(hardware + "\\" + instance)
                    except FileNotFoundError:
                        pass
    if len(matches) != 1:
        raise RuntimeError(f"Cannot uniquely verify {name} as USB interface MI_02 (PCM); refusing to open it.")
    return {"port": candidates[0].device, "serial": candidates[0].serial_number,
            "vid": "CAFE", "pid": "4012", "interface": "MI_02", "instance": matches[0]}


class WaveStream:
    def __init__(self, dll, device_id: int, rate: int, channels: int, capture: bool):
        self.dll, self.capture = dll, capture
        self.direction = "In" if capture else "Out"
        self.handle = W.HANDLE()
        self.header = WaveHeader()
        self.buffer = None
        self.prepared = False
        self.format = WaveFormat(1, channels, rate, rate * channels * 2, channels * 2, 16, 0)
        code = getattr(dll, f"wave{self.direction}Open")(
            C.byref(self.handle), device_id, C.byref(self.format), 0, 0, WAVE_FORMAT_DIRECT)
        check_mm(dll, code, f"Open {'capture' if capture else 'render'} {rate} Hz", capture)

    def prepare(self, payload: bytes | int):
        if isinstance(payload, int):
            self.buffer = C.create_string_buffer(payload)
            size = payload
        else:
            self.buffer = C.create_string_buffer(payload, len(payload))
            size = len(payload)
        self.header.lpData = C.addressof(self.buffer)
        self.header.dwBufferLength = size
        check_mm(self.dll, getattr(self.dll, f"wave{self.direction}PrepareHeader")(
            self.handle, C.byref(self.header), C.sizeof(self.header)), "Prepare audio buffer", self.capture)
        self.prepared = True

    def start(self):
        operation = self.dll.waveInAddBuffer if self.capture else self.dll.waveOutWrite
        check_mm(self.dll, operation(self.handle, C.byref(self.header), C.sizeof(self.header)),
                 "Queue audio buffer", self.capture)
        if self.capture:
            check_mm(self.dll, self.dll.waveInStart(self.handle), "Start capture", True)

    @property
    def done(self):
        return bool(self.header.dwFlags & WHDR_DONE)

    def captured(self):
        count = min(self.header.dwBytesRecorded, self.header.dwBufferLength)
        return C.string_at(self.header.lpData, count)

    def close(self):
        if not self.handle:
            return
        # Reset returns any queued buffer before unpreparing/freeing its memory.
        if self.capture:
            self.dll.waveInStop(self.handle)
        getattr(self.dll, f"wave{self.direction}Reset")(self.handle)
        unprepare_code = 0
        if self.prepared:
            code = 33
            until = time.monotonic() + 2
            while code == 33 and time.monotonic() < until:  # WAVERR_STILLPLAYING
                code = getattr(self.dll, f"wave{self.direction}UnprepareHeader")(
                    self.handle, C.byref(self.header), C.sizeof(self.header))
                if code == 33:
                    time.sleep(0.01)
            unprepare_code = code
            self.prepared = code != 0
        code = getattr(self.dll, f"wave{self.direction}Close")(self.handle)
        if not code:
            self.handle = W.HANDLE()
        check_mm(self.dll, unprepare_code, "Release audio buffer", self.capture)
        check_mm(self.dll, code, "Close audio device", self.capture)


def tone(rate: int, frames: int, channels: int, frequency: float, amplitude: int,
         start=0, fade=False) -> bytes:
    output = array("h")
    for i in range(frames):
        gain = min(1.0, i / (rate * .01), (frames - 1 - i) / (rate * .01)) if fade else 1.0
        value = round(math.sin(2 * math.pi * frequency * (i + start) / rate) * amplitude * gain)
        output.extend([value] * channels)
    if sys.byteorder != "little":
        output.byteswap()
    return output.tobytes()


def pcm_statistics(payload: bytes, channels: int, rate: int) -> dict:
    samples = array("h")
    samples.frombytes(payload[:len(payload) // (2 * channels) * (2 * channels)])
    if sys.byteorder != "little":
        samples.byteswap()
    mono = samples[::channels]
    if not mono:
        return {"bytes": len(payload), "frames": 0, "peak": 0, "rms": 0, "tone_hz": 0, "nonzero_fraction": 0}
    # Skip startup/drain silence when estimating the test tone's frequency.
    threshold = 20
    first = next((i for i, x in enumerate(mono) if abs(x) > threshold), 0)
    last = next((len(mono) - i for i, x in enumerate(reversed(mono)) if abs(x) > threshold), len(mono))
    signal = mono[first:last]
    crossings = sum(a <= 0 < b for a, b in zip(signal, signal[1:]))
    return {"bytes": len(payload), "frames": len(mono), "peak": max(abs(x) for x in mono),
            "rms": round(math.sqrt(sum(x * x for x in mono) / len(mono)), 2),
            "tone_hz": round(crossings * rate / max(1, len(signal) - 1), 2),
            "nonzero_fraction": round(sum(abs(x) > threshold for x in mono) / len(mono), 4)}


def run_test(dll, port_name: str, duration: float) -> dict:
    import serial
    identity = validate_pcm_port(port_name)
    available = devices(dll)
    if len(available["render"]) != 1 or len(available["capture"]) != 1:
        raise RuntimeError(f"Expected exactly one NTPods IF820 render/capture pair, found {available}")
    render = capture = pcm = None
    stop = threading.Event()
    receiver = injector = None
    playback = bytearray()
    errors = []
    states, hardware_stats = [], []
    packet_count = 0
    injected_bytes = 0
    expected_render = round(duration * 48000) * 4
    expected_capture = round(duration * 64000) * 2
    max_playback = expected_render * 2 + 65536
    parser = FrameParser()
    cleanup_errors = []
    dll.timeBeginPeriod(1)
    try:
        pcm = serial.Serial(identity["port"], baudrate=3000000, timeout=.05, write_timeout=.5,
                            rtscts=False, dsrdtr=False)
        pcm.reset_input_buffer()
        pcm.write(HEADER.pack(MAGIC, 4, 0, 0, 0))

        def receive():
            nonlocal packet_count
            try:
                while not stop.is_set():
                    chunk = pcm.read(min(max(1, pcm.in_waiting), 8192))
                    for kind, sequence, data in parser.feed(chunk):
                        if kind == 1:
                            if len(data) % 4:
                                raise RuntimeError("Misaligned stereo PCM frame")
                            if len(playback) + len(data) > max_playback:
                                raise RuntimeError("Playback exceeded bounded diagnostic buffer")
                            playback.extend(data)
                            packet_count += 1
                        elif kind == 3 and len(data) == 4 and data[2:] == b"\x01\x00":
                            if len(states) < 100:
                                states.append({"playback": bool(data[0]), "microphone": bool(data[1])})
                        elif kind == 6 and len(data) == 16:
                            if len(hardware_stats) < 20:
                                hardware_stats.append(dict(zip(("mic_underruns", "playback_drops", "uart_drops", "mic_drops"), struct.unpack("<4I", data))))
            except Exception as error:
                if not stop.is_set():
                    errors.append(f"PCM receive: {error}")
                    stop.set()

        receiver = threading.Thread(target=receive, name="if820-pcm-rx", daemon=True)
        receiver.start()
        render = WaveStream(dll, available["render"][0]["id"], 48000, 2, False)
        capture = WaveStream(dll, available["capture"][0]["id"], 64000, 1, True)
        render.prepare(tone(48000, expected_render // 4, 2, 660, 1638, fade=True))
        capture.prepare(expected_capture)
        capture.start()

        def inject():
            nonlocal injected_bytes
            frames_per_packet = 320  # 5 ms at 64 kHz; 640 bytes
            started = time.perf_counter()
            offset = 0
            sequence = 1
            try:
                while not stop.is_set() and offset < (duration + .5) * 64000:
                    deadline = started + offset / 64000
                    remaining = deadline - time.perf_counter()
                    if remaining > 0:
                        stop.wait(remaining)
                    if stop.is_set():
                        break
                    data = tone(64000, frames_per_packet, 1, 440, 4096, start=offset)
                    frame = HEADER.pack(MAGIC, 2, 0, len(data), sequence) + data
                    if pcm.write(frame) != len(frame):
                        raise RuntimeError("Short PCM serial write")
                    injected_bytes += len(data)
                    offset += frames_per_packet
                    sequence += 1
            except Exception as error:
                if not stop.is_set():
                    errors.append(f"PCM injection: {error}")
                    stop.set()

        injector = threading.Thread(target=inject, name="if820-mic-inject", daemon=True)
        injector.start()
        render.start()
        deadline = time.monotonic() + duration + 3
        while time.monotonic() < deadline and not stop.is_set():
            if render.done and capture.done:
                break
            time.sleep(.01)
        render_completed, capture_completed = render.done, capture.done
        recorded = capture.captured()
        # Let the PCM bulk endpoint deliver the final render packet.
        time.sleep(.15)
        stop.set()
        injector.join(2)
        receiver.join(2)
        rendered_stats = pcm_statistics(bytes(playback), 2, 48000)
        captured_stats = pcm_statistics(recorded, 1, 64000)
        checks = {
            "render_buffer_completed": render_completed,
            "capture_buffer_completed": capture_completed,
            "render_pcm_count": rendered_stats["bytes"] >= expected_render * .95,
            "render_pcm_signal": rendered_stats["peak"] > 20 and rendered_stats["rms"] > 10,
            "render_tone_660hz": abs(rendered_stats["tone_hz"] - 660) < 25,
            "capture_pcm_count": captured_stats["bytes"] >= expected_capture * .95,
            "capture_pcm_signal": 50 < captured_stats["rms"] < 12000 and 100 < captured_stats["peak"] < 16000,
            "capture_tone_440hz": abs(captured_stats["tone_hz"] - 440) < 25,
            "capture_continuity": captured_stats["nonzero_fraction"] > .65,
            "both_usb_streams_active": any(s["playback"] and s["microphone"] for s in states),
            "no_serial_errors": not errors and parser.discarded == 0,
        }
        result = {"passed": all(checks.values()), "duration_seconds": duration,
                  "identity": identity, "devices": available, "checks": checks,
                  "render_pcm": rendered_stats, "capture_pcm": captured_stats,
                  "render_packets": packet_count, "injected_mic_bytes": injected_bytes,
                  "parser_discarded_bytes": parser.discarded, "states": states,
                  "hardware_stats": hardware_stats, "errors": errors}
    finally:
        stop.set()
        for worker in (injector, receiver):
            if worker:
                worker.join(2)
        for stream in (capture, render):
            if stream:
                try:
                    stream.close()
                except Exception as error:
                    cleanup_errors.append(str(error))
        if pcm:
            pcm.close()
        dll.timeEndPeriod(1)
    if cleanup_errors:
        result["passed"] = False
        result["cleanup_errors"] = cleanup_errors
    return result


def self_test():
    valid = HEADER.pack(MAGIC, 3, 0, 4, 9) + b"\x01\x01\x01\x00"
    for split in range(len(valid) + 1):
        parser = FrameParser()
        frames = parser.feed(valid[:split]) + parser.feed(valid[split:])
        assert frames == [(3, 9, b"\x01\x01\x01\x00")]
    parser = FrameParser()
    assert parser.feed(b"bad" + HEADER.pack(MAGIC, 1, 0, 65535, 0) + valid) == [(3, 9, b"\x01\x01\x01\x00")]
    for channels, rate, frequency in ((1, 64000, 440), (2, 48000, 660)):
        stats = pcm_statistics(tone(rate, rate, channels, frequency, 4096), channels, rate)
        assert stats["frames"] == rate
        assert abs(stats["tone_hz"] - frequency) < 2
        assert 2800 < stats["rms"] < 3000
    if os.name == "nt":
        assert C.sizeof(WaveFormat) == 18
        assert C.sizeof(WaveHeader) == (48 if C.sizeof(C.c_void_p) == 8 else 32)
        assert C.sizeof(WaveOutCaps) == 84 and C.sizeof(WaveInCaps) == 80
    print(json.dumps({"passed": True, "self_test": "framing, tone analysis and WinMM structure layouts"}))


def main():
    arguments = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = arguments.add_mutually_exclusive_group(required=True)
    action.add_argument("--list", action="store_true", help="List only matching NTPods IF820 audio devices")
    action.add_argument("--self-test", action="store_true", help="Test parsing/analysis without opening hardware")
    action.add_argument("--pcm-port", metavar="COMx", help="Run the USB-only duplex test on verified MI_02")
    arguments.add_argument("--duration", type=float, default=3.0, help="Test length, 1 to 10 seconds (default 3)")
    args = arguments.parse_args()
    if not 1 <= args.duration <= 10:
        arguments.error("--duration must be between 1 and 10 seconds")
    if args.self_test:
        self_test()
        return 0
    dll = winmm()
    if args.list:
        print(json.dumps(devices(dll), indent=2))
        return 0
    result = run_test(dll, args.pcm_port, args.duration)
    print(json.dumps(result, indent=2))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(json.dumps({"passed": False, "error": str(error)}), file=sys.stderr)
        raise SystemExit(1)

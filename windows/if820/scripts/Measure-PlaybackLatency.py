"""Measure software playback timing through the running NTPods IF820 host.

This plays a quiet diagnostic marker and tone on the explicitly selected IF820
render endpoint. It opens NO microphone or serial port, records no audio, and
changes no volume/default-device settings. Pause other playback before running.
The installed host must include playback_probe telemetry.

  python scripts/Measure-PlaybackLatency.py --list
  python scripts/Measure-PlaybackLatency.py --run \
    --render-name "Headphones (NTPods IF820 Audio)"
  python scripts/Measure-PlaybackLatency.py --self-test

Measured: waveOutWrite submission -> matching PCM admitted by the host -> the
first marker sample entering the encoder. NOT measured: application click time,
Bluetooth delivery, AirPods buffering/decoding, or sound reaching your ears.
All event intervals use the same Windows QueryPerformanceCounter clock; log-file
write/read delays are excluded. No latency is inferred from buffer completion.

Windows timing/loopback references:
https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps
https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording
"""
from __future__ import annotations

import argparse
from array import array
import ctypes as C
from datetime import datetime, timezone
import importlib.util
import json
import os
from pathlib import Path
import re
import statistics
import sys
import tempfile
import time

SAMPLE_RATE = 48000
MARKER_SYMBOLS = 63
MATCHED_SYMBOLS = 57
SYMBOL_FRAMES = 16
MARKER_FRAMES = MARKER_SYMBOLS * SYMBOL_FRAMES
MARKER_BITS = 0x7E08629E8E4B766A
AMPLITUDE = 512  # -36.1 dBFS peak before the user's existing volume settings.
READ_LIMIT = 64 * 1024
EVENT = re.compile(
    r"(?:^|\s)LATENCY marker id=(\d+) sample=(\d+) receive_qpc=(\d+) "
    r"encode_qpc=(\d+) qpc_hz=(\d+) marker_frames=(\d+) symbol_frames=(\d+) matched_symbols=(\d+) "
    r"sample_min=(\d+) sample_max=(\d+) receive_min_qpc=(\d+) receive_max_qpc=(\d+) "
    r"encode_min_qpc=(\d+) encode_max_qpc=(\d+)(?:\s|$)")
FIELDS = ("id", "sample", "receive_qpc", "encode_qpc", "qpc_hz", "marker_frames", "symbol_frames", "matched_symbols",
          "sample_min", "sample_max", "receive_min_qpc", "receive_max_qpc", "encode_min_qpc", "encode_max_qpc")


def load_audio_helpers():
    spec = importlib.util.spec_from_file_location(
        "if820_usb_audio_latency_helpers", Path(__file__).with_name("Test-UsbAudio.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


audio = load_audio_helpers()


class PerformanceClock:
    def __init__(self):
        kernel = C.WinDLL("kernel32", use_last_error=True)
        self.counter = kernel.QueryPerformanceCounter
        self.counter.argtypes = [C.POINTER(C.c_longlong)]
        self.counter.restype = C.c_int
        frequency = kernel.QueryPerformanceFrequency
        frequency.argtypes = [C.POINTER(C.c_longlong)]
        frequency.restype = C.c_int
        value = C.c_longlong()
        if not frequency(C.byref(value)) or value.value <= 0:
            raise RuntimeError("QueryPerformanceFrequency failed.")
        self.frequency = value.value

    def now(self):
        value = C.c_longlong()
        if not self.counter(C.byref(value)):
            raise RuntimeError("QueryPerformanceCounter failed.")
        return value.value


def select_render(available, exact_name):
    if not exact_name or audio.DEVICE_TOKEN not in exact_name.casefold():
        raise RuntimeError("An explicit NTPods IF820 render name from --list is required.")
    matches = [device for device in available["render"] if device["name"] == exact_name]
    if len(matches) != 1:
        raise RuntimeError(f"Expected exactly one render endpoint named {exact_name!r}; found {len(matches)}.")
    return matches[0]


def marker_pcm():
    samples = array("h")
    for index in range(MARKER_FRAMES):
        symbol = index // SYMBOL_FRAMES
        value = AMPLITUDE if (MARKER_BITS >> (MARKER_SYMBOLS - symbol - 1)) & 1 else -AMPLITUDE
        samples.extend((value, value))
    if sys.byteorder != "little":
        samples.byteswap()
    return samples.tobytes()


def parse_events(text):
    events = []
    for line in text.splitlines():
        if len(line) > 2048:
            continue
        found = EVENT.search(line)
        if found:
            event = dict(zip(FIELDS, map(int, found.groups())))
            if (event["qpc_hz"] > 0 and event["marker_frames"] == MARKER_FRAMES
                    and event["symbol_frames"] == SYMBOL_FRAMES
                    and event["matched_symbols"] == MATCHED_SYMBOLS
                    and 0 < event["receive_min_qpc"] <= event["receive_qpc"] <= event["receive_max_qpc"]
                    and event["receive_qpc"] <= event["encode_qpc"]
                    and event["encode_min_qpc"] <= event["encode_qpc"] <= event["encode_max_qpc"]
                    and event["receive_min_qpc"] <= event["encode_min_qpc"]
                    and event["receive_max_qpc"] <= event["encode_max_qpc"]
                    and event["sample_min"] <= event["sample"] <= event["sample_max"]):
                events.append(event)
    return events


def recent_events(path):
    # Read bounded tails of both files each time. This remains correct when the
    # asynchronous daemon log rotates between polls, without blocking its writer.
    events = {}
    for candidate in (path, Path(str(path) + ".1")):
        try:
            with candidate.open("rb") as source:
                size = source.seek(0, os.SEEK_END)
                offset = max(0, size - READ_LIMIT)
                source.seek(offset)
                data = source.read(READ_LIMIT)
            if offset:
                data = data.partition(b"\n")[2]
            # Ignore a partially written final line until the next poll.
            data = data[:data.rfind(b"\n") + 1]
            for event in parse_events(data.decode("utf-8", errors="replace")):
                events[tuple(event[name] for name in FIELDS)] = event
        except FileNotFoundError:
            continue  # A rename/create gap during rotation is normal.
    return list(events.values())


def correlate(events, before, after, frequency, latest):
    matching = [event for event in events
                if event["qpc_hz"] == frequency
                and before <= event["receive_min_qpc"] <= event["encode_max_qpc"] <= latest]
    if len(matching) != 1:
        return None
    event = matching[0]
    return {
        "marker": event,
        "submit_to_host_pcm_ms": round((event["receive_qpc"] - before) * 1000 / frequency, 3),
        "submit_to_encoder_ingest_ms": round((event["encode_qpc"] - before) * 1000 / frequency, 3),
        "host_pcm_to_encoder_ingest_ms": round((event["encode_qpc"] - event["receive_qpc"]) * 1000 / frequency, 3),
        "submit_to_host_pcm_bounds_ms": [round((event[key] - before) * 1000 / frequency, 3)
                                          for key in ("receive_min_qpc", "receive_max_qpc")],
        "submit_to_encoder_ingest_bounds_ms": [round((event[key] - before) * 1000 / frequency, 3)
                                                 for key in ("encode_min_qpc", "encode_max_qpc")],
        "marker_phase_span_ms": round((event["sample_max"] - event["sample_min"]) * 1000 / SAMPLE_RATE, 4),
        "submission_call_ms": round((after - before) * 1000 / frequency, 3),
        "submit_before_qpc": before, "submit_after_qpc": after,
    }


def run_trial(dll, clock, endpoint, log_path, number):
    render = None
    result = {"trial": number, "measured": False}
    try:
        render = audio.WaveStream(dll, endpoint["id"], SAMPLE_RATE, 2, False)
        # The 21ms marker starts at frame zero, without a warm-up preamble.
        # Tone fade and trailing silence are only
        # for comfortable listening; they do not move the measured marker.
        payload = marker_pcm() + audio.tone(SAMPLE_RATE, SAMPLE_RATE // 2, 2, 660, AMPLITUDE, fade=True)
        payload += bytes(SAMPLE_RATE // 10 * 4)
        render.prepare(payload)
        before = clock.now()
        render.start()
        after = clock.now()
        deadline = time.monotonic() + 5
        observed = None
        while time.monotonic() < deadline:
            observed = correlate(recent_events(log_path), before, after, clock.frequency, clock.now())
            if observed is not None and render.done:
                break
            time.sleep(.05)
        result["render_buffer_completed"] = render.done
        if observed is not None:
            result.update(observed)
            result["measured"] = bool(render.done)
        else:
            result["reason"] = "No unique matching host marker. Check host version/connection, pause other audio, and keep current output audible."
        if not render.done:
            result["reason"] = "Windows render buffer did not complete before the five-second timeout."
    finally:
        if render is not None:
            render.close()
    return result


def run_probe(args):
    log_path = Path(args.log)
    if not log_path.is_file():
        raise RuntimeError(f"Host log does not exist: {log_path}. Start and connect NTPods first.")
    dll = audio.winmm()
    endpoint = select_render(audio.devices(dll), args.render_name)
    clock = PerformanceClock()
    trials = []
    dll.timeBeginPeriod(1)
    try:
        for index in range(args.trials):
            if index:
                time.sleep(2)
            trial = run_trial(dll, clock, endpoint, log_path, index + 1)
            trials.append(trial)
            if not trial["measured"]:
                break  # Do not keep playing when telemetry cannot measure it.
    finally:
        dll.timeEndPeriod(1)
    complete = len(trials) == args.trials and all(t["measured"] for t in trials)
    measured = [trial for trial in trials if trial["measured"]]
    summary = {}
    for field in ("submit_to_host_pcm_ms", "submit_to_encoder_ingest_ms", "host_pcm_to_encoder_ingest_ms"):
        values = [trial[field] for trial in measured]
        if values:
            summary[field] = {"min": min(values), "median": round(statistics.median(values), 3), "max": max(values)}
    return {
        "measurement": "Controlled render submission to IF820 host PCM admission and encoder ingestion",
        "utc": datetime.now(timezone.utc).isoformat(), "completed": complete,
        "device": endpoint, "qpc_hz": clock.frequency,
        "render": {"sample_rate": SAMPLE_RATE, "channels": 2, "marker_frames": MARKER_FRAMES,
                   "symbol_frames": SYMBOL_FRAMES, "matched_symbols": MATCHED_SYMBOLS,
                   "marker_duration_ms": round(MARKER_FRAMES * 1000 / SAMPLE_RATE, 4),
                   "leading_preamble_frames": 0, "peak_dbfs": -36.1},
        "trials": trials, "summary": summary,
        "acoustic_latency_measured": False, "end_to_end_latency_ms": None,
        "microphone_opened": False, "audio_recorded": False,
        "interpretation": "Timing starts immediately before waveOutWrite, with no warm-up preamble. The detector matches the trailing 57 symbols and infers the first PCM marker sample from the known 96-frame leading run, which may be obscured by startup gain. PCM and encoder times estimate admission and ingestion of that inferred sample. Reported bounds cover symbol-phase matching, including encoder-slot crossings; they are not calibrated acoustic error bounds. Bluetooth delivery, codec output delay and AirPods playback are excluded. This is not click-to-sound timing.",
    }


def self_test():
    # Independent LFSR construction checks the shared C/Python marker constant.
    state, pattern = 63, 0
    for _ in range(63):
        pattern = pattern * 2 + (state & 1)
        state = (state >> 1) | (((state ^ (state >> 1)) & 1) << 5)
    assert state == 63 and pattern == MARKER_BITS and len(marker_pcm()) == MARKER_FRAMES * 4
    good = "2026-11-28T12:00:00Z LATENCY marker id=1 sample=64 receive_qpc=1100 encode_qpc=1250 qpc_hz=1000 marker_frames=1008 symbol_frames=16 matched_symbols=57 sample_min=48 sample_max=80 receive_min_qpc=1095 receive_max_qpc=1105 encode_min_qpc=1240 encode_max_qpc=1260\n"
    events = parse_events(good)
    result = correlate(events, 1000, 1001, 1000, 1400)
    assert result["submit_to_host_pcm_ms"] == 100 and result["submit_to_encoder_ingest_ms"] == 250
    assert result["submit_to_host_pcm_bounds_ms"] == [95, 105]
    assert result["submit_to_encoder_ingest_bounds_ms"] == [240, 260]
    assert correlate(events, 1200, 1201, 1000, 1400) is None
    assert correlate(events, 1000, 1001, 10000, 1400) is None
    assert correlate(events + events, 1000, 1001, 1000, 1400) is None
    assert not parse_events(good.replace("qpc_hz=1000", "qpc_hz=0"))
    assert not parse_events(good.replace("encode_qpc=1250", "encode_qpc=1000"))
    assert not parse_events(good.replace("marker_frames=1008", "marker_frames=63"))
    assert not parse_events(good.replace("sample_min=48", "sample_min=90"))
    assert not parse_events(good.replace("receive_min_qpc=1095", "receive_min_qpc=1110"))
    with tempfile.TemporaryDirectory(prefix="ntpods-latency-probe-") as temp:
        log = Path(temp) / "if820.log"
        log.write_text(good + good[:-1], encoding="utf-8")
        assert len(recent_events(log)) == 1
        log.rename(Path(str(log) + ".1"))
        log.write_text("unrelated log line\n", encoding="utf-8")
        assert len(recent_events(log)) == 1
        log.write_text("x" * (READ_LIMIT + 10) + "\n" + good, encoding="utf-8")
        assert len(recent_events(log)) == 1
    endpoint = {"id": 7, "name": "Headphones (NTPods IF820 Audio)"}
    assert select_render({"render": [endpoint]}, endpoint["name"]) == endpoint
    for name in (None, "Speakers", endpoint["name"] + " "):
        try:
            select_render({"render": [endpoint]}, name)
        except RuntimeError:
            pass
        else:
            raise AssertionError("Non-exact render name was accepted")
    print(json.dumps({"self_test": "marker, QPC correlation, incomplete/rotated log and endpoint selection", "passed": True}))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--list", action="store_true")
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--run", action="store_true")
    parser.add_argument("--render-name", help="Exact IF820 render endpoint name from --list")
    parser.add_argument("--trials", type=int, default=3)
    parser.add_argument("--log", default=str(Path(os.environ.get("LOCALAPPDATA", ".")) / "NTPods" / "if820.log"))
    parser.add_argument("--output-json", help="Optional NEW metrics file; never replaces an existing file")
    args = parser.parse_args()
    if not 1 <= args.trials <= 5:
        parser.error("--trials must be 1..5")
    if args.run and not args.render_name:
        parser.error("--run requires --render-name from --list")
    if args.output_json and Path(args.output_json).exists():
        parser.error("Output already exists; choose a new filename")
    if args.self_test:
        self_test()
        return 0
    if args.list:
        print(json.dumps({"render": audio.devices(audio.winmm())["render"]}, indent=2))
        return 0
    result = run_probe(args)
    serialized = json.dumps(result, indent=2)
    print(serialized)
    if args.output_json:
        with Path(args.output_json).open("x", encoding="utf-8") as output:
            output.write(serialized + "\n")
    return 0 if result["completed"] else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(json.dumps({"completed": False, "error": str(error)}), file=sys.stderr)
        raise SystemExit(1)

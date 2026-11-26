"""Measure physical AirPods audio through the running NTPods Windows host.

This opens only the explicitly named Windows USB audio endpoints. Leave the
NTPods host running and connected to the AirPods. No serial port is opened,
Bluetooth configuration is untouched, and default Windows devices are unchanged.

  python scripts/Test-AirPodsAudio.py --list
  python scripts/Test-AirPodsAudio.py --run \
    --render-name "Headphones (NTPods IF820 Audio)" \
    --capture-name "Microphone (NTPods IF820 Audio)"

The default test plays a quiet 3-second 660 Hz tone and captures 5 seconds.
Wear the AirPods and speak during capture to assess the microphone. Completion
proves Windows submitted/returned the audio buffers; listening and microphone
measurements are separate evidence. A silent capture does not fail completion.
Recordings are kept in memory unless --capture-wav is explicitly supplied.
"""
from __future__ import annotations

import argparse
from array import array
import ctypes as C
from datetime import datetime, timezone
import importlib.util
import json
import math
from pathlib import Path
import sys
import time
import wave


def load_audio_helpers():
    source = Path(__file__).with_name("Test-UsbAudio.py")
    spec = importlib.util.spec_from_file_location("if820_usb_audio_diagnostic", source)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


audio = load_audio_helpers()
RENDER_RATE = 48000
CAPTURE_RATE = 64000
TONE_AMPLITUDE = 1024  # -30.1 dBFS peak before the user's Windows volume.


def select_endpoints(available, render_name, capture_name):
    selected = {}
    for direction, exact_name in (("render", render_name), ("capture", capture_name)):
        if not exact_name or audio.DEVICE_TOKEN not in exact_name.casefold():
            raise RuntimeError(f"An explicit NTPods IF820 {direction} name is required.")
        matching = [device for device in available[direction] if device["name"] == exact_name]
        if len(matching) != 1:
            raise RuntimeError(f"Expected one exact {direction} endpoint named {exact_name!r}; "
                               f"found {len(matching)}. Run --list to check the current names.")
        selected[direction] = matching[0]
    return selected


def microphone_statistics(payload):
    stats = audio.pcm_statistics(payload, 1, CAPTURE_RATE)
    # Zero crossings do not measure pitch reliably for speech/noise.
    stats["positive_zero_crossings_per_second"] = stats.pop("tone_hz")
    samples = array("h")
    samples.frombytes(payload[:len(payload) // 2 * 2])
    if sys.byteorder != "little":
        samples.byteswap()
    stats["duration_seconds"] = round(len(samples) / CAPTURE_RATE, 4)
    stats["rms_dbfs"] = round(20 * math.log10(stats["rms"] / 32768), 2) if stats["rms"] else None
    stats["clipped_fraction"] = round(sum(abs(x) >= 32760 for x in samples) / max(1, len(samples)), 6)
    block = CAPTURE_RATE // 10
    stats["rms_per_100ms"] = [round(math.sqrt(sum(x * x for x in samples[i:i + block]) /
                                                       len(samples[i:i + block])), 2)
                              for i in range(0, len(samples), block)]
    # This is an observation, not a test pass/fail: quiet rooms or unworn buds
    # can legitimately return silence, while noise also counts as signal.
    stats["signal_observed"] = stats["peak"] > 20 and stats["rms"] > 2
    return stats


def run_test(dll, args):
    selected = select_endpoints(audio.devices(dll), args.render_name, args.capture_name)
    capture_bytes = round(args.capture_seconds * CAPTURE_RATE) * 2
    render_bytes = audio.tone(RENDER_RATE, round(args.render_seconds * RENDER_RATE),
                              2, 660, 0 if args.silent else TONE_AMPLITUDE, fade=True)
    capture = render = None
    cleanup_errors = []
    result = None
    recorded = b""
    dll.timeBeginPeriod(1)
    try:
        render = audio.WaveStream(dll, selected["render"]["id"], RENDER_RATE, 2, False)
        capture = audio.WaveStream(dll, selected["capture"]["id"], CAPTURE_RATE, 1, True)
        render.prepare(render_bytes)
        capture.prepare(capture_bytes)
        capture.start()
        render.start()
        started = time.monotonic()
        deadline = started + max(args.capture_seconds, args.render_seconds) + 5
        while time.monotonic() < deadline:
            if render.done and capture.done:
                break
            time.sleep(.01)
        render_done, capture_done = render.done, capture.done
        elapsed = time.monotonic() - started
        if not capture_done:
            # Return a partial recording for diagnostics after a bounded wait.
            audio.check_mm(dll, dll.waveInStop(capture.handle), "Stop timed-out capture", True)
            audio.check_mm(dll, dll.waveInReset(capture.handle), "Return partial capture", True)
        recorded = capture.captured()
        checks = {"render_buffer_completed": render_done,
                  "capture_buffer_completed": capture_done,
                  "capture_byte_count_complete": len(recorded) == capture_bytes}
        result = {"test": "AirPods audio through running NTPods host",
                  "utc": datetime.now(timezone.utc).isoformat(),
                  "completed": all(checks.values()), "checks": checks,
                  "devices": selected, "elapsed_seconds": round(elapsed, 3),
                  "render": {"sample_rate": RENDER_RATE, "channels": 2, "bits": 16,
                             "seconds": args.render_seconds, "submitted_bytes": len(render_bytes),
                             "tone_hz": 660, "silent": args.silent, "peak_dbfs": None if args.silent else round(20 * math.log10(TONE_AMPLITUDE / 32768), 2)},
                  "capture": {"sample_rate": CAPTURE_RATE, "channels": 1, "bits": 16,
                              "requested_seconds": args.capture_seconds,
                              **microphone_statistics(recorded)},
                  "listening_confirmation_required": True,
                  "interpretation": "Completion checks Windows audio transfers only. Confirm the tone "
                                    "was heard in the AirPods. Microphone energy is reported independently "
                                    "and may be zero if the AirPods are unworn or no sound reaches them.",
                  "recording_saved": False}
    finally:
        for stream in (capture, render):
            if stream:
                try:
                    stream.close()
                except Exception as error:
                    cleanup_errors.append(str(error))
        dll.timeEndPeriod(1)
    if cleanup_errors:
        result["completed"] = False
        result["cleanup_errors"] = cleanup_errors
    if args.capture_wav:
        # Exclusive creation avoids silently replacing an existing recording.
        with Path(args.capture_wav).open("xb") as target:
            with wave.open(target, "wb") as recording:
                recording.setnchannels(1)
                recording.setsampwidth(2)
                recording.setframerate(CAPTURE_RATE)
                recording.writeframes(recorded)
        result["recording_saved"] = True
        result["capture_wav"] = str(Path(args.capture_wav).resolve())
    return result


def self_test():
    available = {"render": [{"id": 8, "name": "Headphones (NTPods IF820 Audio)"}],
                 "capture": [{"id": 0, "name": "Microphone (NTPods IF820 Audio)"}]}
    select_endpoints(available, available["render"][0]["name"], available["capture"][0]["name"])
    for bad in (None, "Speakers", "Headphones (NTPods IF820 Audio) "):
        try:
            select_endpoints(available, bad, available["capture"][0]["name"])
        except RuntimeError:
            pass
        else:
            raise AssertionError("Endpoint selection accepted a non-exact name")
    silent = microphone_statistics(bytes(CAPTURE_RATE * 2))
    assert not silent["signal_observed"] and silent["rms_dbfs"] is None
    signal = microphone_statistics(audio.tone(CAPTURE_RATE, CAPTURE_RATE, 1, 440, 4096))
    assert signal["signal_observed"] and len(signal["rms_per_100ms"]) == 10
    assert 2800 < signal["rms"] < 3000 and signal["clipped_fraction"] == 0
    print(json.dumps({"self_test": "exact endpoint selection and silence/signal metrics", "passed": True}))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--list", action="store_true")
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--run", action="store_true")
    parser.add_argument("--render-name", help="Exact render name from --list (required for --run)")
    parser.add_argument("--capture-name", help="Exact capture name from --list (required for --run)")
    parser.add_argument("--render-seconds", type=float, default=3.0)
    parser.add_argument("--capture-seconds", type=float, default=5.0)
    parser.add_argument("--capture-wav", help="Optional NEW WAV path; no recording is saved by default")
    parser.add_argument("--silent", action="store_true", help="Exercise playback bandwidth using silence")
    parser.add_argument("--output-json", help="Optional NEW metrics file; metrics are always printed")
    args = parser.parse_args()
    if not (1 <= args.render_seconds <= 10 and 1 <= args.capture_seconds <= 15):
        parser.error("Render duration must be 1..10 seconds and capture duration 1..15 seconds.")
    if args.run and (not args.render_name or not args.capture_name):
        parser.error("--run requires --render-name and --capture-name from --list.")
    for output in (args.capture_wav, args.output_json):
        if output and Path(output).exists():
            parser.error(f"Output already exists; choose a new filename: {output}")
    if args.self_test:
        self_test()
        return 0
    dll = audio.winmm()
    if args.list:
        print(json.dumps(audio.devices(dll), indent=2))
        return 0
    result = run_test(dll, args)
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

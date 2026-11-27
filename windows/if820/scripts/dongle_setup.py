"""Packaged IF820 setup. Inspect is read-only; flash requires an explicit target.

The executable is frozen with its Python dependencies. Firmware, vendor tools
and PowerShell identity checks live beside it in a hash-verified app bundle.
"""
from __future__ import annotations

import argparse
import ctypes
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time
import uuid

import dongle_admin as admin

BOARD_ID = "ezurio-450-00185-rp2040-cyw20820"
PINS = {
    "vendor/IF820_INT_ANT_HCI_download_v1.0.0.hex": "54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b",
    "vendor/if820_flasher_cli.exe": "004c0f5fac718911c45989d26054adf8fa0f4aada93d36dac6d6514a8f8a7d92",
}


def emit(event, **fields):
    print(json.dumps({"event": event, **fields}, ensure_ascii=True), flush=True)


def progress(phase, message, completed_bytes=0, total_bytes=0):
    emit("progress", phase=phase, message=message, completed_bytes=completed_bytes,
         total_bytes=total_bytes, can_cancel=False)


def resource_root():
    # _MEIPASS holds Python libraries, never the app's adjacent firmware bundle.
    return Path(sys.executable).resolve().parent if getattr(sys, "frozen", False) \
        else Path(__file__).resolve().parents[1] / "dist" / "setup-bundle"


def validate_target(target):
    if not isinstance(target, dict):
        raise RuntimeError("The selected dongle identity is invalid")
    if target.get("kind", target.get("mode")) not in ("ntpods", "factory", "bootloader"):
        raise RuntimeError("Select a connected IF820 dongle or its verified recovery target")
    if not isinstance(target.get("serial"), str) or not re.fullmatch(r"[0-9A-Fa-f]{16}", target["serial"]):
        raise RuntimeError("The selected dongle has no valid unique serial")
    locations = target.get("location_paths")
    if not isinstance(locations, list) or not locations or any(not isinstance(p, str) or not p for p in locations):
        raise RuntimeError("The selected dongle has no verified physical USB location")
    if not isinstance(target.get("instance_id"), str) or not target["instance_id"]:
        raise RuntimeError("The selected dongle has no USB parent identity")
    if target.get("kind", target.get("mode")) == "bootloader":
        if not target.get("trusted") or not isinstance(target.get("bootloader_serial"), str) \
                or not re.fullmatch(r"[0-9A-Fa-f]{1,64}", target["bootloader_serial"]):
            raise RuntimeError("This RP2040 bootloader has not been verified as the selected IF820")
    return {**target, "kind": target.get("kind", target.get("mode"))}


def same_target(selected, current):
    return (selected.get("kind") == current.get("kind")
            and selected["serial"].casefold() == current.get("serial", "").casefold()
            and selected["instance_id"].casefold() == current.get("instance_id", "").casefold()
            and bool({p.casefold() for p in selected["location_paths"]}
                     & {p.casefold() for p in current.get("location_paths", [])}))


class FlashOwnership:
    """Presence-based daemon/standalone exclusion, also released after a crash."""
    def __enter__(self):
        self.handles = []
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        self.kernel.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]
        self.kernel.CreateMutexW.restype = ctypes.c_void_p
        self.kernel.CloseHandle.argtypes = [ctypes.c_void_p]
        try:
            for name, exclusive in ((r"Local\NTPodsIF820.Flashing", True),
                                    (r"Local\NTPodsIF820.Integrated", False)):
                ctypes.set_last_error(0)
                handle = self.kernel.CreateMutexW(None, False, name)
                error = ctypes.get_last_error()
                if not handle:
                    raise ctypes.WinError(error)
                self.handles.append(handle)
                if exclusive and error == 183:
                    raise RuntimeError("Another dongle firmware update is already running")
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def __exit__(self, *_):
        for handle in reversed(self.handles):
            self.kernel.CloseHandle(handle)
        self.handles = []


class Resources:
    def __init__(self, root):
        self.root = Path(root).resolve()

    def factory_assets(self):
        for relative, digest in PINS.items():
            path = self.root / relative
            if not path.is_file() or admin.sha256(path) != digest:
                raise RuntimeError(f"Missing or changed setup asset: {relative}")
        manifest = json.loads((self.root / "firmware.json").read_text(encoding="utf-8-sig"))
        backup = manifest.get("backup", {})
        relative = "factory/IF820-RAM-Backup.uf2"
        image = self.root / relative
        if (not isinstance(backup, dict) or backup.get("file") != relative
                or not isinstance(backup.get("sha256"), str)
                or not re.fullmatch(r"[0-9a-fA-F]{64}", backup["sha256"])
                or not image.is_file() or image.stat().st_size != backup.get("bytes")
                or admin.sha256(image) != backup["sha256"].lower()):
            raise RuntimeError("The packaged RAM backup reader does not match its immutable manifest")
        admin.validate_uf2(image, ram_only=True)
        for name, relative in (("hci", "vendor/IF820_INT_ANT_HCI_download_v1.0.0.hex"),
                               ("flasher", "vendor/if820_flasher_cli.exe")):
            record = manifest.get("vendor", {}).get(name, {})
            if record.get("file") != relative or record.get("sha256", "").lower() != PINS[relative]:
                raise RuntimeError(f"The vendor {name} manifest does not match the verified release")
        return backup["sha256"].lower()

    def bridge(self, expected=None):
        path = self.root / "bridge.uf2"
        admin.validate_uf2(path)
        manifest = json.loads((self.root / "firmware.json").read_text(encoding="utf-8-sig"))
        record = manifest.get("firmware", manifest.get("bridge", manifest))
        if manifest.get("board") != BOARD_ID:
            raise RuntimeError("The firmware bundle is not for an Ezurio 450-00185 dongle")
        if not isinstance(record, dict) or record.get("file") != "bridge.uf2":
            raise RuntimeError("The packaged firmware manifest must name bridge.uf2")
        digest = admin.sha256(path)
        if not isinstance(record.get("sha256"), str) or digest != record["sha256"].lower():
            raise RuntimeError("Packaged firmware hash does not match its manifest")
        if expected is not None and (not re.fullmatch(r"[0-9a-fA-F]{64}", expected) or digest != expected.lower()):
            raise RuntimeError("The selected firmware changed after inspection")
        if record.get("bytes") != path.stat().st_size:
            raise RuntimeError("Packaged firmware size does not match its manifest")
        return {"version": record.get("version", manifest.get("version", "unknown")),
                "sha256": digest, "bytes": path.stat().st_size,
                "board": BOARD_ID}


class Operations:
    def __init__(self, resources, backup_root):
        self.resources = resources
        self.backup_root = Path(backup_root)
        self.backup_path = None

    def powershell(self, action, target=None, expected=None):
        script = self.resources.root / "scripts/Update-IF820Firmware.ps1"
        command = ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                   "-File", str(script), "-Action", action, "-BundleRoot", str(self.resources.root)]
        with tempfile.TemporaryDirectory(prefix="ntpods-setup-request-") as temporary:
            if target is not None:
                request = Path(temporary) / "target.json"
                request.write_text(json.dumps(target), encoding="utf-8")
                command += ["-TargetJson", str(request)]
            if expected:
                command += ["-ExpectedSha256", expected]
            events = []
            with admin.external_dll_search():
                process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                           text=True, encoding="utf-8", errors="replace",
                                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            assert process.stdout is not None
            tail = []
            for line in process.stdout:
                line = line.strip()
                if not line:
                    continue
                tail.append(line[:1024])
                tail = tail[-12:]
                try:
                    event = json.loads(line)
                except ValueError:
                    if action != "Inspect":
                        progress(action.lower(), line[:1024])
                    continue
                if not isinstance(event, dict):
                    continue
                events.append(event)
                if event.get("event") == "progress":
                    progress(event.get("phase", event.get("stage", action.lower())), event.get("message", ""),
                             event.get("completed_bytes", 0), event.get("total_bytes", 0))
            if process.wait() != 0:
                errors = [e.get("message", "") for e in events if e.get("event") == "error"]
                raise RuntimeError("; ".join(errors) or "\n".join(tail) or f"{action} failed")
            return events

    def inspect_targets(self):
        events = self.powershell("Inspect")
        return next((e for e in reversed(events) if e.get("event") == "inspection"),
                    {"targets": [], "message": "No IF820 dongles detected"})

    def revalidate(self, target):
        matches = [t for t in self.inspect_targets().get("targets", []) if same_target(target, t)]
        if len(matches) != 1 or not matches[0].get("trusted", False):
            raise RuntimeError("The selected dongle changed or its physical identity cannot be verified. Inspect again.")
        return matches[0]

    def inspect_stock(self, target):
        self.revalidate(target)
        info = admin.inspect(target["serial"])
        if info["other_ezurio_probes"]:
            raise RuntimeError("Disconnect other Ezurio probes before preparing this dongle")
        return info

    def bootloader(self, target, expected_serial=None):
        request = {**target}
        if expected_serial:
            request["bootloader_serial"] = expected_serial
        events = self.powershell("InspectBootloader", request)
        result = next((e.get("target") for e in reversed(events) if e.get("event") == "bootloader"), None)
        if not isinstance(result, dict) or not result.get("bootloader_serial", result.get("serial")):
            raise RuntimeError("Could not correlate the selected dongle with its RP2040 bootloader")
        return result.get("bootloader_serial", result.get("serial"))

    def backup(self, target, original):
        from read_ram_backup import create_backup
        stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        directory = self.backup_root / f"{target['serial']}-{stamp}-{uuid.uuid4().hex[:8]}"
        directory.mkdir(parents=True, exist_ok=False)
        self.backup_path = str(directory)
        metadata = directory / "stock-probe-settings.json"
        metadata.write_text(json.dumps(original, indent=2) + "\n", encoding="utf-8")
        progress("backup", "Saving a verified backup of this dongle's factory firmware")
        _, boot = admin.enter_bootsel(target["serial"])
        boot_serial = self.bootloader(target, boot["serial"])
        image = self.resources.root / "factory/IF820-RAM-Backup.uf2"
        backup_hash = self.resources.factory_assets()
        command = ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File",
                   str(self.resources.root / "scripts/Copy-RecoveryImage.ps1"), "-Image", str(image),
                   "-BootloaderSerial", boot_serial, "-ExpectedSha256", backup_hash, "-RamOnly"]
        admin.run(command)
        from serial.tools import list_ports
        deadline = time.monotonic() + 20
        while not any(p.vid == 0xCAFE and p.pid == 0x4020 for p in list_ports.comports()):
            if time.monotonic() >= deadline:
                raise RuntimeError("The temporary backup reader did not start; reconnect the dongle to return to factory firmware")
            time.sleep(.25)

        def report(pass_number, completed, size):
            if completed == size or completed % (128 * 1024) == 0:
                progress("backup", f"Verifying factory backup (read {pass_number} of 2)",
                         (pass_number - 1) * size + completed, size * 2)
        result = create_backup(target["serial"], boot_serial, metadata, reboot=True, progress=report)
        admin.load_manifest(Path(result["manifest"]), target["serial"])
        return result

    def verify_stock(self, target, original):
        deadline = time.monotonic() + 25
        while True:
            try:
                after = self.inspect_stock(target)
                if after["settings_sha256"] != original["settings_sha256"]:
                    raise RuntimeError("Factory probe settings do not match the verified backup")
                return after
            except RuntimeError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(.5)

    def program_radio(self, target, original):
        progress("radio", "Installing the Bluetooth controller firmware; keep the dongle connected")
        self.resources.factory_assets()
        self.inspect_stock(target)
        firmware = self.resources.root / "vendor/IF820_INT_ANT_HCI_download_v1.0.0.hex"
        flasher = self.resources.root / "vendor/if820_flasher_cli.exe"
        # The vendor's automatic probe control is necessary for reset/CTS. The
        # earlier single-probe check deliberately avoids its interactive choice.
        output = admin.run([str(flasher), "-ce", "-f", str(firmware)])
        (Path(self.backup_path) / "radio-flash.log").write_text(output, encoding="utf-8")
        if "Finished programming" not in output:
            raise RuntimeError("The vendor tool did not confirm radio programming; the bridge was not replaced")
        after = admin.reboot_stock_probe(target["serial"])
        if after["settings_sha256"] != original["settings_sha256"]:
            raise RuntimeError("Factory probe settings changed during radio programming")

    def verify_radio(self, target, original):
        import serial
        progress("radio-check", "Checking Bluetooth firmware startup and controller identity")
        after = self.verify_stock(target, original)
        # The stock probe supplies UART flow control itself. These three short
        # HCI commands reproduce the validated normal-boot diagnostic sequence.
        with serial.Serial(after["hci_port"], 3000000, timeout=.1, write_timeout=3, rtscts=False) as port:
            time.sleep(.25)
            port.reset_input_buffer()
            for opcode, minimum in ((0x0C03, 1), (0x1001, 9), (0x1009, 7)):
                response = hci_command(port, opcode)
                if len(response) < minimum or response[0] != 0:
                    raise RuntimeError(f"Bluetooth firmware check failed for HCI command 0x{opcode:04x}")
                if opcode == 0x1009 and response[1:7] in (bytes(6), b"\xff" * 6):
                    raise RuntimeError("Bluetooth controller has no valid address")

    def prepare_bridge(self, target):
        progress("bootloader", "Preparing the USB audio bridge update")
        self.revalidate(target)
        _, boot = admin.enter_bootsel(target["serial"])
        boot_serial = self.bootloader(target, boot["serial"])
        return {**target, "kind": "prepared", "bootloader_serial": boot_serial}

    def flash_bridge(self, target, expected):
        events = self.powershell("Flash", target, expected)
        if not any(e.get("event") == "complete" for e in events):
            raise RuntimeError("USB bridge update did not confirm the returning dongle identity")


def hci_command(port, opcode):
    port.write(struct.pack("<BHB", 1, opcode, 0))
    port.flush()
    deadline = time.monotonic() + 5
    def exact(size):
        data = bytearray()
        while len(data) < size and time.monotonic() < deadline:
            data.extend(port.read(size - len(data)))
        return data
    while time.monotonic() < deadline:
        if port.read(1) != b"\x04":
            continue
        header = exact(2)
        if len(header) != 2:
            continue
        payload = exact(header[1])
        if header[0] == 0x0E and len(payload) >= 4 and int.from_bytes(payload[1:3], "little") == opcode:
            return bytes(payload[3:])
    raise RuntimeError(f"Bluetooth firmware did not answer HCI command 0x{opcode:04x}; the bridge was not replaced")


def prepare_factory(operations, target, expected):
    """Order is intentional: never replace the programming probe before radio verification."""
    original = operations.inspect_stock(target)
    operations.backup(target, original)
    operations.verify_stock(target, original)
    operations.program_radio(target, original)
    operations.verify_radio(target, original)
    prepared = operations.prepare_bridge(target)
    operations.flash_bridge(prepared, expected)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("inspect", "flash", "self-test"))
    parser.add_argument("--target-json", type=Path)
    parser.add_argument("--sha256")
    parser.add_argument("--resources", type=Path, default=resource_root())
    parser.add_argument("--backup-root", type=Path)
    args = parser.parse_args(argv)
    if args.action == "self-test":
        from pyocd.probe.pydapaccess import DAPAccessCMSISDAP
        import serial
        import intelhex
        import usb.core
        import libusb_package
        if not libusb_package.get_libusb1_backend():
            raise RuntimeError("Bundled USB backend is missing")
        emit("result", success=True, message="Packaged setup dependencies load successfully; no hardware was accessed")
        return 0
    resources = Resources(args.resources)
    local = os.environ.get("LOCALAPPDATA")
    if not local and args.backup_root is None:
        raise RuntimeError("LOCALAPPDATA is unavailable")
    operations = Operations(resources, args.backup_root or Path(local) / "NTPods" / "DongleBackups")
    if args.action == "inspect":
        firmware = resources.bridge()
        inspection = operations.inspect_targets()
        targets = []
        for target in inspection.get("targets", []):
            kind = target.get("kind")
            if kind not in ("ntpods", "factory", "bootloader"):
                continue
            reason = target.get("reason", target.get("message", ""))
            can_flash = bool(target.get("trusted", False))
            if kind == "factory":
                try:
                    resources.factory_assets()
                except Exception as error:
                    reason, can_flash = str(error), False
            label = {"factory": "Factory IF820", "ntpods": "NTPods IF820", "bootloader": "IF820 recovery"}[kind]
            targets.append({**target, "mode": kind, "can_flash": can_flash, "reason": reason,
                            "label": target.get("label", f"{label} · {target.get('serial', '')}")})
        emit("inspection", firmware=firmware, targets=targets, message=inspection.get("message", ""))
        return 0
    if args.target_json is None or args.sha256 is None:
        parser.error("flash requires --target-json and --sha256 from inspection")
    if args.target_json.stat().st_size > 65536:
        raise RuntimeError("Selected target request is too large")
    target = validate_target(json.loads(args.target_json.read_text(encoding="utf-8-sig")))
    resources.bridge(args.sha256)
    if target["kind"] == "factory":
        resources.factory_assets()
    with FlashOwnership():
        try:
            progress("preflight", "Verifying the selected dongle and packaged firmware")
            operations.revalidate(target)
            if target["kind"] == "factory":
                prepare_factory(operations, target, args.sha256)
            else:
                operations.flash_bridge(target, args.sha256)
            emit("result", success=True, message="Dongle firmware updated and USB identity verified",
                 backup_path=operations.backup_path)
            return 0
        except Exception as error:
            emit("result", success=False, message=str(error), backup_path=operations.backup_path)
            return 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:
        emit("result", success=False, message=str(error))
        sys.exit(1)

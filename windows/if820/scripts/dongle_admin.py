"""Ezurio 450-00185 setup and recovery using inbox USB drivers.

Only the explicitly selected operation changes the dongle. The default operation
is read-only. CMSIS-DAP vendor commands 25/26 follow Ezurio's dvk_probe.py.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import ctypes
import datetime as dt
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
EZURIO = ROOT / "tools" / "ezurio"
RAM_BACKUP_SHA256 = "0599de321406448bec4368977220332e81e96ac6bdd2fc9d22d0ee4f1ed42476"
KNOWN_FILES = {
    "hci": ("hci-v1.0.0/IF820_INT_ANT_HCI_download_v1.0.0.hex", "54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b"),
    "radio-stock": ("stock-ezserial-v1.4.18.18-int-ant-int-lpo.hex", "37336148851bcb0dfbeaa03a73645e10bee6078bed32788cab5258991e7ebb66"),
    "probe-stock": ("probe-v2.0.0/picoprobe.uf2", "2319e3eb845f91d8f3e39266b7b454934a34f668cbb5ef167fd4786b886aa023"),
    "flasher": ("flasher-v2.1.0/if820_flasher_cli.exe", "004c0f5fac718911c45989d26054adf8fa0f4aada93d36dac6d6514a8f8a7d92"),
}


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def official_file(key: str) -> Path:
    name, expected = KNOWN_FILES[key]
    path = EZURIO / name
    if not path.is_file() or sha256(path) != expected:
        raise RuntimeError(f"Missing or changed official {key} file: {path}")
    return path


def picotool() -> Path:
    path = ROOT / "tools" / "picotool" / "picotool.exe"
    if not path.is_file():
        raise RuntimeError(f"Missing picotool: {path}")
    return path


def inspect(serial: str, read_settings: bool = True) -> dict:
    from pyocd.probe.pydapaccess import DAPAccessCMSISDAP as DAP
    from serial.tools import list_ports
    probes = [p for p in DAP.get_connected_devices()
              if p.vendor_name in ("Ezurio", "Laird Connectivity")
              and "DVK Probe" in p.product_name]
    matches = [p for p in probes if p.get_unique_id().upper() == serial.upper()]
    if len(matches) != 1:
        raise RuntimeError(f"Expected one Ezurio probe with serial {serial}; found {len(matches)}")
    probe = matches[0]
    ports = sorted((p for p in list_ports.comports()
                    if (p.serial_number or "").upper() == serial.upper()
                    and p.vid == 0x3016 and p.pid == 0x0008),
                   key=lambda p: (p.location or "", p.device))
    if len(ports) != 2:
        raise RuntimeError("Expected the stock IF820 HCI and PUART interfaces (3016:0008)")
    info = {"serial": serial, "vid": "3016", "pid": "0008",
            "hci_port": ports[0].device, "puart_port": ports[1].device,
            "other_ezurio_probes": len(probes) - 1}
    if read_settings:
        probe.open()
        try:
            info["probe_firmware"] = probe.firmware_version
            settings = bytes(probe.vendor(25))
            if len(settings) != 256:
                raise RuntimeError(f"Unexpected settings size: {len(settings)}")
            info["settings_hex"] = settings.hex()
            info["settings_sha256"] = hashlib.sha256(settings).hexdigest()
        finally:
            probe.close()
    return info


def bootloaders() -> list[dict]:
    import usb.core
    import usb.util
    import libusb_package
    from usb.backend import libusb1
    backend = libusb1.get_backend(find_library=libusb_package.find_library)
    devices = []
    try:
        for dev in usb.core.find(find_all=True, backend=backend, idVendor=0x2E8A, idProduct=0x0003):
            serial = usb.util.get_string(dev, dev.iSerialNumber)
            if not serial:
                raise RuntimeError("RP2040 BOOTSEL device has no readable serial number")
            devices.append({"serial": serial, "bus": dev.bus, "address": dev.address})
    except (ValueError, usb.core.USBError):
        if sys.platform != "win32":
            raise
        # RP2040's ROM does not advertise automatic WinUSB binding on Windows.
        # Its mass-storage interface still works. Read its current PnP parent
        # identity without opening the inaccessible vendor interface.
        script = r"""$ErrorActionPreference='Stop'; [Console]::OutputEncoding=[Text.UTF8Encoding]::new();
        $items=@(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match '^USB\\VID_2E8A&PID_0003\\[^\\]+$' } | ForEach-Object {
            [pscustomobject]@{serial=($_.InstanceId -split '\\')[-1];bus=$null;address=$null;transport='windows-pnp'}
        }); ConvertTo-Json -InputObject $items -Compress"""
        result = subprocess.run(["powershell.exe", "-NoProfile", "-Command", script],
                                capture_output=True, encoding="utf-8")
        if result.returncode:
            raise RuntimeError("Cannot inspect RP2040 BOOTSEL identity: " + result.stderr.strip())
        devices = json.loads(result.stdout)
    return devices


def one_bootloader(expected_serial: str | None = None) -> dict:
    devices = bootloaders()
    if len(devices) != 1:
        raise RuntimeError(f"Expected exactly one RP2040 BOOTSEL device, found {len(devices)}")
    boot = devices[0]
    if expected_serial and boot["serial"] != expected_serial:
        raise RuntimeError(f"Wrong BOOTSEL device: expected {expected_serial}, found {boot['serial']}")
    return boot


def enter_bootsel(serial: str) -> tuple[dict, dict]:
    from pyocd.probe.pydapaccess import DAPAccessCMSISDAP as DAP
    if bootloaders():
        raise RuntimeError("An RP2040 is already in BOOTSEL mode; refusing an ambiguous transition")
    before = inspect(serial)
    probe = DAP(serial)
    probe.open()
    try:
        result = probe.vendor(26, [1])
        if not result or result[0] != 0:
            raise RuntimeError(f"Ezurio BOOTSEL request failed: {result}")
    finally:
        probe.close()
    for _ in range(40):
        time.sleep(0.25)
        devices = bootloaders()
        if devices:
            return before, one_bootloader()
    raise RuntimeError("BOOTSEL did not enumerate within ten seconds")


def reboot_stock_probe(serial: str) -> dict:
    """Reset UART pin state as well as the radio after its download session.

    Resetting only the radio while stock UART0 remains enabled can select
    Infineon's recovery mode. The stock probe's full reboot releases all UART
    pins and holds the module reset before normal application startup.
    """
    from pyocd.probe.pydapaccess import DAPAccessCMSISDAP as DAP
    before = inspect(serial)
    probe = DAP(serial)
    probe.open()
    try:
        result = probe.vendor(26, [0])
        if not result or result[0] != 0:
            raise RuntimeError(f"Ezurio normal reboot failed: {result}")
    finally:
        probe.close()
    # Stock USB initialization holds module reset for 50 ms; allow
    # Windows to recreate both CDC interfaces before reopening the probe.
    time.sleep(5)
    deadline = time.monotonic() + 15
    while True:
        try:
            after = inspect(serial)
            if after["settings_sha256"] != before["settings_sha256"]:
                raise RuntimeError("Probe settings changed during normal reboot")
            return after
        except RuntimeError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(.5)


@contextmanager
def external_dll_search():
    """Do not expose a frozen helper's Python DLL directory to vendor programs."""
    if sys.platform != "win32" or not getattr(sys, "frozen", False):
        yield
        return
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetDllDirectoryW.argtypes = [ctypes.c_uint32, ctypes.c_wchar_p]
    kernel.GetDllDirectoryW.restype = ctypes.c_uint32
    kernel.SetDllDirectoryW.argtypes = [ctypes.c_wchar_p]
    kernel.SetDllDirectoryW.restype = ctypes.c_int
    length = kernel.GetDllDirectoryW(0, None)
    original = ctypes.create_unicode_buffer(length + 1)
    kernel.GetDllDirectoryW(len(original), original)
    if not kernel.SetDllDirectoryW(None):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        kernel.SetDllDirectoryW(original.value if length else None)


def run(command: list[str]) -> str:
    with external_dll_search():
        result = subprocess.run([str(x) for x in command], capture_output=True, text=True,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    output = result.stdout + result.stderr
    if output:
        print(output, file=sys.stderr, end="" if output.endswith("\n") else "\n")
    if result.returncode:
        raise RuntimeError(f"Command failed ({result.returncode}): {command[0]}")
    return output


def validate_uf2(path: Path, ram_only: bool = False) -> None:
    data = path.read_bytes()
    if not data or len(data) % 512:
        raise RuntimeError("Not a complete UF2 image")
    count = len(data) // 512
    addresses = set()
    for index in range(count):
        block = data[index * 512:(index + 1) * 512]
        m0, m1, flags, addr, size, number, total, family = struct.unpack_from("<8I", block)
        end = struct.unpack_from("<I", block, 508)[0]
        if (m0, m1, end) != (0x0A324655, 0x9E5D5157, 0x0AB16F30):
            raise RuntimeError("Invalid UF2 magic")
        if flags != 0x2000 or family != 0xE48BFF56:
            raise RuntimeError("UF2 is not an ordinary RP2040 flash image")
        if size != 256 or number != index or total != count:
            raise RuntimeError("Invalid UF2 block size or ordering")
        lower, upper = (0x20000000, 0x20041F00) if ram_only else (0x10000000, 0x101FFF00)
        if addr % 256 or not lower <= addr <= upper or addr in addresses:
            raise RuntimeError("Invalid or duplicate UF2 target address")
        addresses.add(addr)


def copy_recovery_image(image: Path, boot_serial: str, ram_only: bool = False) -> None:
    validate_uf2(image, ram_only=ram_only)
    command = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
               ROOT / "scripts" / "Copy-RecoveryImage.ps1", "-Image", image,
               "-BootloaderSerial", boot_serial, "-ExpectedSha256", sha256(image)]
    if ram_only:
        command.append("-RamOnly")
    run(command)


def backup(serial: str, dry_run: bool) -> dict:
    original = inspect(serial)
    ram_image = ROOT / "dist" / "IF820-RAM-Backup.uf2"
    if sys.platform == "win32":
        if not ram_image.is_file() or sha256(ram_image) != RAM_BACKUP_SHA256:
            raise RuntimeError("Missing or changed RAM-only backup firmware")
        validate_uf2(ram_image, ram_only=True)
    if dry_run:
        return {"action": "backup", "device": original, "changes": "Temporarily enter BOOTSEL, run RAM-only backup over CDC on Windows, read and verify full RP2040 flash, reboot stock firmware"}
    timestamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    directory = ROOT / "backups" / f"{serial}-{timestamp}"
    directory.mkdir(parents=True, exist_ok=False)
    (directory / "stock-probe-settings.json").write_text(json.dumps(original, indent=2) + "\n")
    original, boot = enter_bootsel(serial)
    if sys.platform == "win32":
        copy_recovery_image(ram_image, boot["serial"], ram_only=True)
        from serial.tools import list_ports
        for _ in range(60):
            if any(p.vid == 0xCAFE and p.pid == 0x4020 for p in list_ports.comports()):
                break
            time.sleep(0.25)
        else:
            raise RuntimeError("RAM-only backup firmware did not enumerate")
        run([sys.executable, ROOT / "scripts" / "read_ram_backup.py", "--serial", serial,
             "--bootloader-serial", boot["serial"], "--metadata",
             directory / "stock-probe-settings.json", "--reboot"])
        manifest, _ = load_manifest(directory / "backup-manifest.json", serial)
        return {"manifest": str(directory / "backup-manifest.json"), "sha256": manifest["sha256"]}
    tool = picotool()
    image = directory / "rp2040-stock-full.uf2"
    run([tool, "save", "-a", "-v", image, "--ser", boot["serial"]])
    validate_uf2(image)
    manifest = {"version": 1, "created_utc": timestamp, "device": original,
                "bootloader_serial": boot["serial"], "image": image.name,
                "sha256": sha256(image), "bytes": image.stat().st_size}
    (directory / "backup-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    run([tool, "reboot", "--ser", boot["serial"]])
    return {"manifest": str(directory / "backup-manifest.json"), "sha256": manifest["sha256"]}


def load_manifest(path: Path, serial: str) -> tuple[dict, Path]:
    manifest = json.loads(path.read_text())
    if manifest.get("version") != 1 or manifest.get("device", {}).get("serial") != serial:
        raise RuntimeError("Backup manifest does not belong to the selected dongle")
    name = manifest.get("image", "")
    if Path(name).name != name or not name:
        raise RuntimeError("Invalid image path in backup manifest")
    image = path.parent / name
    if sha256(image) != manifest.get("sha256"):
        raise RuntimeError("Backup image hash mismatch")
    validate_uf2(image)
    return manifest, image


def flash_radio(serial: str, stock: bool, dry_run: bool) -> dict:
    info = inspect(serial)
    if info["other_ezurio_probes"]:
        raise RuntimeError("Disconnect other Ezurio probes before using the vendor flasher")
    firmware = official_file("radio-stock" if stock else "hci")
    flasher = official_file("flasher")
    # Deliberately omit -c: the vendor tool then uses CMSIS-DAP for module reset
    # and selects the HCI UART itself. The single-probe check above avoids ambiguity.
    command = [flasher, "-ce", "-f", firmware]
    if dry_run:
        return {"action": "restore-radio" if stock else "flash-hci", "serial": serial,
                "hci_port": info["hci_port"], "firmware": str(firmware), "sha256": sha256(firmware)}
    directory = ROOT / "backups"
    directory.mkdir(exist_ok=True)
    timestamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    (directory / f"{serial}-{timestamp}-before-radio-flash.json").write_text(json.dumps(info, indent=2) + "\n")
    output = run(command)
    if "Finished programming" not in output:
        raise RuntimeError("Vendor tool did not report successful programming; inspect its log")
    (directory / f"{serial}-{timestamp}-radio-flash.log").write_text(output)
    rebooted = reboot_stock_probe(serial)
    return {"flashed": "EZ-Serial internal LPO" if stock else "HCI internal antenna",
            "serial": serial, "normal_boot": True, "hci_port": rebooted["hci_port"]}


def restore_probe(serial: str, manifest_path: Path, dry_run: bool) -> dict:
    manifest, image = load_manifest(manifest_path, serial)
    boot = one_bootloader(manifest["bootloader_serial"])
    if dry_run:
        return {"action": "restore-probe", "image": str(image), "bootloader": boot}
    if sys.platform == "win32":
        copy_recovery_image(image, boot["serial"])
    else:
        tool = picotool()
        run([tool, "load", "-v", image, "--ser", boot["serial"]])
        run([tool, "reboot", "--ser", boot["serial"]])
    return {"restored_probe": serial, "image": str(image)}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["inspect", "bootloaders", "backup", "bootsel", "flash-hci", "restore-radio", "restore-probe", "validate-uf2"], nargs="?", default="inspect")
    parser.add_argument("--serial", help="Explicit factory-probe serial; required for device operations")
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--image", type=Path)
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    if args.action not in ("bootloaders", "validate-uf2") and not args.serial:
        parser.error("this operation requires --serial for the intended factory probe")
    if args.action == "inspect":
        result = inspect(args.serial)
        result.pop("settings_hex", None)
    elif args.action == "bootloaders":
        result = bootloaders()
    elif args.action == "backup":
        result = backup(args.serial, args.dry_run)
    elif args.action == "bootsel":
        if args.dry_run:
            result = {"action": "bootsel", "device": inspect(args.serial)}
        else:
            original, boot = enter_bootsel(args.serial)
            result = {"device_serial": original["serial"], "bootloader": boot}
    elif args.action in ("flash-hci", "restore-radio"):
        result = flash_radio(args.serial, args.action == "restore-radio", args.dry_run)
    elif args.action == "restore-probe":
        if not args.manifest:
            parser.error("restore-probe requires --manifest")
        result = restore_probe(args.serial, args.manifest, args.dry_run)
    else:
        if not args.image:
            parser.error("validate-uf2 requires --image")
        validate_uf2(args.image)
        result = {"valid": str(args.image), "sha256": sha256(args.image)}
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

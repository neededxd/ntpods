"""Read and verify all flash through the RAM-only CDC backup firmware.

This script reads every byte twice and compares SHA256, verifies each chunk's
CRC32, and only then saves a full RP2040 UF2 and recovery manifest. No flash is
written. --reboot requests a watchdog reset back to the unchanged stock program.
"""
import argparse
import datetime as dt
import hashlib
import json
from pathlib import Path
import struct
import sys
import time
import zlib
import serial
from serial.tools import list_ports


def exact(port, length):
    result = bytearray()
    while len(result) < length:
        chunk = port.read(length - len(result))
        if not chunk:
            raise RuntimeError(f"Timed out after {len(result)} of {length} bytes")
        result.extend(chunk)
    return bytes(result)


def read_flash(port, size, pass_number, progress=None):
    image = bytearray()
    for offset in range(0, size, 4096):
        length = min(4096, size - offset)
        port.write(f"READ {offset} {length}\n".encode())
        header = port.readline().decode("ascii").strip().split()
        if len(header) != 4 or header[:3] != ["DATA", str(offset), str(length)]:
            raise RuntimeError(f"Invalid data header: {header}")
        chunk = exact(port, length)
        if exact(port, 1) != b"\n" or zlib.crc32(chunk) != int(header[3], 16):
            raise RuntimeError(f"CRC or frame error at {offset}")
        image.extend(chunk)
        if progress:
            progress(pass_number, offset + length, size)
        if (offset + length) % (256 * 1024) == 0:
            print(f"Pass {pass_number}: {offset + length}/{size} bytes", file=sys.stderr)
    return bytes(image)


def as_uf2(data):
    if len(data) % 256:
        raise RuntimeError("Flash size is not UF2 aligned")
    count = len(data) // 256
    result = bytearray()
    for index in range(count):
        block = bytearray(512)
        struct.pack_into("<8I", block, 0, 0x0A324655, 0x9E5D5157, 0x2000,
                         0x10000000 + 256 * index, 256, index, count, 0xE48BFF56)
        block[32:288] = data[index * 256:(index + 1) * 256]
        struct.pack_into("<I", block, 508, 0x0AB16F30)
        result.extend(block)
    return bytes(result)


def create_backup(serial_number, bootloader_serial, metadata_path, port_name=None,
                  reboot=False, progress=None):
    """Reusable implementation for the frozen setup helper; no child Python needed."""
    metadata = json.loads(metadata_path.read_text())
    if metadata.get("serial") != serial_number:
        raise RuntimeError("Metadata belongs to another device")
    # SDK NO_FLASH builds use an all-EE USB serial. Verify the physical flash
    # unique ID through INFO before any reads instead of trusting that placeholder.
    ports = [p for p in list_ports.comports() if p.vid == 0xCAFE and p.pid == 0x4020]
    if len(ports) != 1 or (port_name and ports[0].device.upper() != port_name.upper()):
        raise RuntimeError("Expected exactly one matching IF820 RAM Backup USB serial interface")
    directory = metadata_path.parent
    manifest_path = directory / "backup-manifest.json"
    image_path = directory / "rp2040-stock-full.uf2"
    binary_path = directory / "rp2040-stock-full.bin"
    if any(p.exists() for p in (manifest_path, image_path, binary_path)):
        raise RuntimeError("Refusing to overwrite an existing backup")
    with serial.Serial(ports[0].device, 115200, timeout=5, write_timeout=5) as port:
        port.dtr = True
        time.sleep(0.15)
        port.reset_input_buffer()
        # End a partial line left by enumeration/probing before beginning our
        # protocol. Ignore that deliberately empty/invalid request's response.
        port.write(b"\n")
        port.readline()
        port.write(b"INFO\n")
        info = port.readline().decode("ascii").strip().split()
        if len(info) != 5 or info[:2] != ["INFO", "1"] or info[2].upper() != serial_number.upper():
            raise RuntimeError(f"Unexpected backup firmware identity: {info}")
        size = int(info[4])
        if size < 1024 * 1024 or size > 16 * 1024 * 1024 or size & (size - 1):
            raise RuntimeError(f"Unexpected JEDEC flash capacity: {size}")
        data = read_flash(port, size, 1, progress)
        check = read_flash(port, size, 2, progress)
        binary_hash = hashlib.sha256(data).hexdigest()
        if hashlib.sha256(check).hexdigest() != binary_hash:
            raise RuntimeError("Full-flash second-read verification failed")
        uf2 = as_uf2(data)
        binary_path.write_bytes(data)
        image_path.write_bytes(uf2)
        manifest = {"version": 1, "created_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
                    "device": metadata, "bootloader_serial": bootloader_serial,
                    "image": image_path.name, "sha256": hashlib.sha256(uf2).hexdigest(),
                    "bytes": len(uf2), "binary_sha256": binary_hash,
                    "jedec": info[3], "flash_bytes": size,
                    "method": "RAM-only firmware, CDC, per-chunk CRC32, two complete reads"}
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        if reboot:
            port.write(b"REBOOT\n")
            response = port.readline().strip()
            if response != b"REBOOT OK":
                raise RuntimeError(f"Unexpected reboot response: {response!r}")
        return {"manifest": str(manifest_path), "flash_bytes": size,
                "jedec": info[3], "binary_sha256": binary_hash}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--port")
    parser.add_argument("--bootloader-serial", required=True)
    parser.add_argument("--metadata", type=Path, required=True,
                        help="stock-probe-settings.json saved before entering BOOTSEL")
    parser.add_argument("--reboot", action="store_true")
    args = parser.parse_args()
    result = create_backup(args.serial, args.bootloader_serial, args.metadata,
                           args.port, args.reboot)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

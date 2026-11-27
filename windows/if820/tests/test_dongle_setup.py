import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import dongle_setup as setup
import read_ram_backup


TARGET = {"kind": "factory", "serial": "0123456789ABCDEF",
          "instance_id": "USB\\VID_3016&PID_0008\\0123456789ABCDEF",
          "location_paths": ["PCIROOT(0)#USBROOT(0)#USB(1)"], "trusted": True}


class FakeOperations:
    def __init__(self, fail=None):
        self.steps = []
        self.fail = fail

    def step(self, name):
        self.steps.append(name)
        if name == self.fail:
            raise RuntimeError(name)

    def inspect_stock(self, target):
        self.step("inspect")
        return {"serial": target["serial"]}

    def backup(self, *args): self.step("backup")
    def verify_stock(self, *args): self.step("verify-backup-return")
    def program_radio(self, *args): self.step("program-radio")
    def verify_radio(self, *args): self.step("verify-radio")
    def prepare_bridge(self, target):
        self.step("enter-bridge-bootloader")
        return {**target, "kind": "prepared", "bootloader_serial": "ROM-SERIAL"}

    def flash_bridge(self, target, expected):
        assert target["kind"] == "prepared"
        assert target["bootloader_serial"] == "ROM-SERIAL"
        self.step("flash-verify-bridge")


def uf2(address):
    block = bytearray(512)
    struct.pack_into("<8I", block, 0, 0x0A324655, 0x9E5D5157, 0x2000,
                     address, 256, 0, 1, 0xE48BFF56)
    struct.pack_into("<I", block, 508, 0x0AB16F30)
    return bytes(block)


class SetupTests(unittest.TestCase):
    def test_factory_programming_is_after_verified_backup_and_bridge_is_last(self):
        operations = FakeOperations()
        setup.prepare_factory(operations, TARGET, "f" * 64)
        self.assertEqual(operations.steps, ["inspect", "backup", "verify-backup-return",
                         "program-radio", "verify-radio", "enter-bridge-bootloader", "flash-verify-bridge"])

    def test_failed_backup_or_radio_never_replaces_programming_probe(self):
        for failure in ("backup", "verify-backup-return", "program-radio", "verify-radio"):
            operations = FakeOperations(failure)
            with self.assertRaisesRegex(RuntimeError, failure):
                setup.prepare_factory(operations, TARGET, "f" * 64)
            self.assertNotIn("enter-bridge-bootloader", operations.steps)
            self.assertNotIn("flash-verify-bridge", operations.steps)

    def test_target_requires_identity_and_same_physical_location(self):
        self.assertEqual(setup.validate_target(TARGET), TARGET)
        self.assertTrue(setup.same_target(TARGET, dict(TARGET)))
        self.assertFalse(setup.same_target(TARGET, {**TARGET, "location_paths": ["USB(2)"]}))
        self.assertFalse(setup.same_target(TARGET, {**TARGET, "serial": "0000000000000001"}))
        for change in ({"location_paths": []}, {"serial": "*"}, {"instance_id": ""}, {"kind": "prepared"}, {"kind": "bootloader"}):
            with self.assertRaises(RuntimeError): setup.validate_target({**TARGET, **change})
        verified = {**TARGET, "kind": "bootloader", "bootloader_serial": "1234567890ABCDEF"}
        self.assertEqual(setup.validate_target(verified), verified)
        with self.assertRaises(RuntimeError): setup.validate_target({**verified, "trusted": False})

    def test_hci_check_reassembles_partial_events_and_ignores_other_commands(self):
        class Port:
            def __init__(self):
                self.data = bytearray(b"\x04\x0e\x04\x01\x03\x0c\x00" + b"\x04\x0e\x0c\x01\x01\x10\x00" + bytes(range(8)))
                self.command = None
            def write(self, command): self.command = command
            def flush(self): pass
            def read(self, count):
                result = self.data[:1]
                del self.data[:1]
                return bytes(result)
        port = Port()
        self.assertEqual(setup.hci_command(port, 0x1001), b"\x00" + bytes(range(8)))
        self.assertEqual(port.command, b"\x01\x01\x10\x00")

    def test_bridge_manifest_binds_selection_to_actual_image(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = uf2(0x10000000)
            digest = hashlib.sha256(image).hexdigest()
            (root / "bridge.uf2").write_bytes(image)
            manifest = {"board": setup.BOARD_ID, "firmware": {"file": "bridge.uf2", "version": "test", "sha256": digest, "bytes": 512}}
            (root / "firmware.json").write_text(json.dumps(manifest))
            self.assertEqual(setup.Resources(root).bridge(digest)["bytes"], 512)
            self.assertEqual(setup.Resources(root).bridge(digest)["board"], setup.BOARD_ID)
            with self.assertRaises(RuntimeError): setup.Resources(root).bridge("0" * 64)
            manifest["firmware"]["file"] = "../bridge.uf2"
            (root / "firmware.json").write_text(json.dumps(manifest))
            with self.assertRaises(RuntimeError): setup.Resources(root).bridge()

    def test_ram_reader_manifest_and_address_space_are_both_enforced(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "factory").mkdir()
            image = root / "factory/IF820-RAM-Backup.uf2"
            image.write_bytes(uf2(0x20000000))
            record = {"file": "factory/IF820-RAM-Backup.uf2", "bytes": 512,
                      "sha256": hashlib.sha256(image.read_bytes()).hexdigest()}
            # Vendor pins are tested independently; isolate the RAM manifest.
            vendor = {"hci": {"file": "vendor/IF820_INT_ANT_HCI_download_v1.0.0.hex"},
                      "flasher": {"file": "vendor/if820_flasher_cli.exe"}}
            (root / "vendor").mkdir()
            for name, value in vendor.items():
                fixture = root / value["file"]
                fixture.write_bytes(name.encode("ascii"))
                value["sha256"] = setup.admin.sha256(fixture)
            pins = {v["file"]: v["sha256"] for v in vendor.values()}
            (root / "firmware.json").write_text(json.dumps({"backup": record, "vendor": vendor}))
            # Use real file hashes: Resources resolves Windows short-path aliases,
            # so comparing its paths lexically with an unresolved TEMP is invalid.
            with patch.dict(setup.PINS, pins, clear=True):
                self.assertEqual(setup.Resources(root).factory_assets(), record["sha256"])
                image.write_bytes(uf2(0x10000000))
                record["sha256"] = setup.admin.sha256(image)
                (root / "firmware.json").write_text(json.dumps({"backup": record, "vendor": vendor}))
                with self.assertRaises(RuntimeError): setup.Resources(root).factory_assets()

    def test_full_backup_uf2_covers_each_flash_page_once(self):
        binary = bytes(range(256)) * 4
        image = read_ram_backup.as_uf2(binary)
        self.assertEqual(len(image), 2048)
        for index in range(4):
            block = image[index * 512:(index + 1) * 512]
            self.assertEqual(struct.unpack_from("<I", block, 12)[0], 0x10000000 + index * 256)
            self.assertEqual(block[32:288], binary[index * 256:(index + 1) * 256])


if __name__ == "__main__": unittest.main()

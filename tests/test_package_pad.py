"""Offline, synthetic ESP images. Tests never open serial ports or use build/output folders."""
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import package_pad as pad


def image(version="1.0.0", suffix=b""):
    # Single segment, ESP-IDF app descriptor followed by a 16-byte aligned checksum block.
    header = bytearray(24)
    header[:4] = bytes.fromhex("e901023f")
    header[12], header[23] = 5, 1
    data = struct.pack("<I12x32s32s176x", 0xABCD5432, version.encode(), b"Motion-Controller") + suffix
    data += bytes(-len(data) % 4)
    body = bytes(header) + struct.pack("<II", 0x3C000020, len(data)) + data
    checksum = 0xEF
    for b in data:
        checksum ^= b
    body += bytes(15 - len(body) % 16) + bytes([checksum])
    return body + hashlib.sha256(body).digest()


def table(entries):
    result = b""
    for name, kind, subtype, addr, size in entries:
        result += struct.pack("<2sBBII16sI", b"\xaa\x50", kind, subtype, addr, size, name.encode(), 0)
    result += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(result).digest()
    return result.ljust(3072, b"\xff")


class PackageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.build, self.out, self.web = (Path(tmp.name) / p for p in ("source", "out", "assets"))
        self.args = dict(write_flash_args=pad.OPTIONS.copy(), flash_settings=pad.SETTINGS.copy(),
                         flash_files={hex(k): v for k, v in pad.SOURCES.items()},
                         extra_esptool_args=pad.ESPTOOL.copy())
        self.installer = (ROOT / pad.SOURCES[0x6C0000]).read_bytes()
        self.bins = {0: image(), 0x8000: table(pad.PARTITIONS),
                     0x10000: image(), 0x6C0000: self.installer}
        for a, b in self.bins.items():
            self.bin(a).parent.mkdir(parents=True, exist_ok=True)
            self.bin(a).write_bytes(b)
        (self.build / "flasher_args.json").write_bytes(pad.encode(self.args))

    def bin(self, a):
        return self.build / pad.SOURCES[a]

    def package(self, region="cn"):
        return pad.package(self.build, region, self.out, self.web)

    def test_roundtrip_regions_and_reproducibility(self):
        for region, version in (("cn", "1.0.0"), ("intl", "1.0.0.intl")):
            self.bin(0x10000).write_bytes(image(version))
            report = self.package(region)
            archive = self.out / report["archive"]
            web = self.web / f"motion-controller-{region}"
            self.assertEqual(report, json.loads((self.build / "package-verification.json").read_bytes()))
            self.assertEqual(report["sha256"], pad.verify(archive, region)["sha256"])
            self.assertEqual(report["sha256"], self.package(region)["sha256"])
            self.assertEqual(report["segments"][-1]["erase_end_exclusive"], 0x7F9000)
            manifest = json.loads((web / "manifest.json").read_bytes())
            self.assertEqual(manifest["version"], version)
            self.assertEqual([f["address"] for f in manifest["files"]], [0, 32768, 65536, 7077888])
            with zipfile.ZipFile(archive) as z:
                targets = json.loads(z.read("flasher_args.json"))["flash_files"]
                self.assertEqual(targets, self.args["flash_files"])
                self.assertEqual(len(targets), 4)
                self.assertNotIn("partition-table.bin", targets.values())
                self.assertEqual(z.read("partition-table.bin"), z.read("partition_table/partition-table.bin"))
                for f in manifest["files"]:
                    data = z.read(targets[hex(f["address"])])
                    self.assertEqual(data, self.bin(f["address"]).read_bytes())
                    self.assertEqual(data, (web / f["name"]).read_bytes())
                    self.assertEqual(f["size"], len(data))
                    self.assertEqual(f["sha256"], hashlib.sha256(data).hexdigest())
                self.assertEqual(len([n for n in z.namelist() if n.endswith(".bin")]), 5)
        self.assertEqual(len(list(self.out.iterdir())), 2)

    def test_duplicate_address_and_duplicate_literal_key(self):
        self.args["flash_files"]["65536"] = "Motion-Controller.bin"
        with self.assertRaisesRegex(ValueError, "Repeated address"):
            pad.check_args(pad.encode(self.args), source=True)
        with self.assertRaisesRegex(ValueError, "Duplicate JSON"):
            pad.parse(b'{"flash_files":{"0x0":"a","0x0":"b"}}')

    def test_address_whitelist_and_path_confinement(self):
        for a in ("0x800000", "-4096", "0x1", "0x356000", "0x6b4000", "0x7fc000"):
            paths = {**self.args["flash_files"], a: "extra.bin"}
            with self.subTest(addr=a), self.assertRaises(ValueError):
                pad.check_args(pad.encode(dict(self.args, flash_files=paths)), source=True)
        for bad in ("../bootloader.bin", "/bootloader.bin", "bootloader/../bootloader.bin"):
            self.args["flash_files"]["0x0"] = bad
            with self.subTest(path=bad), self.assertRaises(ValueError):
                pad.check_args(pad.encode(self.args), source=True)

    def test_reject_symlink_and_missing_segment(self):
        self.bin(0).unlink()
        with self.assertRaises(ValueError):
            self.package()
        self.bin(0).symlink_to(self.bin(0x10000))
        with self.assertRaises(ValueError):
            self.package()

    def test_hardware_and_write_flags(self):
        for key, value in (("flash_settings", dict(pad.SETTINGS, flash_size="16MB")),
                           ("extra_esptool_args", dict(pad.ESPTOOL, chip="esp32")),
                           ("write_flash_args", pad.OPTIONS + ["--erase-all"])):
            with self.subTest(field=key), self.assertRaises(ValueError):
                pad.check_args(pad.encode({**self.args, key: value}), source=True)

    def test_image_integrity_and_application_identity(self):
        original = self.bins[0x10000]
        wrong_xor = original[:-33] + bytes([original[-33] ^ 1])
        for data in (b"", original[1:], original[:-1], original + bytes(4096),
                     wrong_xor + hashlib.sha256(wrong_xor).digest(),
                     image("1.0.0.intl"), image(suffix=b"ai-passport.folotoy.com")):
            self.bin(0x10000).write_bytes(data)
            with self.subTest(size=len(data)), self.assertRaises(ValueError):
                self.package()
        self.bin(0x10000).write_bytes(original)
        self.bin(0x6C0000).write_bytes(image("4.0-default.5"))
        with self.assertRaisesRegex(ValueError, "Wrong wireless installer"):
            self.package()

    def test_partition_table_relocation_and_digest(self):
        changed = pad.PARTITIONS.copy()
        changed[3] = ("cardid", 1, 2, 0x357000, 0x4000)
        for data in (table(changed), table(pad.PARTITIONS)[:-1], table(pad.PARTITIONS)[:240] + bytes(2832)):
            with self.assertRaisesRegex(ValueError, "partition"):
                pad.check_table(data)

    def test_protect_erase_sectors_and_tail(self):
        images = pad.read_build(self.build)
        for addr, size in [(0, 0x8001), (0x10000, 0x300001), (0x6C0000, 0x13C001)]:
            with self.subTest(addr=addr), self.assertRaisesRegex(ValueError, "boundary|tail_cardid"):
                pad.describe({**images, pad.FILES[addr]: bytes(size)}, "cn")

    def test_web_and_build_drift(self):
        archive = self.out / self.package()["archive"]
        web = self.web / "motion-controller-cn"
        (web / "Motion-Controller.bin").write_bytes(image(suffix=b"changed"))
        with self.assertRaisesRegex(ValueError, "Web copy"):
            pad.verify(archive, "cn", self.build, web)
        self.bin(0).write_bytes(image(suffix=b"changed"))
        with self.assertRaisesRegex(ValueError, "differs from ESP-IDF"):
            pad.verify(archive, "cn", self.build)

    def test_archive_tampering(self):
        archive = self.out / self.package()["archive"]
        with zipfile.ZipFile(archive) as z:
            files = {n: z.read(n) for n in z.namelist()}
        for name, bad in [("../escape", b""), ("SHA256SUMS", b""), ("partition-table.bin", b""),
                          ("firmware-manifest.json", b"{}"), ("Motion-Controller.bin", image(suffix=b"bad")),
                          ("flasher_args.json", files["flasher_args.json"].replace(b"0x10000", b"0x356000"))]:
            with zipfile.ZipFile(archive, "w") as z:
                for n, data in {**files, name: bad}.items():
                    info = zipfile.ZipInfo(n)
                    info.external_attr = 0o100644 << 16
                    z.writestr(info, data)
            with self.subTest(file=name), self.assertRaises(ValueError):
                pad.verify(archive, "cn")


if __name__ == "__main__":
    unittest.main()

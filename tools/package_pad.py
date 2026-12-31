#!/usr/bin/env python3
"""Package and verify the four Motion Controller images. Never opens a device."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import struct
import tempfile
import zipfile


VERSIONS = {"cn": "1.0.0", "intl": "1.0.0.intl"}
SECTOR = 0x1000
FLASH = 0x800000
SOURCES = {
    0: "bootloader/bootloader.bin",
    0x8000: "partition_table/partition-table.bin",
    0x10000: "Motion-Controller.bin",
    0x6C0000: "installer/Passport-Play-Installer.bin",
}
FILES = {offset: Path(source).name for offset, source in SOURCES.items()}
# v0.9.2 on both official sites distributes this same bilingual installer.
INSTALLER_SHA256 = "3830d711a5692cb8a96b9a8590f3ce00e76f8032ac1c15a43df9caa846b056a0"
SETTINGS = {"flash_mode": "dio", "flash_size": "8MB", "flash_freq": "80m"}
OPTIONS = [item for k, v in SETTINGS.items() for item in ("--" + k, v)]
ESPTOOL = {"after": "hard_reset", "before": "default_reset", "stub": True, "chip": "esp32c3"}
PARTITIONS = [
    ("nvs", 1, 2, 0x9000, 0x6000),
    ("phy_init", 1, 1, 0xF000, 0x1000),
    ("factory", 0, 0, 0x10000, 0x300000),
    ("cardid", 1, 2, 0x356000, 0x4000),
    ("reserved", 1, 0x40, 0x360000, 0x358000),
    ("netcfg", 1, 2, 0x6BC000, 0x4000),
    ("recovery", 0, 0x20, 0x6C0000, 0x140000),
]
# Preserve legacy and tail identities even though this uses the v1 partition table.
PROTECTED = [
    ("nvs", 0x9000, 0xF000), ("phy_init", 0xF000, 0x10000),
    ("app_gap", 0x310000, 0x356000), ("cardid", 0x356000, 0x35A000),
    ("reserved_data", 0x35A000, 0x6B4000), ("id_vault", 0x6B4000, 0x6B8000),
    ("journal_and_request", 0x6B8000, 0x6BC000), ("netcfg", 0x6BC000, 0x6C0000),
    ("tail_cardid", 0x7FC000, FLASH),
]


def require(valid, message):
    if not valid:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(obj):
    return (json.dumps(obj, indent=2, ensure_ascii=False) + "\n").encode()


def parse(raw):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, f"Duplicate JSON key {key}")
            result[key] = value
        return result
    return json.loads(raw, object_pairs_hook=unique)


def check_args(raw, *, source):
    args = parse(raw)
    require(args["flash_settings"] == SETTINGS and args["extra_esptool_args"] == ESPTOOL
            and args["extra_esptool_args"]["stub"] is True, "Wrong chip or flash settings")
    require(args["write_flash_args"] == OPTIONS, "Unexpected write flags")
    paths = {}
    for addr, name in args["flash_files"].items():
        offset = int(addr, 0)
        require(offset >= 0 and offset % SECTOR == 0 and offset < FLASH, f"Bad address {addr}")
        require(offset not in paths, f"Repeated address {addr}")
        paths[offset] = name
    if source:
        # Some CMake versions register recovery in the flash target, others stage it separately.
        require(paths in (SOURCES, {a: p for a, p in SOURCES.items() if a != 0x6C0000}),
                "Unexpected ESP-IDF address, filename or segment count")
    else:
        require(paths == SOURCES, "Expected exactly four ESP-IDF images at their official paths and offsets")


def read_build(build):
    def read(name):
        path = build / name
        require(path.resolve() == build.resolve() / name and path.is_file(),
                f"Missing or redirected build input: {name}")
        return path.read_bytes()
    check_args(read("flasher_args.json"), source=True)
    return {FILES[a]: read(name) for a, name in SOURCES.items()}


def check_table(data):
    """The entire ESP-IDF table, including its MD5 entry and erased padding, is fixed."""
    table = b"".join(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, start, size,
                                 name.encode(), 0) for name, kind, subtype, start, size in PARTITIONS)
    table += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table).digest()
    require(data == table.ljust(0xC00, b"\xff"), "Unexpected partition geometry or checksum")
    return {start: start + size for _, kind, _, start, size in PARTITIONS if kind == 0}


def check_image(data, name):
    require(len(data) >= 64 and data[0] == 0xE9 and 1 <= data[1] <= 16
            and data[2:4] == b"\x02\x3f" and data[12:14] == b"\x05\x00" and data[23] == 1,
            f"{name}: expected ESP32-C3 DIO, 8 MB, 80 MHz with SHA-256")
    cursor, checksum = 24, 0xEF
    for _ in range(data[1]):
        require(cursor + 8 <= len(data), f"{name}: truncated segment header")
        size = struct.unpack_from("<I", data, cursor + 4)[0]
        cursor += 8
        require(size % 4 == 0 and cursor + size <= len(data), f"{name}: bad segment size")
        for value in data[cursor:cursor + size]:
            checksum ^= value
        cursor += size
    end = (cursor // 16 + 1) * 16
    require(end + 32 == len(data) and data[end - 1] == checksum
            and hashlib.sha256(data[:end]).digest() == data[end:], f"{name}: length/XOR/SHA-256 mismatch")


def describe(images, region):
    limits = {0: 0x8000, 0x8000: 0x9000, **check_table(images[FILES[0x8000]])}
    segments = []
    previous_end = 0
    for start, name in FILES.items():
        data = images[name]
        end = start + len(data)
        erase_end = (end + SECTOR - 1) // SECTOR * SECTOR
        require(data and previous_end <= start < end <= erase_end <= limits[start] <= FLASH,
                f"{name}: write or erase crosses segment boundary")
        for label, lo, hi in PROTECTED:
            require(erase_end <= lo or start >= hi, f"{name}: erase overlaps {label}")
        previous_end = erase_end
        if start != 0x8000:
            check_image(data, name)
        segments.append(dict(file=SOURCES[start], address=start, address_hex=hex(start), size=len(data),
                             write_end_exclusive=end, erase_start=start, erase_end_exclusive=erase_end,
                             sha256=sha(data)))
    app = images[FILES[0x10000]]
    require(app[32:36] == struct.pack("<I", 0xABCD5432)
            and app[48:80].rstrip(b"\0") == VERSIONS[region].encode()
            and app[80:112].rstrip(b"\0") == b"Motion-Controller", "Wrong application or version")
    forbidden = b"ai-passport.folotoy.com" if region == "cn" else b"ai-passport.folotoy.cn"
    require(forbidden not in app, "Cross-region domain in controller")
    require(segments[-1]["sha256"] == INSTALLER_SHA256, "Wrong wireless installer")
    return segments


def web_manifest(segments, region):
    return encode({"version": VERSIONS[region], "files": [
        dict(name=FILES[s["address"]], address=s["address"], size=s["size"], sha256=s["sha256"])
        for s in segments]})


def metadata(segments, region):
    return dict(version=VERSIONS[region], region=region, chip="esp32c3", flash_bytes=FLASH,
                flash_settings=SETTINGS, segments=segments, sector_bytes=SECTOR,
                protected_ranges=[dict(name=k, start=a, end_exclusive=b) for k, a, b in PROTECTED],
                installer="Official v0.9.2 bundle, shared CN/INTL installer 4.0-default.5",
                device_flashing_performed=False)


def contents(images, region):
    segments = describe(images, region)
    args = dict(write_flash_args=OPTIONS, flash_settings=SETTINGS,
                flash_files={hex(a): n for a, n in SOURCES.items()}, extra_esptool_args=ESPTOOL)
    rows = "".join(f"- 0x{a:06X}  {n}\n" for a, n in SOURCES.items())
    instructions = (f"# AI PASSPORT Motion Controller {VERSIONS[region]} ({region})\n\n"
                    "Motion P-20 / ESP32-C3 / 8 MB. Back up the device first. "
                    "Use only the four entries in flasher_args.json. Do not erase the chip "
                    "or merge these images across the protected gaps. The additional root-level "
                    "partition-table.bin is a factory compatibility copy only.\n\n" + rows +
                    "\n仅供 Motion P-20 使用。先备份整机，按上表四段地址写入，禁止整片擦除或拼成单个 BIN。"
                    "根目录分区表仅供产线兼容，切勿重复写入。安装会更换当前玩法和无线安装器。"
                    "刷后请核对身份区与备份一致。\n")
    files = {name: images[FILES[a]] for a, name in SOURCES.items()}
    files["partition-table.bin"] = files[SOURCES[0x8000]]
    files["INSTALL.md"] = instructions.encode()
    files["flasher_args.json"] = encode(args)
    files["firmware-manifest.json"] = encode(metadata(segments, region))
    files["SHA256SUMS"] = "".join(f"{sha(files[n])}  {n}\n" for n in sorted(files)).encode()
    return files, segments


def verify(archive, region, build=None, web=None):
    """Reopen the ZIP without extracting it. Recompute all checks from the archived bytes."""
    names = set(SOURCES.values()) | {"partition-table.bin", "INSTALL.md", "flasher_args.json",
                                    "firmware-manifest.json", "SHA256SUMS"}
    with zipfile.ZipFile(archive) as source:
        require(len(source.namelist()) == len(names) and set(source.namelist()) == names,
                "Unexpected, missing or duplicate ZIP entry")
        for entry in source.infolist():
            require(entry.orig_filename == entry.filename and stat.S_ISREG(entry.external_attr >> 16)
                    and not entry.flag_bits & 1 and entry.file_size <= FLASH, "Invalid ZIP member")
        files = {name: source.read(name) for name in names}
    check_args(files["flasher_args.json"], source=False)
    require(files["partition-table.bin"] == files[SOURCES[0x8000]], "Inconsistent partition table copy")
    images = {FILES[a]: files[name] for a, name in SOURCES.items()}
    expected, segments = contents(images, region)
    require(files == expected, "ZIP metadata or SHA256SUMS mismatch")
    if build is not None:
        require(images == read_build(build), "ZIP differs from ESP-IDF build")
    if web is not None:
        require(web.is_dir() and not web.is_symlink() and
                {p.name for p in web.iterdir()} == set(images) | {"manifest.json"}, "Wrong web inventory")
        for name, data in {**images, "manifest.json": web_manifest(segments, region)}.items():
            path = web / name
            require(path.is_file() and not path.is_symlink() and path.read_bytes() == data,
                    f"Web copy differs: {name}")
    return dict(verified=True, archive=archive.name, sha256=sha(archive.read_bytes()),
                matched_build=build is not None, matched_web=web is not None,
                ranges=[f"{s['file']}  0x{s['address']:06X}..0x{s['write_end_exclusive']:06X} "
                        f"(sector erase ends at 0x{s['erase_end_exclusive']:06X}, exclusive)"
                        for s in segments], **metadata(segments, region))


def package(build, region, output, web_root):
    images = read_build(build)
    files, segments = contents(images, region)
    target = f"motion-controller-{region}"
    archive = output / f"{target}-v{VERSIONS[region]}-partitions.zip"
    web = web_root / target
    output.mkdir(parents=True, exist_ok=True)
    web.mkdir(parents=True, exist_ok=True)
    web_files = {**images, "manifest.json": web_manifest(segments, region)}
    require(not web.is_symlink() and all(p.is_file() and not p.is_symlink() and p.name in web_files
                                       for p in web.iterdir()), "Refusing unexpected web files")
    with tempfile.TemporaryDirectory(dir=output) as temp:
        candidate = Path(temp) / archive.name
        with zipfile.ZipFile(candidate, "w") as z:
            for name in sorted(files):
                entry = zipfile.ZipInfo(name)
                entry.create_system = 3
                entry.external_attr = 0o100644 << 16
                z.writestr(entry, files[name], compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
        verify(candidate, region, build)
        os.replace(candidate, archive)
    with tempfile.TemporaryDirectory(dir=web_root) as temp:
        for name, data in web_files.items():
            staged = Path(temp) / name
            staged.write_bytes(data)
            os.replace(staged, web / name)
    report = verify(archive, region, build, web)
    (build / "package-verification.json").write_bytes(encode(report))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--region", choices=VERSIONS, required=True)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--web-dir", type=Path, help="parent of motion-controller-{cn,intl}")
    parser.add_argument("--verify-zip", type=Path, help="verify a release without writing files")
    args = parser.parse_args()
    if args.verify_zip:
        web = args.web_dir / f"motion-controller-{args.region}" if args.web_dir else None
        report = verify(args.verify_zip, args.region, args.build_dir, web)
    else:
        if not (args.build_dir and args.output_dir and args.web_dir):
            parser.error("packaging requires --build-dir, --output-dir and --web-dir")
        report = package(args.build_dir, args.region, args.output_dir, args.web_dir)
    print(encode(report).decode(), end="")


if __name__ == "__main__":
    main()

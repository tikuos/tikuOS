#!/usr/bin/env python3
# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# esp32s31_layout.py - Build the partition table and migrate factory-layout flash dumps.
#
# SPDX-License-Identifier: Apache-2.0

import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

FLASH = 0x1000000
BOOTLOADER = 0x2000
TABLE = 0x8000
SECTOR = 0x1000
APP = 0x10000
STORAGE = 0x400000
MIRROR = 0xFF6000
RADIO = 0xFFE000
OLD_STORAGE = 0xE40000
OLD_MIRROR = 0xFF0000
MIRROR_SIZE = 0x4000
MIRROR_MAGIC = 0x314E3354
UNDO_MAGIC = 0x31553354
UNDO_OFFSET = 256
PART = struct.Struct("<HBBII16sI")
MIRROR_HEADER = struct.Struct("<4I")
MD5_MAGIC = b"\xeb\xeb" + b"\xff" * 14
ROOT = Path(__file__).resolve().parents[1]
BASE_PARTS = (
    (1, 2, 0x9000, 0x6000, b"nvs", 0),
    (1, 1, 0xF000, SECTOR, b"phy_init", 0),
)
# The factory partition tables of the Korvo-1 and the Function CoreBoard-1.
FACTORY_TABLES = (
    BASE_PARTS + ((0, 0, APP, 0x800000, b"factory", 0),
                  (1, 0x82, 0x810000, 0x600000, b"coffee_pjpg", 0)),
    BASE_PARTS + ((0, 0, APP, 0x100000, b"factory", 0),),
)
TIKU_PARTS = BASE_PARTS + (
    (0, 0, APP, STORAGE - APP, b"tikuos", 0),
    (0x40, 0, STORAGE, RADIO - STORAGE, b"tiku_storage", 0),
    (0x40, 1, RADIO, FLASH - RADIO, b"tiku_radio", 0),
)


def erased(size):
    return b"\xff" * size


def partition_table():
    entries = b"".join(PART.pack(0x50AA, *part) for part in TIKU_PARTS)
    checksum = hashlib.md5(entries).digest()
    return (entries + MD5_MAGIC + checksum).ljust(SECTOR, b"\xff")


def validate_backup(backup):
    if len(backup) != FLASH:
        raise ValueError("expected a complete 16 MiB device dump")
    parts = []
    for offset in range(TABLE, TABLE + 0xC00, PART.size):
        entry = backup[offset:offset + PART.size]
        if entry.startswith(MD5_MAGIC):
            if entry[16:] != hashlib.md5(backup[TABLE:offset]).digest():
                raise ValueError("source partition table checksum mismatch")
            break
        magic, kind, subtype, start, size, label, flags = PART.unpack(entry)
        if magic != 0x50AA:
            raise ValueError("source partition table is missing its checksum")
        parts.append((kind, subtype, start, size, label.rstrip(b"\0"), flags))
    else:
        raise ValueError("unterminated source partition table")
    if tuple(parts) not in FACTORY_TABLES:
        raise ValueError("expected the factory partition table of a Korvo-1 or a Function CoreBoard-1")


def bootloader_16mb(boot):
    """Return the flash below the partition table with the bootloader image at
    BOOTLOADER naming 16 MiB of flash in its header, its appended SHA-256
    recomputed.  The bootloader refuses partitions past the size it names."""
    boot = bytearray(boot)
    image = boot[BOOTLOADER:TABLE]
    if image[0] != 0xE9:
        raise ValueError("no bootloader image at 0x2000")
    end = 24
    for _ in range(image[1]):
        if end + 8 > len(image):
            raise ValueError("bootloader segments exceed the bootloader area")
        end += 8 + struct.unpack_from("<I", image, end + 4)[0]
    end += 16 - end % 16  # the checksum byte ends the image on a 16-byte boundary
    hashed = image[23] == 1
    if end + 32 * hashed > len(image) or \
            (hashed and image[end:end + 32] != hashlib.sha256(image[:end]).digest()):
        raise ValueError("bootloader image checksum mismatch")
    image[3] = 0x40 | (image[3] & 0x0F)
    if hashed:
        image[end:end + 32] = hashlib.sha256(image[:end]).digest()
    boot[BOOTLOADER:TABLE] = image
    return bytes(boot)


def validate_app(app):
    if not 256 < len(app) <= STORAGE - APP:
        raise ValueError("application exceeds the S31 TikuOS partition")
    if app[0] != 0xE9 or app[12:14] != b"\x20\0" or app[32:36] != b"2T\xcd\xab":
        raise ValueError("expected an S31 bootloader application image")
    if app[23] != 1 or app[-32:] != hashlib.sha256(app[:-32]).digest():
        raise ValueError("S31 application image checksum mismatch")


def active_mirror(raw):
    valid = []
    for start in (0, MIRROR_SIZE):
        slot = raw[start:start + MIRROR_SIZE]
        magic, crc, length, generation = MIRROR_HEADER.unpack_from(slot)
        if magic == MIRROR_MAGIC and 0 < length <= MIRROR_SIZE - 16 and length % 4 == 0:
            payload = slot[16:16 + length]
            if crc == zlib.crc32(slot[8:16] + payload):
                valid.append((generation, payload))
    if not valid:
        if raw != erased(len(raw)):
            raise ValueError("source mirrors contain bytes but neither checksum is valid")
        return None
    if len(valid) == 2:
        delta = (valid[1][0] - valid[0][0]) & 0xFFFFFFFF
        if delta == 0x80000000 or (delta == 0 and valid[0] != valid[1]):
            raise ValueError("source mirror generations are ambiguous")
        if 0 < delta < 0x80000000:
            return valid[1]
    return valid[0]


def restore_undo(region, payload):
    if len(payload) < UNDO_OFFSET + 16 + SECTOR:
        raise ValueError("source durable image has no complete undo record")
    pending, offset, crc, reserved = struct.unpack_from("<4I", payload, UNDO_OFFSET)
    if not pending:
        return payload
    sector = payload[UNDO_OFFSET + 16:UNDO_OFFSET + 16 + SECTOR]
    if (pending != UNDO_MAGIC or reserved or offset % SECTOR or offset + SECTOR > len(region)
            or zlib.crc32(sector) != crc):
        raise ValueError("source undo record is invalid")
    region[offset:offset + SECTOR] = sector
    payload = bytearray(payload)
    struct.pack_into("<I", payload, UNDO_OFFSET, 0)
    return bytes(payload)


def repack_store(region, compiler):
    with tempfile.TemporaryDirectory(prefix="s31-tfs-") as directory:
        work = Path(directory)
        source = work / "source.bin"
        destination = work / "destination.bin"
        binary = work / "repack"
        source.write_bytes(region)
        subprocess.run([compiler, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-DPLATFORM_ESP32S31", "-DTIKU_MEM_NVM_ENABLE=1",
                        "-DTIKU_TFS_MAX_SLOTS=4096", "-I", str(ROOT),
                        str(ROOT / "tools/esp32s31_repack.c"),
                        str(ROOT / "kernel/fs/tiku_tfs.c"), "-o", str(binary)], check=True)
        result = subprocess.run([str(binary), str(source), str(destination),
                                 str(MIRROR - STORAGE)], text=True, check=True,
                                stdout=subprocess.PIPE)
        tier, files = map(int, result.stdout.split())
        return destination.read_bytes(), tier, files


def migrate(backup, app, compiler):
    validate_backup(backup)
    validate_app(app)
    region = bytearray(backup[OLD_STORAGE:OLD_MIRROR])
    mirror = active_mirror(backup[OLD_MIRROR:OLD_MIRROR + 2 * MIRROR_SIZE])
    image = bytearray(erased(FLASH))
    image[:TABLE] = bootloader_16mb(backup[:TABLE])
    image[TABLE:TABLE + SECTOR] = partition_table()
    image[TABLE + SECTOR:APP] = backup[TABLE + SECTOR:APP]
    image[APP:APP + len(app)] = app
    image[RADIO:] = backup[RADIO:]
    if mirror is None and region == erased(len(region)):
        return image, None, 0
    if mirror is None:
        raise ValueError("source storage is nonblank and has no valid durable mirror")
    generation, payload = mirror
    payload = restore_undo(region, payload)
    store, tier, files = repack_store(region, compiler)
    image[STORAGE:MIRROR] = store
    body = struct.pack("<2I", len(payload), generation) + payload
    header = struct.pack("<2I", MIRROR_MAGIC, zlib.crc32(body))
    image[MIRROR:MIRROR + len(header + body)] = header + body
    return image, tier, files


def main():
    parser = argparse.ArgumentParser(description="Build or migrate the TikuOS S31 flash layout.")
    commands = parser.add_subparsers(dest="action", required=True)
    for name in ("table", "migrate"):
        command = commands.add_parser(name)
        command.add_argument("--app", type=Path, required=True)
        command.add_argument("--output", type=Path, required=True)
        if name == "migrate":
            command.add_argument("--backup", type=Path, required=True)
            command.add_argument("--host-cc", default="cc")
    args = parser.parse_args()
    try:
        app = args.app.read_bytes()
        if args.action == "table":
            validate_app(app)
            args.output.write_bytes(partition_table())
            return
        image, tier, files = migrate(args.backup.read_bytes(), app, args.host_cc)
        fd = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "wb") as output:
            output.write(image)
        if tier is not None:
            print(f"Migrated {files} files. On first boot, run")
            print(f"layout recover nvm.tier={tier} --accept-layout")
            print("Reboot to mount /data.")
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# esp32s31_install.py - Install a standard image at 0x10000 or restore a flash backup.
#
# SPDX-License-Identifier: Apache-2.0

import argparse
import io
import os
from pathlib import Path
import re
import sys

import esp32s31_flash as flash
import esp32s31_layout as layout
import esp32s31_ram as ram

BOOT_SPAN = 0x9000
CP2102N = (0x10C4, 0xEA60)
# The spans of a factory-layout board that hold its state: NVS and PHY data,
# the NVM tier and /data with their durable mirrors, and the radio records.
LIVE_SPANS = ((layout.TABLE + layout.SECTOR, layout.APP),
              (layout.OLD_STORAGE, layout.OLD_MIRROR + 2 * layout.MIRROR_SIZE),
              (layout.RADIO, layout.FLASH))


def backup_digest(path, digest=None):
    """Return the backup's SHA-256: digest when given, else the one that
    `shasum -a 256` recorded for the file in <name>.sha256 beside it."""
    if digest is None:
        sidecar = path.with_suffix(".sha256")
        try:
            fields = sidecar.read_text().split()
        except OSError:
            raise ValueError(f"requires the backup's SHA-256: --backup-sha256, or {sidecar.name} "
                             "beside the backup") from None
        if len(fields) != 2 or fields[1].lstrip("*") != path.name:
            raise ValueError(f"{sidecar.name} does not name {path.name}")
        digest = fields[0]
    digest = digest.lower()
    if not re.fullmatch(r"[0-9a-f]{64}", digest):
        raise ValueError("the backup's SHA-256 must be 64 hexadecimal digits")
    return digest


def select_port(port, ports):
    """Return the device and serial number of the named CP2102N port, or of
    the only one attached when port is None."""
    bridges = [p for p in ports if (p.vid, p.pid) == CP2102N]
    if port is None:
        if len(bridges) != 1:
            raise ValueError(f"{len(bridges)} CP2102N ports are attached; name the board's "
                             "with --port (make: ESP_PORT=)")
        return bridges[0].device, bridges[0].serial_number
    for bridge in bridges:
        if os.path.realpath(bridge.device) == os.path.realpath(port):
            return port, bridge.serial_number
    raise ValueError(f"{port} is not an attached CP2102N port")


def check_board(esptool, esp, backup):
    """Require the board's bootloader to be the backup's, as it is or naming
    16 MiB, and its partition table to be the backup's or the TikuOS layout's;
    return the board's flash up to the end of the table."""
    boot = esptool.read_flash(esp, 0, BOOT_SPAN, no_progress=True)
    bootloaders = [backup[:layout.TABLE]]
    try:
        bootloaders.append(layout.bootloader_16mb(backup[:layout.TABLE]))
    except ValueError:
        pass
    if boot[:layout.TABLE] not in bootloaders or \
            boot[layout.TABLE:] not in (backup[layout.TABLE:BOOT_SPAN], layout.partition_table()):
        raise ValueError("the board's bootloader or partition table differs from the backup's; "
                         "the backup is not this board's")
    return boot


def migration_source(esptool, esp, backup, path):
    """Return the backup with the board's state spans in it, saved at path
    until the migration completes; a source saved by an interrupted
    migration is used again, as the board's spans may be partly rewritten."""
    if path.exists():
        source = path.read_bytes()
        if len(source) != layout.FLASH or source[:BOOT_SPAN] != backup[:BOOT_SPAN]:
            raise ValueError(f"{path} is not a migration source for this backup")
        return source
    source = bytearray(backup)
    for start, end in LIVE_SPANS:
        source[start:end] = esptool.read_flash(esp, start, end - start, no_progress=True)
    path.write_bytes(source)
    return bytes(source)


def recover_store(wire, tier, seconds, log):
    """Accept the repacked store at tier from the shell, then reboot to the
    prompt; returns whether both steps completed."""
    wire.write(f"layout recover nvm.tier={tier} --accept-layout\r\n".encode())
    data, _ = ram.capture(wire, seconds, stop_markers=(b"; reboot to activate\r\n",
                                                       b"layout recover: "))
    data += ram.capture(wire, 1)[0]
    log.write(data)
    if b"layout recover: ok; reboot to activate" not in data:
        return False
    wire.write(b"reboot\r\n")
    data, _ = ram.capture(wire, seconds, stop_markers=(flash.OS_PROMPT, b"Boot failed", b"FATAL"))
    log.write(data)
    return check_install_boot(data)


def check_install_boot(data):
    """Require one boot of the application at 0x10000 to the shell prompt."""
    return (data.count(b"ESP-ROM:esp32s31-") == 1 and
            data.count(b"Loaded app from partition at offset 0x10000") == 1 and
            data.count(flash.OS_BANNER) == 1 and flash.OS_PROMPT in data and
            b"FATAL" not in data and b"Boot failed" not in data and
            b"memory_result" not in data)


def install(esptool, wire, image, backup, baud, seconds, log, monitor=True, table=None,
            migration=None, host_cc="cc"):
    """Write image over the board's application at 0x10000, verify it and reset
    the board.  Returns whether the boot reached the shell prompt, or True
    without reading the console when monitor is False.

    table is the TikuOS layout's partition table for a tikuos-layout image, or
    None for a factory-layout one.  A tikuos-layout image on a board with the
    factory table first moves the board's state to that layout, through the
    source saved at migration, and accepts a repacked store from the shell;
    while that source exists, the move has not completed and runs again."""
    esp = flash.connect(esptool, wire, baud)
    boot = check_board(esptool, esp, backup)
    current = boot[layout.TABLE:]
    writes, tier, moving = [(0x10000, image)], None, False
    if table is None:
        if current != backup[layout.TABLE:BOOT_SPAN]:
            raise ValueError("the board has the TikuOS layout; a factory-layout image needs "
                             "--restore first")
    elif (migration is not None and migration.exists()) or current != table:
        print(f"Moving the board to the TikuOS layout; its state is saved in {migration} "
              "until the move completes.")
        source = migration_source(esptool, esp, backup, migration)
        moved, tier, files = layout.migrate(source, image, host_cc)
        print("The store is blank." if tier is None else
              f"Repacked {files} files; the NVM tier stays at {tier}.")
        if tier is not None and not monitor:
            raise ValueError("the board's /data must be accepted from the shell after the move; "
                             "install a shell image first")
        # The bootloader goes first, naming 16 MiB, which the factory table also
        # fits; the table goes last.
        writes = [(layout.BOOTLOADER, bytes(moved[layout.BOOTLOADER:layout.TABLE])),
                  (layout.STORAGE, bytes(moved[layout.STORAGE:layout.RADIO])), (0x10000, image),
                  (layout.TABLE, table)]
        moving = True
    elif boot[:layout.TABLE] != layout.bootloader_16mb(backup[:layout.TABLE]):
        bootloader = layout.bootloader_16mb(backup[:layout.TABLE])
        writes.insert(0, (layout.BOOTLOADER, bootloader[layout.BOOTLOADER:]))
    for address, data in writes:
        esptool.write_flash(esp, [(address, data)], flash_size="16MB")
        esptool.verify_flash(esp, [(address, data)])
    wire.baudrate = 115200
    esp.hard_reset()
    if not monitor:
        passed = True
    else:
        data, _ = ram.capture(wire, seconds, stop_markers=(flash.OS_PROMPT, b"Boot failed", b"FATAL"))
        log.write(data)
        passed = check_install_boot(data) and (tier is None or recover_store(wire, tier, seconds, log))
    if passed and moving:
        migration.unlink()
    return passed


def restore(esptool, wire, backup, baud, seconds, log):
    """Write the whole backup from offset 0, verify it and boot the application
    it holds.  Returns whether that application started."""
    esp = flash.connect(esptool, wire, baud)
    check_board(esptool, esp, backup)
    esptool.write_flash(esp, [(0, backup)], flash_size="16MB")
    esptool.verify_flash(esp, [(0, backup)])
    wire.baudrate = 115200
    esp.hard_reset()
    data, _ = ram.capture(wire, seconds)
    log.write(data)
    return flash.check_factory_boot(data, backup[0x10050:0x10070].split(b"\0", 1)[0])


def main(argv=None):
    """Check the image, the backup and the port, then install or restore."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="the board's CP2102N console port; default: the only one")
    parser.add_argument("--backup", type=Path, required=True, help="16 MiB backup of the board's flash")
    parser.add_argument("--backup-sha256", help="default: the digest in <backup name>.sha256")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--image", type=Path, help="a standard build's main.bin")
    action.add_argument("--restore", action="store_true", help="write the whole backup back")
    parser.add_argument("--log", type=Path, help="file for the console output after reset")
    parser.add_argument("--partition-table", type=Path,
                        help="the TikuOS layout's table, for a tikuos-layout image")
    parser.add_argument("--no-monitor", action="store_true",
                        help="reset without requiring the shell prompt (a test image)")
    parser.add_argument("--baud", type=int, default=230400, choices=(115200, 230400, 460800),
                        help="flash transfer rate; the console stays at 115200")
    parser.add_argument("--seconds", type=float, default=20)
    parser.add_argument("--project", default="tikuos",
                        help="the project the image's descriptor names: an application's "
                             "TIKU_APPLICATION_PROJECT, else tikuos")
    args = parser.parse_args(argv)
    if args.project.startswith("tikuos_s31_"):
        parser.error("tools/esp32s31_flash.py qualifies the profiles")
    try:
        import esptool
        from esptool.bin_image import LoadFirmwareImage
        import serial
        from serial.tools import list_ports
    except ImportError as error:
        raise ValueError(f"requires esptool==5.6.0 and pyserial; {error.name} is missing "
                         "(make: ESP_PYTHON=)") from None
    if esptool.__version__ != "5.6.0":
        raise ValueError("requires esptool==5.6.0")
    image = b""
    if args.image:
        image = args.image.read_bytes()
        # A tikuos-layout image is bounded by the layout's application
        # partition, a factory-layout one by the firmware profile.
        flash.validate_image(LoadFirmwareImage("esp32s31", image), image, firmware=True,
                             partition=layout.STORAGE - layout.APP if args.partition_table else 0)
        named = image[80:112].split(b"\0", 1)[0]
        if named != args.project.encode():
            raise ValueError(f"the image names project {named.decode(errors='replace')}, not "
                             f"{args.project}; tools/esp32s31_flash.py qualifies the profiles")
    table = None
    if args.partition_table:
        table = args.partition_table.read_bytes()
        if table != layout.partition_table():
            raise ValueError(f"{args.partition_table} is not the TikuOS layout's partition table")
        layout.validate_app(image)
    backup = args.backup.read_bytes()
    # A tikuos-layout image goes in the TikuOS layout's application partition,
    # a factory-layout one in the backup's.
    flash.validate_backup(backup, backup_digest(args.backup, args.backup_sha256),
                          0 if table else (len(image) + 4095) & ~4095)
    ports = list(list_ports.comports())
    port, identity = select_port(args.port, ports)
    ram.validate_port(port, identity, ports)
    wire = serial.Serial(port=None, baudrate=115200, timeout=0.05, exclusive=True)
    wire.dtr = wire.rts = False
    wire.port = port
    log = io.BytesIO()
    try:
        wire.open()
        if args.restore:
            passed = restore(esptool, wire, backup, args.baud, args.seconds, log)
        else:
            passed = install(esptool, wire, image, backup, args.baud, args.seconds, log,
                             monitor=not args.no_monitor, table=table,
                             migration=args.backup.with_name(args.backup.name + ".migration"))
    finally:
        wire.close()
        if args.log:
            args.log.write_bytes(log.getvalue())
    where = f"; console output in {args.log}" if args.log else ""
    if args.restore:
        print(f"Restored {args.backup}; " +
              ("the board started its application." if passed else
               f"its application did not report starting{where}."))
    elif args.no_monitor:
        print(f"Installed {args.image} ({len(image)} B) at 0x10000 and reset the board.")
    elif passed:
        print(f"Installed {args.image} ({len(image)} B) at 0x10000; the board booted it "
              f"to the shell prompt{where}.")
    else:
        print(f"Wrote and verified {args.image} at 0x10000; the boot did not reach the shell "
              f"prompt{where}.")
    return 0 if passed else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ValueError as error:
        print(f"esp32s31_install: {error}", file=sys.stderr)
        raise SystemExit(2)

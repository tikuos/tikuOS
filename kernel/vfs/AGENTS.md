# kernel/vfs/

A static virtual filesystem exposing system state as paths (`cat
/sys/uptime`, `write /dev/led0 1`).  `tiku_vfs.h/.c` is the resolver; the
production tree is one module per subtree under `tree/`:

```
tiku_vfs_tree.c               root assembly (/sys /dev /proc /data) and init
tree/tiku_vfs_tree_sys.c      /sys files, device/ mem/ cpu/ sched/, and
                              crypto/ compute/ radio/ bt/ flpr/ config/
                              where built
tree/tiku_vfs_tree_boot.c     /sys/boot (reason count stage rstiv hang clock/
                              mpu/) and the /sys files boot_count, last_reset,
                              cold_boots (lifetime uptime in seconds)
tree/tiku_vfs_tree_timer.c    /sys/timer, /sys/clock, /sys/htimer
tree/tiku_vfs_tree_watchdog.c /sys/watchdog
tree/tiku_vfs_tree_power.c    /sys/power
tree/tiku_vfs_tree_persist.c  /sys/persist (cells primed moved manifest)
tree/tiku_vfs_tree_watch.c    /sys/watch (slots), /sys/vfs (manifest, events)
tree/tiku_vfs_tree_dev.c      /dev leds, buttons, console, null, zero, buses
tree/tiku_vfs_tree_gpio.c     /dev/gpio, /dev/gpio_dir, /dev/gpio_owner
                              (macro-generated pins)
tree/tiku_vfs_tree_data.c     /data (the file store) and /sys/fs/data
```

The other modules under `tree/` serve /sys/mem/layout, /sys/net,
/sys/net/wifi, /sys/radio/154, /sys/usb, /sys/store, /sys/psram, /sys/gpu,
/sys/flash, /sys/emmc, /sys/npu, /sys/coproc, /sys/lp, /sys/ipc and
/dev/sensors where the build has them.  `/dev/mic`, `/dev/speaker` and
`/sys/audio` are the audio services' (`services/audio/AGENTS.md`).

`/proc` is `kernel/process/tiku_proc_vfs.c`.  `/mnt/<name>`, another
processor's tree, is `services/peer/tiku_peer_mount.c`
(`services/peer/AGENTS.md`).

The S31 registers `/dev/random` and `/dev/urandom` under `/dev`. A text
read renders a hardware word in hex. A byte read at offset zero samples
up to 64 bytes. A positive offset ends that sample. Both nodes carry
`TIKU_VFS_DF_READ_CONSUMES` and `TIKU_VFS_DF_CHAR`.

## Boot assembly

`tiku_vfs_tree_init(config)` builds the core namespace; a NULL config
selects no optional providers.  `boot/tiku_boot_vfs.c` selects them: the
shell's `/sys/rules` and `/sys/jobs` (`shell/tiku_shell_vfs.c`), the init
table's `/sys/init` (`services/init/tiku_init_vfs.c`), tinymcp's
`/sys/mcp` (`services/tinymcp/tiku_mcp_vfs.c`), BASIC's `/data/basic`
(`basic/tiku_basic_vfs.c`), the applications overlay's `/gui` and the
audio services' `/dev/mic`, `/dev/speaker` and `/sys/audio`
(`services/audio/tiku_audio_vfs.c`).
A boot node mounts under `/`, `/sys` or `/dev`; a name a static child of
that parent holds is refused (ECONFLICT).  Provider nodes and child tables must have static lifetime.  Rules,
jobs and init are mounts and list after the static `/sys` children; BASIC
is a static `/data` child ahead of the dynamic files; a runtime mount under
a dynamic directory is refused (EACCES).  An invalid configuration, a
failed mount or a failed NVM relock leaves no root published and halts
boot before the drivers start.  The mount table has `TIKU_VFS_MOUNT_MAX`
entries: 22 by default, one additional slot for IPC, two for a board's
peers (`/sys/peer` and `/mnt`), one for the shared FRAM mailbox
(`/mailbox`), 16 for managed networking, two for SD FAT providers, two for
the native media store's and one for each audio device with one more for
`/sys/audio`.  Of the 22, seventeen
cover the driver registry and five the other boot providers.
Subtree hardware initialization runs once; a later call rebuilds the
namespace.  `tiku_boot_vfs_restore()` rebuilds it and remounts the drivers
without reinitializing hardware, shell state or the GUI channel.

## Adding a node to an existing subtree

1. Write the static read/write handler in the matching
   `tree/tiku_vfs_tree_<x>.c`.
2. Add an entry to that module's children table.
3. If the table is exported (`tiku_vfs_tree_<x>_children`), bump the
   `TIKU_VFS_TREE_<X>_NCHILD` macro in the module header; a `_Static_assert`
   beside the table catches a mismatch.

## Adding a subtree

1. Create `tree/tiku_vfs_tree_<new>.h/.c`.  Export a children array with
   an `NCHILD` count macro (static attach, like watchdog) or a `_get()`
   node getter (runtime attach, like /proc and /data).
2. Reference it from the parent table: `tree/tiku_vfs_tree_sys.c` for
   /sys, `tree/tiku_vfs_tree_dev.c` for /dev, or `tiku_vfs_tree.c` for a
   new top-level directory (bump `root_children[]`).
3. Add the `.c` to the VFS block of the root `Makefile`.
4. A module with boot-time setup gets an init function called from
   `tiku_vfs_tree_init()` (boot, dev and sys are the examples).

## Removable read-only stores

A dynamic directory can set `read_only` to refuse writes and unlink and
render listed files without a write handler. `list_checked` takes precedence
over `list_dir` and `list`; its negative result reaches `tiku_vfs_list()`,
including when some entries have already been emitted. `is_dir` resolves an
exact child type, including empty directories, without probing file contents.
Existing providers can leave these optional fields zero.

The SD FAT service publishes `/sd` and `/sys/sd` through boot providers when
`TIKU_SD_FAT_ENABLE=1`. The core holds their nodes; the service owns media
access and its bounded read and directory-page operations.

## Watch

`tiku_vfs_watch(path, &proc)` makes every successful `tiku_vfs_write()` to
that node post `TIKU_EVENT_VFS` (data = the `const tiku_vfs_node_t *`) to
the process; a driver whose value changes without a write calls
`tiku_vfs_notify(node)` (ISR-safe).  A directory with dynamic children
(`/data`) can be watched too: a write or an unlink of a child posts the
event with the directory as its node.  `unwatch` and `unwatch_all` release;
subscribing is idempotent; the table is `TIKU_VFS_WATCH_MAX` (8) SRAM slots,
per boot.  An event means "touched, re-read for the value": no coalescing,
and a write of an unchanged value still posts one.  The shell's rules and
`watch` command sit on this primitive (`shell/AGENTS.md`).

Every notify also appends `{node, op, seq}` to a change ring that keeps
the last `TIKU_VFS_EVENTS_MAX` (16) records.  Reading `/sys/vfs/events`
drains it (`tiku_vfs_events_take()`): each record once, with drops counted
when 16 records wait.  A reader joined with `tiku_vfs_events_join()` reads
every record from its own position (`tiku_vfs_events_read()`) whatever the
drain and other readers take, and counts in `lost` the records overwritten
before it reached them; it needs no watch slot.

## Manifest and ids

`/sys/vfs/manifest` lists every node, boot mounts included and a dynamic
directory's files left out, as `path type perms meta cap id` (`manifest_rev`
4); the id is `tiku_vfs_node_id()`, the node's address, stable for the boot.
The manifest pages from any line (`read /sys/vfs/manifest <line> <bytes>`)
because a link reply is bounded.

## Streamed read

`tiku_vfs_read_at(path, offset, buf, max, &total)` copies a node's bytes
from `offset` on, with no NUL, and reports the full length; 0 bytes means
the end.  It reads only a file with a text `read` handler: a node that has
a producer and no text handler is refused (EACCES), so a character device
carries both.  A node whose descriptor carries a `read_at` producer
(`TIKU_VFS_DESC_STREAM`) and a dynamic file whose directory has a `read_at`
op serve every offset, so a reader holding one small buffer walks content
of any length.  `/sys/vfs/manifest` (`tiku_vfs_manifest_at()`) and the
`/data` files (through `tiku_tfs_map()`) do.  Any other node is rendered
whole into the caller's buffer: offset 0 always reads, a later offset only
when all of it fit, else `TIKU_VFS_ENOTSUP`; such a node whose read drains or has
an effect refuses every offset past 0 without rendering.  The producer
serves the same bytes the text handler renders, and the read cache is not
consulted.

## Persistent nodes

Declare the value in durable memory, then its gate and descriptor with
`TIKU_PERSIST_CELL(cell, var, key, default, def_len)` from
`kernel/memory/tiku_mem.h`.  Call `tiku_persist_cell_init(&cell)` from the
module's init: it validates the magic gate and primes the default on virgin
NVM (data first, gate last).  Updates go through `tiku_persist_cell_write()`
/ `_write_u32()` (gate already valid) or `_commit()` (value then gate,
self-validating); the cell API owns every MPU unlock window.  Pick a fresh
magic key per cell and bump it when the cell's meaning changes.
`/sys/persist/cells` and `primed` report how many cells were validated and
how many primed this boot; primed != 0 on an established device means a
layout change or NVM corruption.  `moved` reports the cells this boot moved
to an updated image's places, and `manifest` where this image keeps each
cell.

A value that changes on a schedule or per event is a ring
(`TIKU_PERSIST_RING`, `kernel/memory/AGENTS.md`), not a cell written in
place; a counter that must never repeat is a `TIKU_PERSIST_COUNTER`.  The
boot record behind `/sys/boot_count` and `/sys/cold_boots` is written at
each boot and, in a build with NVM sync points (`TIKU_NVM_SYNC_ENABLE`), at
each sync that stores the lifetime.  A read of `/sys/cold_boots` notes the
lifetime in `TIKU_RETAINED` memory, which is FRAM on MSP430, for the next
boot to store.

## Proof

Host: `TikuBench/tests/host/kernel/test_vfs_assembly.c` (built per
profile), `test_vfs*.c`; `mutations/vfs.py` lists the source mutations the
streamed-read and dynamic-directory watch checks in `test_vfs_model.c` and
`test_vfs_data.c` must catch (`python3 mutate.py --port vfs`).  Board: the
`vfs-c-core` (with `test_vfs_stream.c`), `vfs-c-tree`, `vfs-c-watch` (with
`/data` watched in `test_vfs_watch.c`), `vfs-tree`,
`vfs-observe` and `vfs-events` suites.

## Native media objects

`TIKU_MEDIA_FS_ENABLE=1` adds `/media` and `/sys/media` through boot providers,
with two additional mount and provider slots. `tiku_media_vfs_attach()` binds
an explicitly initialized storage service. The provider exposes committed
objects with read-only VFS operations and rejects lengths above the VFS's
32-bit range. Native creation, append, publication and 64-bit range access
use `services/storage/tiku_media_store.h`. Format and recovery details are
in `kernel/fs/media.md`.

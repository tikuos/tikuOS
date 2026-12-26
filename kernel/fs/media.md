# Native media filesystem

`TIKU_MEDIA_FS_ENABLE=1` builds `tiku_mfs`, the queued media store and
`/media` with `/sys/media`. The filesystem stores opaque byte objects on
an explicitly selected 512-byte block extent on a 32-bit-or-wider integer
ABI. Its catalog grows on disk as files are created, bounded by available
space and 64-bit object IDs. It has eight snapshot readers, one writer
and a four-request service queue.
Names contain up to 63 bytes, including slash-separated virtual prefixes.
A file and directory prefix cannot have the same name.

The native API uses 64-bit lengths, offsets and IDs. SHA-256's bit-count
encoding limits an object to `UINT64_MAX / 8` bytes; volume capacity and
allocation reserve impose lower physical bounds. Supported extents contain
8 MiB through 2 TiB. The VFS adapter refuses files above `UINT32_MAX` bytes;
native range reads retain their 64-bit offsets.

## Publication and reads

`begin(STREAM)` publishes an empty file. `append` accepts up to 64 KiB and
writes unreferenced frames. `sync` publishes the accepted prefix after two
ordered backend barriers. `release` discards an unsynced tail; committed
prefixes remain resumable by ID. `finalize` marks the file complete.

`begin(ATOMIC)` creates a private upload with an expected length and SHA-256.
`sync` persists its upload offset and hash state without exposing its name.
`finalize` checks length and digest, then publishes the object and replaces
an existing visible name in one transaction. Readers already holding the
old version retain its extent root. The hash checks byte integrity; it does
not authenticate an untrusted model or manifest. An upload can be pending at a
name whose stream is unfinished: the stream still syncs and finalizes, and the
upload replaces it when it finalizes.

`open_read` pins a committed snapshot. `read_at` verifies the requested
4 KiB payload slices and returns at most 64 KiB. `close_read` releases the
snapshot. Tokens expire on remount. Calls on a context are serialized;
contexts and bitmap buffers belong to the caller. There is no heap use
inside the core or service.

The caller supplies two bitmaps, each sized by
`tiku_mfs_bitmap_bytes(block.sectors)`. These and the filesystem context
must outlive the mount. A capture application supplies its input queue
through the memory-tier allocator and sets its own batch and sync policy.
Partial final chunks use copy-on-write; committing many short appends to
one chunk rewrites its earlier bytes. Applications should batch captures.

## Format

All integers are little-endian. CRC32C uses reflected polynomial
`0x82f63b78`, initial value `0xffffffff` and final inversion. Metadata
sectors store their CRC at byte 508 over bytes 0 through 507. Bytes 8
through 23 bind each sector to the caller-supplied 128-bit volume UUID.
The format version is 2 and the feature word is 0. Other versions and
feature words are refused. Version 1 images require export with a version 1
reader and import into a newly formatted volume; there is no in-place upgrade.

The first 1 MiB segment holds two checkpoint banks. Each bank contains a
header, the segment-allocation bitmap rounded up to sectors, and 128
two-sector journal records. A checkpoint writes a zero header and
synchronizes, writes the bitmap and synchronizes, then writes the
checksummed header and synchronizes. Header fields include epoch,
sequence, next object ID, allocator position, bitmap checksum and two
catalog roots. The previous bank remains available during publication.

The catalog has two immutable AVL indexes: object ID to descriptor sector,
and name to visible and private object IDs. Each node occupies one sector,
with checksummed child references, subtree height and visible/private counts.
Insertions, replacements and deletions copy the affected paths and rebalance
before publishing. Names and IDs use logarithmic lookup. Descriptors and
index nodes occupy allocation segments; catalog size does not determine RAM
usage or checkpoint size. Traversals use bounded stacks with room for the
AVL height supported by the maximum volume geometry.

A journal record contains both new catalog roots and a commit sector. The
commit binds the root-record checksum, epoch, sequence, predecessor and
allocator progress. Catalog nodes, descriptors, payload dependencies and the
root record are synchronized before writing the commit; the commit is
synchronized before acknowledging durability. A mount replays a contiguous
journal prefix and stops at its first absent or incomplete commit. The first
subsequent mutation checkpoints into a new epoch before reusing journal slots.

Data occupies 1 MiB allocation segments. A frame has a 512-byte header,
1 through 128 payload sectors and a 512-byte footer. The footer carries
CRC32C for each logical 4 KiB slice; its checksum is bound by the header.
Frames do not cross segment boundaries. A logical chunk contains up to
64 KiB; an object ends with a partial chunk when required.

Each object has a copy-on-write radix index with 16 children per 512-byte
page and at most 12 levels. References carry a sector address and expected
CRC. Index pages bind object ID, level and logical range. Each descriptor stores
an extent root, policy, visibility, length, name, expected digest and the
incremental SHA-256 state. `list_pending` and the administrative service
`UPLOADS` request enumerate interrupted private uploads for resume or deletion.
Listings return names in byte order through a caller-owned cursor.
`list_seek` starts at a byte prefix; private listings count pending IDs
separately. Mutation or remount invalidates an existing cursor with `STALE`.
Mount reads checkpoint bitmaps, bounded journal records and referenced
catalog root pages. It does not enumerate files or traverse extent trees.
Bitmap size depends on volume capacity.

## Space and maintenance

Allocation searches free segments with a rotating cursor. Journal and
checkpoint storage is reserved separately from payload space. Data allocation
preserves a 1 MiB reserve for catalog publication. Beginning a writer also
requires space for its initial catalog paths. A data append that exhausts
usable space can still publish the current writer's completed metadata.
Repeated sync without appended data performs no writes. Exhausted space
and reader slots have explicit error results.

Collection checkpoints the current catalog roots into both recovery banks,
marks catalog, descriptor, extent-index and data segments reachable from
the catalog and pinned readers,
then publishes the resulting bitmap into both banks. Traversal advances
through `collect_step` with an index-node budget. Start and completion also
write bounded checkpoint banks. Collection refuses writers and new readers;
existing readers can read or close their snapshots.

`tiku_mfs_copy_begin/step/abort` relocates a completed object through a
private verified replacement, using a caller-supplied buffer. Each step
copies and synchronizes at most the buffer capacity. The service exposes
these as administrative `COPY_BEGIN`, `COPY_STEP` and `COPY_ABORT` requests
under the requesting client's writer ownership. Run collection after
relocation to reclaim dead segments. Replacement needs capacity for both
versions. Collection does not discard live objects or implement a retention
policy; applications choose deletion and maintenance schedules.

## P4 backend and service

`tiku_p4_mfs_block_init` binds the observed card CID, an explicit sector
extent and a selected 400 kHz through 20 MHz clock. Acquisition identifies
the card, checks CID and capacity, authorizes writes to that extent, then
selects the clock. Release restores the C6 controller resources after
quiescence. Transfers use an aligned 4 KiB SRAM DMA stage and one through
eight sectors; multi-block transfers require automatic-stop completion.
Writes check programming completion and CMD13 status. Optional SD cache
is not enabled.

The driver uses four data lines when SCR advertises support, and one data
line otherwise. Operations are synchronous and use DMA. Identification
runs on each acquired session. A service step holds the SDMMC lease for
one filesystem operation, including its barriers. The node budget limits
collection traversal, not card busy time or checkpoint latency. Capture
buffer sizing, sustained throughput, concurrent radio latency, card power
cycling and energy savings require hardware qualification.

`tiku_media_store_submit/step` owns serialization, client writer/reader
ownership and buffer lifetime. A busy acquisition retains the queued
request for retry. Release happens before request completion is published.
An I/O or restoration failure requires quiescence and recovery; a failed
service is reinitialized after the backend has been recovered. The trusted
caller maps external authorization to the service's permission bits.

A board/application initializes the service with its selected extent, UUID,
bitmaps and backend hooks, submits `MOUNT`, then attaches it with
`tiku_media_vfs_attach`. Boot publishes the providers but does not select,
mount or format a card. `FORMAT` requires an explicit administrative request.
The legacy VFS provider streams directory listings with fixed memory and
offers range reads; creation and recording use the native service API.
Catalog lookup, listing and reader opening acquire a backend session to
read index pages. USB/Wi-Fi applications can export
ordinary file bytes through these APIs; no custom volume is exposed as a
writable PC mass-storage drive.

## Whole-card operations on FireBeetle 2

The P4 build provides `media mount [hz]` and
`media format CID UUID [hz]`. Format replaces the whole card's volume and
partition table; the 32-digit hexadecimal CID must match `sd probe` and
UUID must be a new nonzero 32-digit hexadecimal identity. Mount discovers
identity from checksummed version-2 checkpoint headers without writing.
Neither command runs automatically at boot. The default card clock is
4 MHz; the accepted range is 400 kHz through 20 MHz.

`tiku_media_card_store()` returns the mounted service for applications.
Its two bitmaps occupy an SRAM-tier arena sized to card capacity. Metadata
operations validate the arena before accessing it; a tier reset invalidates
the mount and requires `media mount`. Insufficient SRAM refuses mounting.
The controller and CID are checked on each acquired service operation.

Shell object names omit `/media/`; VFS reads use that prefix. `media begin
NAME` starts a stream. `media begin NAME LENGTH SHA256` starts a private
verified upload. `media append HEX`, `media sync`, `media finish` and
`media release` control that writer. `media uploads` enumerates interrupted
uploads; `media resume ID` resumes their committed prefix and `media abort
ID` deletes them. `media rm NAME` deletes a visible object. `media gc`
reclaims unreachable whole segments. Shell transfers use bounded hexadecimal
windows; capture applications use the native service's binary buffers.

```text
media mount
media begin notes/hello.txt
media append 68656c6c6f0a
media finish
media stat notes/hello.txt
media read notes/hello.txt 0 128
ls /media/notes
cat /media/notes/hello.txt
```

`media info` reports volume identity and object counts. `media ls [prefix]`
lists visible objects, and `media read NAME OFFSET BYTES` returns up to 128
bytes as hex. Keep shell append payloads at 120 bytes or fewer with the
256-character input line. Remount after reboot to reattach `/media`.

## Host images and verification

Build the regular-file image utility:

```sh
cc -std=c99 -O2 -I. tools/tiku_mfs_image.c kernel/fs/tiku_mfs.c \
  kernel/fs/tiku_mfs_copy.c -o /tmp/tiku_mfs_image
/tmp/tiku_mfs_image format /tmp/media.img \
  000102030405060708090a0b0c0d0e0f 67108864
/tmp/tiku_mfs_image list /tmp/media.img 000102030405060708090a0b0c0d0e0f
python3 tools/tiku_mfs_read.py /tmp/media.img 000102030405060708090a0b0c0d0e0f
make -C TikuBench/tests/host/kernel media-fs media-fs-polled media-fs-mutations \
  media-fs-images
```

The C utility also accepts `put NAME INPUT SHA256`, `get NAME OUTPUT`,
`delete NAME`, `copy NAME`, `uploads`, `abort ID` and `collect` after the image and UUID arguments.
Formatting creates a new regular file and refuses an existing path. The core
also refuses a valid existing checkpoint with the requested UUID; a new
format requires a new nonzero UUID. The
Python reader independently decodes the catalog, journal, indexes and
frames; adding `NAME OUTPUT` exports a checked file without modifying the
image. Both exporters refuse an existing output path.

The host suite injects failures at write/barrier boundaries, including
missing, complete and torn current writes. It checks standard SHA-256 and
CRC32C vectors, indexed reads, journal rollover, private-upload recovery,
replacement, pinned readers, reclamation, relocation, full-volume finalization,
service ownership, 1024-file creation and deletion, sorted directory
pagination, bounded mount reads, catalog rotations under interrupted writes,
polled operations on a full volume and sparse SDXC image export with an
independent 128-file decoder check. Mutation tests remove publication and
integrity guards and require assertion failures. These
models assume completed barriers preserve prior sectors; they do not
qualify a physical card's internal flash controller.

## Computer transfers

The P4 USB console and Wi-Fi TCP service provide uploads, downloads and
listing through [the computer transfer tool](../../services/storage/media-transfer.md).

## Microphone recording

The FireBeetle 2 P4 shell includes `mic record NAME SECONDS [rate]` when
`TIKU_MEDIA_FS_ENABLE=1`, `TIKU_P4_SDCARD_ENABLE=1` and the microphone command
are enabled. Mount the card, then run these commands in **TikuOS**:

```text
media mount
mic record audio/microphone-60s.wav 60
media stat audio/microphone-60s.wav
ls /media/audio
```

The default rate is 16000 Hz; supported rates are 8000..39000 Hz. A recording
contains exactly `SECONDS * rate` samples in a mono, signed 16-bit PCM WAV.
One minute at 16 kHz occupies 1,920,044 bytes. The command reports the sample
count, elapsed capture time, peak level, clipped samples and DMA error
counters. Its duration is the requested sample count divided by the nominal
sample rate; the hardware sample clock determines elapsed capture time.

Capture runs synchronously and requires a stopped microphone and an unused
file name. The recorder reserves the complete WAV size in PSRAM, rounded to
four bytes. The driver reserves a DMA ring in high SRAM: 34 KiB with Opus
enabled, 8.5 KiB in the default PCM-only build. It
consumes 4096 startup samples before retaining the recording. The watchdog
is serviced during capture and storage; other shell commands wait until the
recording operation returns.

The microphone stops before SD writes begin. This keeps card write latency
outside the capture interval. A reset or power loss during capture loses the
PSRAM recording. After capture, the recorder writes and commits batches of
at most 64 KiB through the native media service; finalization marks the WAV
complete and records its SHA-256. A storage failure can leave an incomplete
file with the requested name. A capture timeout or DMA overrun/fault creates
no file. The recorder releases its PSRAM buffer and microphone on completion
or capture failure.

Download the completed WAV on the **computer**:

```sh
python3 tools/tiku_media_transfer.py --serial /dev/ttyACM0 get audio/microphone-60s.wav microphone-60s.wav
```

The host tool checks SHA-256 before publishing the local file. The same
`get` command works through the Wi-Fi transport described in
[computer transfers](../../services/storage/media-transfer.md).

```sh
make -C TikuBench/tests/host/kernel media-record
```

The host checks cover both SRAM span orders, WAV header and sample bytes,
startup discard, allocation/start/read failures, DMA loss, refusal to overwrite
and buffer cleanup. Mutation checks require altered WAV lengths, omitted
capture-loss checks and shortened startup discard to fail these checks.

### Compressed microphone recordings

P4 builds with the shell and native SD media include fixed-point Opus 1.6.1.
Set `TIKU_MEDIA_OPUS_ENABLE=0` to omit the encoder. The PCM WAV command
remains available.

Run on **TikuOS**:

```text
media mount 20000000
media off
mic opus audio/microphone-60s.opus 60
media stat audio/microphone-60s.opus
```

`mic opus NAME SECONDS` captures mono 16 kHz PCM and encodes 20 ms frames
at 24 kbit/s CBR, complexity zero. It writes standard Ogg Opus, including
pre-skip, page checksums, end-of-stream and final sample trimming. One
minute occupies 184,805 bytes, including container headers. Playback has
exactly the requested number of samples at the nominal rate. Compression
is lossy; the WAV command retains the captured PCM values.

The recorder reserves encoder state and 120000 bytes of checked scratch
space in SRAM, plus a fixed PSRAM workspace holding a 32 KiB compressed
buffer, a page buffer and PCM frame storage. Memory use does not grow with
duration. The Opus build selects 32 DMA buffers (`TIKU_P4_PDM_BUFFERS`), occupying
34 KiB of high SRAM and holding 1.024 seconds of mono 16 kHz PCM. The codec owns one
shared scratch context; calls run serially in the foreground. The command
consumes 4096 startup samples, then encodes while capture continues. It
checkpoints compressed batches during recording and finalizes after capture
stops. `media off` releases transfer-service buffers before recording.

SD writes must finish before the DMA ring fills. A slow or failing card,
capture timeout, codec error or DMA loss stops the operation and releases
its writer and buffers. An error does not mark the file complete; a
checkpointed prefix may remain under the requested name. A reset loses
the current RAM batch. Record to an unused name and check `result=0` and
`complete=1` before treating a recording as complete.

The command reports mean and maximum encoder wall time per frame in
microseconds, maximum append/checkpoint time, captured sample count,
clipping and DMA errors. These timings include interrupt activity and do
not measure battery energy. Other shell commands wait for recording to
finish.

Download on the **computer**:

```sh
python3 tools/tiku_media_transfer.py --serial /dev/ttyACM0 get audio/microphone-60s.opus microphone-60s.opus
make -C TikuBench/tests/host/kernel media-opus
```

The host test uses the production encoder and recorder with simulated
capture and media. It checks streaming writes, allocation and capture
failures, storage errors and cleanup. An independent system `libopusfile`
installation is required for the Ogg and exact-duration decode checks.
Mutation tests reduce arena alignment and remove startup discard,
capture-loss rejection, writer release and end trimming; each altered
implementation must fail.

## Camera snapshots

FireBeetle 2 P4 builds with `TIKU_DRV_CAM_ENABLE=1`, the shell and native SD
media can save IMX219 camera images as JPEG files. Capture and hardware JPEG
encoding finish in PSRAM before storage begins.

Run on **TikuOS**, using an unused file name:

```text
media mount 20000000
media off
cam id
cam mode 0
cam auto
cam jpeg 85
cam save images/photo.jpg
media stat images/photo.jpg
ls /media/images
```

Mode 0 captures 640x480 RGB565; mode 1 captures 1640x1232 RGB565. `cam auto`
sets exposure and white balance, then retains a processed frame. `cam jpeg`
encodes that frame at quality 1..100 (default 85). It uses 4:2:0 sampling
when both dimensions are multiples of 16, otherwise 4:4:4. Mode 2 captures
RAW10 and cannot be encoded by this JPEG command.

`cam save NAME` writes the most recently encoded JPEG. It neither captures
another frame nor changes the JPEG quality. Names are relative to `/media`.
The command refuses a missing JPEG and an existing visible name. A successful
save reports `result=0`; `media stat` reports `complete=1` and its SHA-256.
The camera command retains its PSRAM workspace for subsequent captures.

`services/storage/tiku_media_save.h` exposes the foreground buffer-save
service to applications. It hashes the immutable caller-owned buffer,
creates a private atomic upload, appends and checkpoints batches of at most
64 KiB, then publishes the name after length and SHA-256 verification.
An interrupted save leaves a private upload or a complete verified file.
Publication can commit before an I/O error is reported, so inspect
`media stat NAME` and `media uploads` after an error. Remove an unwanted
private upload with `media abort ID`. A storage I/O error can require
remounting or reboot.

Download on the **computer**:

```sh
python3 tools/tiku_media_transfer.py --serial /dev/ttyACM0 get images/photo.jpg photo.jpg
```

The downloader verifies SHA-256 before publishing the local file. After a
board reboot, run `media mount` before reading or downloading stored photos.

```sh
make -C TikuBench/tests/host/kernel media-save
```

The host checks cover exact contents across multiple append batches,
private visibility until completion, digest mismatch, overwrite refusal,
missing media, active writers and failures during begin, append, checkpoint
and finalization, including an error reported after publication. Mutation
checks require weakened publication, length,
overwrite and writer-release guards to fail.

## Versioned name enumeration

`TIKU_MEDIA_NAMES_ENABLE=1` adds a boot-scoped version for visible names and
object bindings. Mount/format and visible publication, finalization or deletion
advance it. Content-only sync preserves it. Versions are distinct across context
initialization within the boot; exhaustion refuses further version changes.
The on-card format is unchanged.

`tiku_mfs_enumerate()` checks an expected version, resolves an inclusive or
exclusive lower-bound name, and returns one object, its zero-based catalog rank
and the validated version in one serialized call. Version zero begins a view.
`TIKU_MEDIA_ENUMERATE` exposes this operation through the service queue with READ
permission. It does not expose a commit-sensitive cursor between seek and fetch.
`TIKU_MEDIA_OPEN_VERSION` validates version, exact name and rank before acquiring
a reader snapshot. With this feature enabled, CLOSE requests remain available
on a failed service so accepted readers can retire without media access.

One service step can perform multiple backend reads. The operation count does
not establish a wall-clock bound for the backend's acquisition and I/O waits.


## Resumable read queries

`TIKU_MEDIA_ASYNC_ENABLE=1` requires namespace versions and adds caller-owned
queries in `tiku_mfs_query.h`. Enumeration retains the mount, catalog sequence
and visible-name version until completion. The caller serializes the filesystem
while the query is active. Supply the requested 512-byte sector once, then
advance a metadata or payload-checksum step. A step checks at most 512 payload
bytes and copies at most one validated 4096-byte slice. Reads retain an existing
snapshot token and accept up to 65536 output bytes. A later error can leave a
validated prefix in output. A completed enumeration can pin its checked object
without rereading metadata.

`services/storage/tiku_media_async.h` drives ENUMERATE, OPEN_VERSION, READ_AT
and CLOSE through the shared FIFO using a caller-provided polled transport.
An active query excludes synchronous execution and permits enqueue. Transport
release precedes result publication and snapshot acquisition. Cancellation
retains request storage until close succeeds. Unsupported heads remain queued
for their existing owner; the read worker does not execute writes or maintenance.
On S31, `tiku_media_card_read_size/init/step/idle/cancel` bind this worker to
CID-bound SD sessions in caller storage. Mount uses the synchronous API; the
polled write operations have their own binding (see
[Polled checkpoints and file mutations](#polled-checkpoints-and-file-mutations)).
The media format does not depend on the option.

## File rename

`tiku_mfs_rename()` changes one completed visible file's relative path in one
catalog publication. The caller supplies its object ID, expected source name
and unused destination. An existing destination, a file/directory prefix
conflict or a pending replacement returns `TIKU_MFS_BUSY`. A source ID/name
mismatch returns `TIKU_MFS_STALE`; a missing ID returns `TIKU_MFS_NOENT`.
The object ID, extent root and payload digest remain unchanged. Existing readers
retain their snapshots. Successful publication invalidates listing cursors and,
when enabled, advances the visible namespace version. Recovery selects either
the previous catalog roots or the renamed roots through the existing journal.

`TIKU_MEDIA_RENAME` queues the operation with WRITE permission. The request's
`id` and `name` identify the expected source; `buffer` borrows the terminated
destination path until completion. The synchronous store owner executes it in
one call; the polled mutation owner advances it across sector operations. The
read owner leaves write requests queued for a mutation owner. Directory subtrees,
empty directories and overwrite confirmation are not part of this operation.

## Polled checkpoints and file mutations

`TIKU_MEDIA_ASYNC_ENABLE=1` enables caller-owned checkpoint and mutation
state. `tiku_mfs_checkpoint.h` publishes one bitmap sector or barrier per
step. `tiku_mfs_mutation.h` renames or deletes one completed visible file
matching its ID and source path. Rename refuses occupied destinations and
file/directory-prefix conflicts. Both operations refuse active writers and
pending replacements at the source. Snapshot readers retain their contents.

`tiku_mfs_mutation_rename_over_begin()` renames a completed file onto a name
whose visible file has the caller's expected ID, and removes that file's ID in
the same publication. A different visible ID, or none, returns
`TIKU_MFS_STALE`; an upload pending at the destination returns
`TIKU_MFS_BUSY`; a directory at either end is refused. After a cut, recovery
shows the old destination with the source still present, or the moved file
alone. `tiku_mfs_mutation_discard_begin()` removes an unfinished object: an
atomic upload pending at its name, whose visible file stays, or a stream that
was never finalized. A completed file returns `TIKU_MFS_STALE`. Neither
operation changes the on-disk format.

Mutation traversal and AVL rotations issue one sector request at a time.
Allocation examines at most 64 segment bits per step. Checkpoint rollover,
root records and commit barriers use the same sector protocol. The caller
performs the requested read, write or barrier and supplies its result after
retiring the borrowed sector. Core progression does not call a block provider.
The caller serializes the filesystem through completion or cancellation.

An operation that runs out of space returns `TIKU_MFS_SPACE` and publishes
nothing. The mount stays usable: an open writer can finalize the prefix it
has, and collection reclaims the whole segments the operation had filled. An
I/O error, a corrupt sector or a cancellation after allocation began freezes
the mount until remount. Once a commit reaches the medium, cancellation cannot
undo it. Transport ownership must retire before cancellation releases caller
memory. Recovery selects the old or new transaction using the existing on-disk
format.

`services/storage/tiku_media_checkpoint.h` owns queued CHECKPOINT requests.
`services/storage/tiku_media_mutation.h` owns the writer requests BEGIN,
RESUME, APPEND, SYNC, FINALIZE and RELEASE, and the file requests RENAME,
DELETE_VERSION, REPLACE, DISCARD and RENAME_OVER. RENAME_OVER borrows the
destination in `buffer` and takes the expected destination ID in `offset`.
Each service step invokes at most one transport callback. Other clients may enqueue
while an owner runs; synchronous queue stepping is excluded. DELETE_VERSION
requires WRITE permission and checks both the expected ID and source path.
The existing DELETE operation retains its ID-only semantics.

The S31 card mutation binding verifies the configured CID and extent, then
explicitly enables writes. CMD24 payloads advance in 64-byte SPI batches;
programming and CMD13 status checks are polled. Cancellation after a data token
retains the input while programming completes. Failed programming powers the
card off for 20 ms before releasing its pins. These interfaces do not mount,
format or select a different card on behalf of a caller.

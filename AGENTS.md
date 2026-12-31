# AGENTS.md

Rules for anyone, person or agent, changing this tree.  `README.md` says
what TikuOS is and how it is built; this file says how work lands.
A directory's `AGENTS.md` (listed at the end) says how that subsystem
works; read it before changing files there.

## Source ownership

- `kernel/`: CPU policy, memory, processes, scheduler, timers, VFS, file
  store, threads, driver registry.  Core files must not include or call
  `shell/`, `basic/`, `services/` or the applications overlay; `make lint`
  (`tools/check_kernel_dependencies.py`) refuses an include or a symbol
  reference that does.
- `services/`: console framing, links, USB device classes, the init table.
- `compat/posix/`: the POSIX library, POSIX calls answered by the VFS, the
  stores, the kernel clock and kernel threads, for programs written for
  POSIX.  It sits above the kernel: `kernel/`, `hal/` and `arch/` include
  nothing from it, and `make lint` refuses an include that does.
- `shell/` and `basic/`: the shell with its commands; the interpreter with
  its native modules.
- `boot/` and `main.c` choose the components and assemble the VFS
  (`tiku_boot_vfs_init()`); providers hand their nodes to the core tree.
- `hal/`, `interfaces/`, `arch/<family>/`: hardware contracts and ports.
  Eight arch files still include shell I/O headers (listed in
  `shell/AGENTS.md`); do not add a ninth.  `interfaces/radio/` reaches the
  radio through `hal/tiku_ieee154_hal.h` only; `make lint` refuses an
  `arch/` include there.
- Feature work the mainline must not carry lives in an overlay repository
  cloned into the tree (`experiment/`, gitignored) and hooks in through
  `-include experiment/experiment.mk` and `TIKU_EXP_*` macros only.  With
  the overlay absent the build must be byte-identical to a tree that never
  had it.

## Build, test, lint

```bash
make MCU=<mcu> [TIKU_SHELL_ENABLE=1 TIKU_SHELL_BASIC_ENABLE=1 ...]
make flash MCU=<mcu> ...
make lint                      # comment style, durable placement, dependencies
make -C TikuBench/tests/host run # host suites: kernel, sanitizers, port-check
cd TikuBench && python -m tikubench run <suite> --board <board> --flash
cd TikuBench && python -m tikubench all --board <board> --flash
```

- `main.elf` is one shared file across MCUs: `rm -rf build/<mcu> main.elf`
  before comparing sizes or switching targets.  The flag-change guard wipes
  a build directory when make variables change; flags set in the
  environment are not seen.
- A new file is untracked until staged, and the linters only open tracked
  files: lint after staging.
- With more than one J-Link attached, pass `TIKUBENCH_JLINK_SN=<serial>`
  and let the runner pick the console port; a SEGGER tool run without
  `-USB <serial>` opens a chooser dialog and blocks.  Flash or open a board
  port only when asked to, and never while another process (another agent,
  the desktop test suite) holds the ports.
- A passing new test proves nothing until it has been seen to fail on the
  input it guards.

## Comments

`comment-style.md` is the contract.  Comments are written for a reader who
has only the code: what it does, returns and requires; no comparison with
a design the code does not use, no narration of the debugging path, no
"for now", no metaphor.  Check every "every", "all", "only" and "never"
against the code.  `make lint` enforces the mechanical rules only.

`prose-style.md` is the contract for Markdown: `README.md`, every
`AGENTS.md`, the port READMEs and the contracts.  Prose states what the
system is and does, in the project's voice, with every command, path and
claim checked against the code; its Banned table lists the words of
reassurance, praise and hedging it leaves out.  `make lint` matches them.

## No heap in the kernel

The kernel and its services call no allocator, and none is added to them:
`kernel/memory` has arenas and pools, and the C library's `_sbrk()` refuses.
A program written for POSIX that needs `malloc` selects `compat/posix`'s
heap group (`TIKU_POSIX_HEAP=1`) and gives it memory it holds from the
kernel (`tiku_posix_heap_memory()`); the allocator is that program's.
Operating-system state stays out of that heap.  `compat/posix/AGENTS.md`
has the group.

## Durable data

Never write a raw `__attribute__((section(".persistent")))` outside
`kernel/memory/`.  Use `TIKU_DURABLE` (survives a power cycle, budgeted),
`TIKU_RETAINED` (survives a warm reset), `TIKU_FRAM_SPILL` (MSP430
capacity only); small durable scalars use `TIKU_PERSIST_CELL` and the cell
API.  Writes to `TIKU_DURABLE` data sit inside
`tiku_mpu_unlock_nvm()`/`lock_nvm()`; an unbracketed write is dropped on
MSP430 and faults on the Cortex-M ports.  `kernel/memory/AGENTS.md` has the
per-platform semantics and the NVM region layout.

## Commits

- One commit per capability, not per session.  Subject `Area: what changed`
  (`Shell`, `VFS`, `BASIC`, `Nordic Port`, `TikuBench`, `Docs` ...), at most
  72 characters; body at most three `- ` bullets in plain English: what
  changed, why, how it was checked.  No milestone markers, no metaphor, no
  tool or assistant trailers.  `hygiene/commit-style.md` has the examples;
  `sh hygiene/install_hooks.sh` (once per clone) installs the `commit-msg`
  hook in every nested repository, and it refuses a message or an author
  that does not fit.  Do not use `--no-verify`.
- Commit as the repository's configured identity with plain `git commit`;
  no `-c user.email=` override.
- Before `git commit`, present the subject, author and body and wait for
  approval.  An approval commits and pushes together unless the user asks
  not to push.  Check `git branch -r --contains` before amending.
- Each nested checkout (`TikuBench/`, `tikukits/`, `tinymcp/`,
  `applications/`, `drivers/`, `experiment/`) is its own repository: commit
  inside it.
  Changes that span repositories are pushed together.
- Never committed: the gitignored local directories (`kintsugi/`,
  `experiment/`, `temp/`, `setup-guides/`), board captures and ledgers.

## Bugs

- File a GitHub issue before fixing a reproduced defect in existing
  committed code (`gh issue create`), in the repository that holds it.
  Name the affected revision, the failing input and the faulty code.
- Defects introduced by the current unfinished implementation are fixed
  and tested locally. Do not open GitHub issues for bugs in that
  uncommitted work, its new tests or its integration. Keep regression
  inputs and qualification evidence with the work.
- When new work exposes a suspected defect in existing code, reproduce it
  against the committed revision before filing an issue.
- A fix comes with a test seen failing on the input it guards. For a
  committed-code defect, close its issue after the fix is pushed, with a
  comment naming the commits and checks. Close an issue opened only for
  unfinished development with that explanation; do not claim a published
  fix.
- A finding that the code's documented contract or a build-time check
  rules out is not a bug; an issue opened for one is closed with that
  reason.

## Where to read next

| Working on | Read |
|------------|------|
| shared arithmetic and its vector providers | `kernel/compute/AGENTS.md` |
| int8 dense, convolution, depthwise, pooling, sums and softmax | `kernel/compute/nn/AGENTS.md` |
| the VFS, nodes, watch, rules, persist cells | `kernel/vfs/AGENTS.md` |
| memory tiers, NVM region, `/data`, layout knobs, the medium descriptor | `kernel/memory/AGENTS.md` |
| worker threads, the worker contract, a second core and its pause | `kernel/threads/AGENTS.md` |
| database tables in place on NVM, the media descriptor | `kernel/db/AGENTS.md` |
| hashes, ciphers, keys, random bytes, the crypto engines | `kernel/crypto/AGENTS.md` |
| the console line, frames and channels | `services/console/AGENTS.md` |
| message links over the console, IP or BLE | `services/link/AGENTS.md` |
| the microphone as /dev/mic, the speaker as /dev/speaker, the Opus encoder | `services/audio/AGENTS.md` |
| peers: a board's other processors and their endpoints | `services/peer/AGENTS.md` |
| the FRAM mailbox two processors share | `services/mailbox/AGENTS.md` |
| tinymcp, the board as an MCP server | `services/tinymcp/AGENTS.md` |
| the shell, a new command, an I/O backend | `shell/AGENTS.md` |
| BASIC, modules, the module layout | `basic/AGENTS.md` |
| drivers and the driver registry | `drivers.md`, `drivers/README.md` |
| the ESP32-C61 radios | `drivers/wifi/esp/README.md` |
| tests, suites, the board runner | `TikuBench/docs/RUNNER.md` |
| POSIX calls for programs written for POSIX | `compat/posix/AGENTS.md` |
| the desktop and board GUI | `applications/README.md` |

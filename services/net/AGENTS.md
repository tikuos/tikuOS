# services/net/

Single-owner network transport manager, shared SNTP client, managed SLIP
adapter and `/sys/net` service VFS mounts. Built with `TIKU_NET_MGR_ENABLE=1`
alongside `TIKU_KIT_NET_ENABLE=1`.

## Files

```text
tiku_net_mgr.h/.c   transport registry (up to 4 transports), staged/committed
                    per-transport IPv4 config, link switching, DHCP T1/T2/expiry
tiku_net_ntp.h/.c   shared async SNTP state machine and RTC commit tracking
tiku_net_slip.h/.c  SLIP transport over the console 0x40 channel and counters
tiku_net_vfs.h/.c   /sys/net mounted subtrees and kernel ops hook binding
```

## Ownership and mount lifecycle

- Kernel static nodes in `kernel/vfs/tree/tiku_vfs_tree_net.c` and
  `tiku_vfs_tree_wifi.c` stay inside `kernel/` and include nothing from
  `services/` or `shell/`. `tiku_net_vfs_mount()` binds callbacks through
  `kernel/vfs/tree/tiku_vfs_tree_net_ops.h`.
- `boot/tiku_boot_vfs.c` calls `tiku_net_vfs_mount()` inside `assemble()` after
  `tiku_vfs_tree_init()` succeeds, so both initial boot and
  `tiku_boot_vfs_restore()` re-attach the live manager namespace without
  restarting hardware, timers or active links.
- `TIKU_VFS_NET_MOUNTS` reserves 16 slots in `TIKU_VFS_MOUNT_MAX` when
  `TIKU_NET_MGR_ENABLE=1`, and 0 otherwise.

## Teardown on link switch

Switching `/sys/net/active` validates the target before disturbing the active
link, closes the old link generation, aborts SNTP and DNS, flushes the DNS
cache, stops and releases DHCP, resets the old adapter (or calls
`tiku_kits_net_tcp_link_down()`), clears the effective IPv4 tuple and link
pointer, waits for the old adapter to stop before starting the new transport,
and discards late completions from prior link generations.

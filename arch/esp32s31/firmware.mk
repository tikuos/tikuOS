# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# firmware.mk - ESP32-S31 sources of the standard build (main.c).
#
# SPDX-License-Identifier: Apache-2.0

ASM_SRCS += arch/esp32s31/tiku_crt_arch.S
SRCS += $(addprefix arch/esp32s31/,tiku_runtime_arch.c tiku_clock_arch.c \
    tiku_cpu_services.c tiku_watchdog_arch.c tiku_psram_arch.c tiku_mem_arch.c \
    tiku_mpu_arch.c tiku_storage_arch.c tiku_storage_io.c tiku_trng_arch.c tiku_region_arch.c \
    tiku_image_desc.c tiku_thread_sample.c tiku_i2c_arch.c tiku_spi_arch.c)
SRCS += kernel/threads/tiku_thread.c
SRCS += kernel/vfs/tree/tiku_vfs_tree_random.c
# TIKU_MEDIA_FS_ENABLE=1 adds the media filesystem on the Korvo-1's SD card
# over SPI2 (tiku_sdcard_arch.c); the other boards have no card slot.
ifeq ($(TIKU_MEDIA_FS_ENABLE),1)
ifneq ($(BOARD),esp32s31_korvo1)
$(error TIKU_MEDIA_FS_ENABLE=1 needs the Korvo-1's card slot: BOARD=esp32s31_korvo1)
endif
CFLAGS += -DTIKU_MEDIA_FS_ENABLE=1 -DTIKU_S31_SDCARD_ENABLE=1
SRCS += kernel/fs/tiku_mfs.c kernel/fs/tiku_mfs_copy.c \
    arch/esp32s31/tiku_sdcard_arch.c arch/esp32s31/tiku_mfs_block_arch.c \
    $(addprefix services/storage/tiku_media_,store.c vfs.c card.c transfer.c \
    transfer_server.c)
ifeq ($(TIKU_SHELL_ENABLE),1)
SRCS += shell/commands/tiku_shell_cmd_media.c
endif
endif
# S31_SERVICES_TEST=1 adds the durable-guard and warm-reset probe that
# tools/esp32s31_flash.py --services-test requires.
ifeq ($(S31_SERVICES_TEST),1)
CFLAGS += -DTIKU_S31_SERVICES_TEST=1
SRCS += TikuBench/tests/esp32s31/test_services.c
endif
# The Wi-Fi driver (drivers/wifi/esp/s31/build.mk) keeps its saved profile in
# the settings records at 0xffe000, and brings its own _sbrk(), abort() and
# __assert_func() in place of tiku_libc_heap.c's.
ifneq ($(TIKU_DRV_WIFI_ESP_ENABLE),1)
SRCS += arch/esp32s31/tiku_libc_heap.c
else
SRCS += arch/esp32s31/tiku_settings_arch.c arch/esp32s31/tiku_settings_io.c
# IPv4 over the radio: a joined station takes a DHCP lease, an access point
# serves them (boot/tiku_boot_s31_net.c).
ifeq ($(TIKU_KIT_NET_ENABLE):$(TIKU_KITS_NET_WIFI_ENABLE),1:1)
ifneq ($(TIKU_KITS_NET_DHCP_ENABLE),1)
$(error IPv4 over the S31's Wi-Fi needs TIKU_KITS_NET_DHCP_ENABLE=1)
endif
SRCS += boot/tiku_boot_s31_net.c tikukits/net/ipv4/tiku_kits_net_dhcps.c
endif
endif

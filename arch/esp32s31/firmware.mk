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
# CPU1 runs worker threads (TIKU_CPU_CORES=2, the default); storage writes
# and clock changes hold it still (tiku_cpu_cores_pause()).  TIKU_CPU_CORES=1
# builds the CPU0-only image.
TIKU_CPU_CORES ?= 2
ifeq ($(TIKU_CPU_CORES),2)
CFLAGS += -DTIKU_CPU_CORES=2
ifeq ($(strip $(TIKU_THREADS_MAX)),)
TIKU_THREADS_MAX := 16
CFLAGS += -DTIKU_THREADS_MAX=$(TIKU_THREADS_MAX)
endif
SRCS += hal/tiku_cpu_cores.c arch/esp32s31/tiku_cpu_cores_arch.c \
    kernel/threads/tiku_thread_online.c
else ifneq ($(filter-out 1,$(TIKU_CPU_CORES)),)
$(error TIKU_CPU_CORES must be 1 or 2 on the ESP32-S31)
endif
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
# An application (TIKU_APPLICATION_MANIFEST; the Makefile sets S31_APPLICATION)
# may claim 48 GPIO pads and gets the compiler's stack-usage files; its
# manifest alone reads S31_UI_LTO.  S31_GUI_KITS names a separate checkout of
# the applications overlay's kits.
ifneq ($(S31_APPLICATION),)
CFLAGS += -DTIKU_GPIO_CLAIM_LIMIT=48 -fstack-usage
else ifeq ($(S31_UI_LTO),1)
$(error S31_UI_LTO is read by an application manifest: TIKU_APPLICATION_MANIFEST=)
endif
ifdef S31_GUI_KITS
APPL_SRCS := $(patsubst applications/kits/%,$(S31_GUI_KITS)/%,$(APPL_SRCS))
APPL_CFLAGS := $(subst -Iapplications/kits/,-I$(S31_GUI_KITS)/,$(APPL_CFLAGS))
endif
# S31_MIC=1: the Korvo-1's microphones as /dev/mic and /sys/audio/mic, over
# I2S0 and the ES8389.
S31_MIC ?= 0
ifeq ($(filter $(S31_MIC),0 1),)
$(error S31_MIC must be 0 or 1)
endif
ifeq ($(S31_MIC),1)
ifneq ($(BOARD),esp32s31_korvo1)
$(error S31_MIC=1 drives the Korvo-1's ES8389 microphones: BOARD=esp32s31_korvo1)
endif
ifeq ($(wildcard drivers/audio/es8389/tiku_drv_audio_es8389.c),)
$(error S31_MIC=1 requires the optional drivers/audio/es8389 checkout)
endif
CFLAGS += -DTIKU_MIC_ENABLE=1
SRCS += arch/esp32s31/tiku_audio_arch.c drivers/audio/es8389/tiku_drv_audio_es8389.c \
    services/audio/tiku_mic.c services/audio/tiku_mic_vfs.c services/audio/tiku_mic_s31.c \
    services/audio/tiku_audio_vfs.c
endif
# compat/posix: POSIX calls answered by the kernel's services, for programs
# written for POSIX.  Off unless TIKU_POSIX_ENABLE=1, on the command line or
# in an application manifest.
ifeq ($(TIKU_POSIX_ENABLE),1)
include compat/posix/posix.mk
SRCS += $(POSIX_SRCS)
CFLAGS += $(POSIX_FLAGS)
ifeq ($(TIKU_POSIX_MEDIA),1)
ifneq ($(TIKU_MEDIA_FS_ENABLE),1)
$(error TIKU_POSIX_MEDIA=1 reads the card through the media store: TIKU_MEDIA_FS_ENABLE=1)
endif
CFLAGS += -DTIKU_S31_SD_ASYNC_ENABLE=1
LDFLAGS += -Wl,-u,tiku_media_card_mutation_size,-u,tiku_media_card_mutation_init,-u,tiku_media_card_mutation_step,-u,tiku_media_card_mutation_idle,-u,tiku_media_card_mutation_cancel,-u,tiku_media_checkpoint_step,-u,tiku_media_checkpoint_cancel
LDFLAGS += -Wl,-u,tiku_s31_sd_open_begin,-u,tiku_s31_sd_read_begin,-u,tiku_s31_sd_clock_begin,-u,tiku_s31_sd_poll,-u,tiku_s31_sd_cancel,-u,tiku_s31_mfs_async_acquire,-u,tiku_s31_mfs_async_read,-u,tiku_s31_mfs_async_poll,-u,tiku_s31_mfs_async_close
endif
ifeq ($(TIKU_POSIX_STORE),1)
# The store group publishes with the polled sector writes.
CFLAGS += -DTIKU_S31_STORAGE_ASYNC_ENABLE=1
SRCS += arch/esp32s31/tiku_storage_async_io.c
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
SRCS += tikukits/net/ipv4/tiku_kits_net_dhcps.c
ifneq ($(TIKU_NET_MGR_ENABLE),1)
SRCS += boot/tiku_boot_s31_net.c
endif
endif
endif

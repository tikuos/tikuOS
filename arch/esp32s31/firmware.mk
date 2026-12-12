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

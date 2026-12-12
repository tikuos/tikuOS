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
    tiku_image_desc.c tiku_libc_heap.c tiku_thread_sample.c tiku_i2c_arch.c \
    tiku_spi_arch.c)
SRCS += kernel/threads/tiku_thread.c
SRCS += kernel/vfs/tree/tiku_vfs_tree_random.c

# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# sources.mk - The compute service's sources, relative to the repository root.
#
# SPDX-License-Identifier: Apache-2.0

# The Helium provider is in every build and compiles to nothing when the
# compiler's target has no integer MVE.  The ESP32-P4's follows
# TIKU_COMPUTE_P4_REV, a silicon revision the compiler cannot know.
TIKU_COMPUTE_TRACE ?= 0
TIKU_COMPUTE_SRCS := kernel/compute/tiku_compute.c \
    kernel/compute/tiku_compute_blend.c kernel/compute/tiku_compute_ref.c \
    kernel/compute/tiku_compute_calls.c \
    arch/common/compute/tiku_compute_mve.c \
    arch/common/compute/tiku_compute_mve_u8.c \
    kernel/compute/nn/tiku_nn_dense.c kernel/compute/nn/tiku_nn_conv.c \
    kernel/compute/nn/tiku_nn_depthwise.c kernel/compute/nn/tiku_nn_window.c \
    kernel/compute/nn/tiku_nn_add.c kernel/compute/nn/tiku_nn_softmax.c
TIKU_COMPUTE_FLAGS := -DTIKU_COMPUTE_TRACE=$(TIKU_COMPUTE_TRACE)
ifneq ($(TIKU_COMPUTE_P4_REV),)
ifneq ($(TIKU_PLATFORM),esp32p4)
$(error TIKU_COMPUTE_P4_REV requires the ESP32-P4 firmware platform)
endif
ifneq ($(TIKU_COMPUTE_P4_REV),1)
$(error TIKU_COMPUTE_P4_REV must be 1, for v1.x silicon)
endif
TIKU_COMPUTE_SRCS += arch/esp32p4/compute/tiku_compute_p4.c
TIKU_COMPUTE_FLAGS += -DTIKU_COMPUTE_P4_REV=1
endif

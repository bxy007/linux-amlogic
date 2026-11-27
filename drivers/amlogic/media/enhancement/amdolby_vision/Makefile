#
# Makefile for amdolby_vision
#

obj-$(CONFIG_AMLOGIC_MEDIA_ENHANCEMENT_DOLBYVISION) += amdolby_vision.o
ifeq ($(CONFIG_ARM64),y)
ifeq ($(CONFIG_KERNEL_MODE_NEON),y)
obj-$(CONFIG_AMLOGIC_MEDIA_ENHANCEMENT_DOLBYVISION) += dv_hdr10_l1_neon.o
CFLAGS_dv_hdr10_l1_neon.o += -ffreestanding
CFLAGS_REMOVE_dv_hdr10_l1_neon.o += -mgeneral-regs-only
endif
endif

obj-$(CONFIG_AMLOGIC_DV5_COMPAT_SHIM) += dv_compat_shim.o
CFLAGS_dv_compat_shim.o += -fno-stack-protector



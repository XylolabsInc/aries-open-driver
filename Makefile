# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
# Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
# Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-21.

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

obj-m := aries_open.o
aries_open-objs := aries_main.o aries_pci.o aries_dma.o aries_mm.o aries_core.o aries_hwmon.o aries_cdev.o

ccflags-y += -Wall

MOD_DIR := $(or $(M),$(PWD))
ifneq ($(wildcard $(MOD_DIR)/.git),)
	GIT_REV := $(shell git -C $(MOD_DIR) rev-parse --short=8 HEAD 2>/dev/null)
	ifneq ($(GIT_REV),)
		ccflags-y += -DARIES_OPEN_GIT_COMMIT_ID=0x$(GIT_REV)
	endif
endif

ifeq ($(KERNELRELEASE),)
all: modules

modules:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

modules_install:
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install

install:
	sudo ./install.sh

uninstall:
	sudo ./install.sh --uninstall

status:
	./install.sh --status

test:
	bash tests/install-status.sh

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

.PHONY: all modules modules_install install uninstall status test clean
endif

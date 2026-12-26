SHELL:=/bin/bash
IB:=
CONFIG_USE_APK:=y
TOPDIR:=$(CURDIR)/ib
STAGING_DIR_HOST:=$(TOPDIR)/staging_dir/host
XARGS:=xargs -r
TARGET_DIR:=$(CURDIR)/userland
include $(TOPDIR)/include/rootfs.mk
all:
	$(call prepare_rootfs,$(TARGET_DIR),,)

SHELL := /bin/bash

REPO_ROOT := $(CURDIR)
OUT_DIR := $(REPO_ROOT)/out
BUILD_DIR := $(OUT_DIR)/build
ROOTFS_DIR := $(REPO_ROOT)/minirootfs
ROOTFS_SYSTEM_BIN := $(ROOTFS_DIR)/system/bin
SRC_DIR := $(REPO_ROOT)/minirootfs-src
PREBUILT_DIR := $(REPO_ROOT)/prebuilt
KCONFIG_FILE := $(REPO_ROOT)/Kconfig
CONFIG_FILE := $(REPO_ROOT)/.config
CONFIG_DIR := $(REPO_ROOT)/include/config
GENERATED_DIR := $(REPO_ROOT)/include/generated
AUTO_CONF := $(CONFIG_DIR)/auto.conf
AUTOCONF_H := $(GENERATED_DIR)/autoconf.h
PYTHON ?= python3
CXX ?= arm-linux-gnueabihf-g++
CPPFLAGS += -I$(REPO_ROOT)/include
CXXFLAGS ?= -static -Os -s -fno-exceptions -fno-rtti
LDFLAGS ?=
MAGISKBOOT ?= /mnt/d/AllToolBox1.3.5-NoND03/bin/magiskboot.exe
Q ?= @
quiet_cmd_cxx = CXX     $@
      cmd_cxx = $(CXX) $(CPPFLAGS) $(CXXFLAGS) -o $@ $<
quiet_cmd_install = INSTALL $@
      cmd_install = install -m $(2) $(1) $@
quiet_cmd_genconfig = GEN     .config
      cmd_genconfig = $(PYTHON) $(REPO_ROOT)/scripts/kconfig/conf.py --$(1) $(KCONFIG_FILE) $(CONFIG_FILE) $(AUTO_CONF) $(AUTOCONF_H)
quiet_cmd_pack = PACK    $@
      cmd_pack = $(MAGISKBOOT) compress=gzip $< $@
quiet_cmd_repack = REPACK  $@
      cmd_repack = cd $(OUT_DIR)/boot-repack-work && $(MAGISKBOOT) repack ./boot.img ./new-boot.img

skip_config_goals := clean distclean defconfig olddefconfig menuconfig help
ifneq ($(filter $(skip_config_goals),$(MAKECMDGOALS)),)
SKIP_AUTO_CONF := y
endif

ifeq ($(SKIP_AUTO_CONF),)
-include $(AUTO_CONF)
endif

strip_quotes = $(patsubst "%",%,$(1))

INIT_BIN := $(BUILD_DIR)/init
SU_BIN := $(BUILD_DIR)/su
WCNSS_BIN := $(BUILD_DIR)/wcnss-bootstrap
COLOR_BIN := $(BUILD_DIR)/color
FBCON_BIN := $(BUILD_DIR)/onux-fbcon
AUDIO_INIT_BIN := $(BUILD_DIR)/onux-audio-init
ALL_BINS := $(INIT_BIN) $(SU_BIN) $(WCNSS_BIN) $(COLOR_BIN) $(FBCON_BIN) $(AUDIO_INIT_BIN)

.PHONY: all defconfig olddefconfig menuconfig install install-rootfs package-cpio package-boot clean distclean help color

all: $(ALL_BINS)

color: $(COLOR_BIN)

help:
	@echo "Targets:"
	@echo "  make defconfig      - write a fresh default .config"
	@echo "  make olddefconfig   - fill missing config items with defaults"
	@echo "  make menuconfig     - interactively edit .config"
	@echo "  make                - build init, su, and wcnss-bootstrap"
	@echo "  make install        - install binaries into minirootfs and build cpio/img"
	@echo "  make clean          - remove build outputs but keep .config"
	@echo "  make distclean      - clean plus remove generated config state"

defconfig:
	@printf "  %-7s %s\n" "GEN" ".config"
	$(Q)$(call cmd_genconfig,defconfig)

olddefconfig:
	@printf "  %-7s %s\n" "GEN" ".config"
	$(Q)$(call cmd_genconfig,olddefconfig)

menuconfig:
	$(PYTHON) $(REPO_ROOT)/scripts/kconfig/mconf.py $(KCONFIG_FILE) $(CONFIG_FILE) $(AUTO_CONF) $(AUTOCONF_H)

$(CONFIG_FILE): $(KCONFIG_FILE) $(REPO_ROOT)/scripts/kconfig/conf.py $(REPO_ROOT)/scripts/kconfig/kconfiglib.py
	@printf "  %-7s %s\n" "GEN" ".config"
	$(Q)$(call cmd_genconfig,olddefconfig)

$(AUTO_CONF) $(AUTOCONF_H): $(CONFIG_FILE) $(KCONFIG_FILE) $(REPO_ROOT)/scripts/kconfig/conf.py $(REPO_ROOT)/scripts/kconfig/kconfiglib.py
	@printf "  %-7s %s\n" "GEN" "include/config/auto.conf"
	$(Q)$(call cmd_genconfig,sync)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(INIT_BIN): $(SRC_DIR)/init.cpp $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

$(SU_BIN): $(SRC_DIR)/su.cpp $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

$(WCNSS_BIN): $(SRC_DIR)/wcnss-bootstrap.cpp $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

$(COLOR_BIN): $(SRC_DIR)/color.cpp $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

$(FBCON_BIN): $(SRC_DIR)/onux-fbcon.cpp $(SRC_DIR)/font_8x16.h $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

$(AUDIO_INIT_BIN): $(SRC_DIR)/onux-audio-init.cpp $(AUTOCONF_H) | $(BUILD_DIR)
	@printf "  %-7s %s\n" "CXX" "$@"
	$(Q)$(cmd_cxx)

install-rootfs: all
	@mkdir -p $(ROOTFS_SYSTEM_BIN) $(ROOTFS_DIR)/system $(ROOTFS_DIR)/service.d
	@rm -rf $(ROOTFS_DIR)/bin
	@rm -f $(ROOTFS_DIR)/sbin/busybox $(ROOTFS_DIR)/sbin/getprop $(ROOTFS_DIR)/sbin/setprop $(ROOTFS_DIR)/sbin/resetprop $(ROOTFS_DIR)/sbin/adbd $(ROOTFS_DIR)/sbin/ueventd $(ROOTFS_DIR)/sbin/su
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/busybox"
	@install -m 0755 $(PREBUILT_DIR)/busybox-armv7-static $(ROOTFS_SYSTEM_BIN)/busybox
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/getprop"
	@install -m 0755 $(PREBUILT_DIR)/getprop $(ROOTFS_SYSTEM_BIN)/getprop
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/setprop"
	@install -m 0755 $(PREBUILT_DIR)/setprop $(ROOTFS_SYSTEM_BIN)/setprop
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/resetprop"
	@install -m 0755 $(PREBUILT_DIR)/resetprop $(ROOTFS_SYSTEM_BIN)/resetprop
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/adbd"
	@install -m 0755 $(PREBUILT_DIR)/ramdisk/sbin/adbd $(ROOTFS_SYSTEM_BIN)/adbd
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/ueventd"
	@install -m 0755 $(PREBUILT_DIR)/ueventd $(ROOTFS_SYSTEM_BIN)/ueventd
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_DIR)/ueventd.rc"
	@install -m 0644 $(PREBUILT_DIR)/ramdisk/ueventd.rc $(ROOTFS_DIR)/ueventd.rc
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_DIR)/init"
	@install -m 0755 $(INIT_BIN) $(ROOTFS_DIR)/init
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/wcnss-bootstrap"
	@install -m 0755 $(WCNSS_BIN) $(ROOTFS_SYSTEM_BIN)/wcnss-bootstrap
	@printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/color"
	@install -m 0755 $(COLOR_BIN) $(ROOTFS_SYSTEM_BIN)/color
	@if [ "$(CONFIG_TTY)" = "y" ]; then \
		printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/onux-fbcon"; \
		install -m 0755 $(FBCON_BIN) $(ROOTFS_SYSTEM_BIN)/onux-fbcon; \
	else \
		rm -f $(ROOTFS_SYSTEM_BIN)/onux-fbcon; \
	fi
	@if [ "$(CONFIG_AUDIO_INIT)" = "y" ]; then \
		printf "  %-7s %s\n" "INSTALL" "$(ROOTFS_SYSTEM_BIN)/onux-audio-init"; \
		install -m 0755 $(AUDIO_INIT_BIN) $(ROOTFS_SYSTEM_BIN)/onux-audio-init; \
	else \
		rm -f $(ROOTFS_SYSTEM_BIN)/onux-audio-init; \
	fi
	@if [ -d "$(PREBUILT_DIR)/audio-firmware" ]; then \
		mkdir -p $(ROOTFS_DIR)/etc/firmware; \
		for f in $(PREBUILT_DIR)/audio-firmware/*.bin; do \
			[ -f "$$f" ] || continue; \
			printf "  %-7s %s\n" "FW" "etc/firmware/$$(basename $$f)"; \
			install -m 0644 "$$f" $(ROOTFS_DIR)/etc/firmware/; \
		done; \
	else \
		echo "  WARN    prebuilt/audio-firmware/ missing, AW driver will fail"; \
	fi
	@if [ "$(CONFIG_SU)" = "y" ]; then \
		install -m 0755 $(SU_BIN) $(ROOTFS_SYSTEM_BIN)/su; \
	else \
		rm -f $(ROOTFS_SYSTEM_BIN)/su; \
	fi

package-cpio: install-rootfs
	@printf "  %-7s %s\n" "PACK" "$(OUT_DIR)/minirootfs-z8a-armv7.cpio.gz"
	@rm -f $(OUT_DIR)/minirootfs-z8a-armv7.cpio $(OUT_DIR)/minirootfs-z8a-armv7.cpio.gz
	@mkdir -p $(OUT_DIR)
	@cd $(ROOTFS_DIR) && find . -print | LC_ALL=C sort | cpio -o -H newc > $(OUT_DIR)/minirootfs-z8a-armv7.cpio
	@gzip -n -9 -c $(OUT_DIR)/minirootfs-z8a-armv7.cpio > $(OUT_DIR)/minirootfs-z8a-armv7.cpio.gz

package-boot: package-cpio
	@printf "  %-7s %s\n" "REPACK" "$(OUT_DIR)/new-boot.img"
	@rm -rf $(OUT_DIR)/boot-repack-work
	@mkdir -p $(OUT_DIR)/boot-repack-work
	@cp $(PREBUILT_DIR)/boot.img $(OUT_DIR)/boot-repack-work/boot.img
	@cd $(OUT_DIR)/boot-repack-work && $(MAGISKBOOT) unpack -h ./boot.img >/dev/null
	@cp $(OUT_DIR)/minirootfs-z8a-armv7.cpio $(OUT_DIR)/boot-repack-work/ramdisk.cpio
	@cd $(OUT_DIR)/boot-repack-work && $(MAGISKBOOT) repack ./boot.img ./new-boot.img >/dev/null && cp ./new-boot.img ../new-boot.img

install: package-boot

clean:
	@rm -rf $(BUILD_DIR) $(OUT_DIR)/boot-repack-work
	@rm -f $(OUT_DIR)/minirootfs-z8a-armv7.cpio $(OUT_DIR)/minirootfs-z8a-armv7.cpio.gz
	@rm -f $(OUT_DIR)/minirootfs-z8a-armv7_initramfs.cpio.gz $(OUT_DIR)/new-boot.img
	@rm -f $(ROOTFS_DIR)/init $(ROOTFS_SYSTEM_BIN)/su $(ROOTFS_SYSTEM_BIN)/wcnss-bootstrap $(ROOTFS_SYSTEM_BIN)/onux-fbcon $(ROOTFS_SYSTEM_BIN)/onux-audio-init

distclean: clean
	rm -f $(CONFIG_FILE)
	rm -rf $(CONFIG_DIR) $(GENERATED_DIR)

include $(TOPDIR)/rules.mk
PKG_NAME:=sbe1v1k-qsdk
PKG_VERSION:=12.5
PKG_RELEASE:=2
PKG_FLAGS:=nonshared
PKG_BUILD_FLAGS:=no-lto
PKG_BUILD_DEPENDS:=
PKG_EXTMOD_SUBDIRS:=modules/qca-ssdk modules/qca-nss-ppe modules/qca-nss-dp modules/qca-nss-sfe modules/qca-nss-ecm
include $(INCLUDE_DIR)/kernel.mk
include $(INCLUDE_DIR)/package.mk

MROOT:=$(PKG_BUILD_DIR)/modules
PPEDIR:=$(MROOT)/qca-nss-ppe

define KernelPackage/sbe1v1k-qsdk
  SECTION:=kernel
  CATEGORY:=Kernel modules
  SUBMENU:=Network Devices
  TITLE:=SBE1V1K QSDK 12.5 PPE and PPE-DS development drivers
  DEPENDS:=@TARGET_qualcommbe_ipq95xx @IPV6 +kmod-nf-conntrack-netlink +kmod-nf-nat +kmod-swconfig +kmod-sched-core +kmod-br-netfilter
  KCONFIG:=CONFIG_NET_CLS_ACT=y CONFIG_BRIDGE=y CONFIG_VLAN_8021Q=y CONFIG_DEBUG_FS=y
  FILES:=$(MROOT)/qca-ssdk/qca-ssdk.ko \
         $(PPEDIR)/drv/ppe_drv/qca-nss-ppe.ko \
         $(PPEDIR)/drv/ppe_rule/qca-nss-ppe-rule.ko \
         $(MROOT)/qca-nss-dp/qca-nss-dp.ko \
         $(PPEDIR)/drv/ppe_vp/qca-nss-ppe-vp.ko \
         $(PPEDIR)/drv/ppe_ds/qca-nss-ppe-ds.ko \
         $(PPEDIR)/clients/vlan/qca-nss-ppe-vlan.ko \
         $(PPEDIR)/clients/bridge/qca-nss-ppe-bridge-mgr.ko \
         $(MROOT)/qca-nss-sfe/qca-nss-sfe.ko \
         $(MROOT)/qca-nss-ecm/ecm.ko
endef

define KernelPackage/sbe1v1k-qsdk/description
  Experimental SBE1V1K Ethernet and PPE-DS drivers. Load manually from an isolated serial console.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/. $(PKG_BUILD_DIR)/
endef

define Build/Compile
	+LINUX="$(LINUX_DIR)" CROSS_COMPILE="$(KERNEL_CROSS)" \
	 STAGING_DIR="$(STAGING_DIR)" PPE_DS=1 JOBS=3 $(BASH) $(PKG_BUILD_DIR)/build.sh
endef

define Build/InstallDev
	$(INSTALL_DIR) $(1)/usr/include/sbe1v1k-qsdk
	$(CP) $(PPEDIR)/drv/exports/*.h $(PPEDIR)/drv/ppe_ds/exports/*.h $(MROOT)/qca-nss-dp/exports/*.h $(1)/usr/include/sbe1v1k-qsdk/
endef

$(eval $(call KernelPackage,sbe1v1k-qsdk))

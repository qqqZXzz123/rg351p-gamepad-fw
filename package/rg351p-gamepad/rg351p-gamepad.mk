################################################################################
#
# rg351p-gamepad
#
################################################################################

RG351P_GAMEPAD_VERSION = 1.0.0
RG351P_GAMEPAD_SITE = $(BR2_EXTERNAL_RG351P_GAMEPAD_PATH)/package/rg351p-gamepad
RG351P_GAMEPAD_SITE_METHOD = local
RG351P_GAMEPAD_LICENSE = GPL-2.0+

# gamepad_desc.h лежит в дереве уже сгенерированным (tools/gen-gamepad-desc.sh).
# Проверяем в CI, что он совпадает с генератором.

define RG351P_GAMEPAD_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall -Wextra \
		-o $(@D)/rg351p-gamepad $(@D)/rg351p-gamepad.c
endef

define RG351P_GAMEPAD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/rg351p-gamepad \
		$(TARGET_DIR)/usr/bin/rg351p-gamepad
	$(INSTALL) -D -m 0644 $(RG351P_GAMEPAD_PKGDIR)/rg351p-gamepad.conf \
		$(TARGET_DIR)/etc/rg351p-gamepad.conf
	$(INSTALL) -D -m 0755 $(RG351P_GAMEPAD_PKGDIR)/S90rg351p-gamepad \
		$(TARGET_DIR)/etc/init.d/S90rg351p-gamepad
endef

$(eval $(generic-package))

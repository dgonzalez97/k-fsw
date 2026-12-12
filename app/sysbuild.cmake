# Firmware-loader images have no swap footer or image-manager requirement.
# Pinned MCUboot otherwise injects CONFIG_MCUBOOT_UPDATE_FOOTER_SIZE into app.
if(SB_CONFIG_MCUBOOT_MODE_FIRMWARE_UPDATER)
  set_property(TARGET mcuboot PROPERTY MCUBOOT_FOOTER_UPDATE_IMAGES "")
endif()

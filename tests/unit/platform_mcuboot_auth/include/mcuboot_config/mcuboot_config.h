#ifndef KFSW_TEST_MCUBOOT_CONFIG_H
#define KFSW_TEST_MCUBOOT_CONFIG_H

/* Signature and crypto defaults selected by the project sysbuild composition. */
#define MCUBOOT_SIGN_EC256
#define MCUBOOT_USE_TINYCRYPT
#define MCUBOOT_SHA256
/* Zephyr MCUboot default: reject unexpected unprotected TLVs. */
#define MCUBOOT_USE_TLV_ALLOW_LIST 1
#define MCUBOOT_USE_FLASH_AREA_GET_SECTORS
#define MCUBOOT_IMAGE_NUMBER 1
#define MCUBOOT_MAX_IMG_SECTORS 128
#define MCUBOOT_FIH_PROFILE_OFF
/* Use the real trailer bounds without linking a swap state machine. */
#define MCUBOOT_OVERWRITE_ONLY

#endif

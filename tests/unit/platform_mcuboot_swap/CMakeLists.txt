cmake_minimum_required(VERSION 3.20.0)
get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${KFSW_WORKSPACE_ROOT}/kfsw-platform")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_platform_mcuboot_swap_tests LANGUAGES C)

set(boot "${ZEPHYR_MCUBOOT_MODULE_DIR}")
dt_chosen(golden_path PROPERTY "kfsw,golden-partition")
dt_reg_addr(golden_offset PATH "${golden_path}")
execute_process(
  COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py
          ${boot} ${CMAKE_CURRENT_BINARY_DIR}/fixtures.h ${golden_offset}
  COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py")

target_include_directories(app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
  "${boot}/boot/bootutil/include" "${boot}/boot/bootutil/src"
  "${boot}/boot/zephyr/include" "${boot}/ext/tinycrypt/lib/include"
  "${boot}/ext/mbedtls-asn1/include")
# The boot loader choices of app/sysbuild/mcuboot.conf that select code in bootutil.
target_compile_definitions(app PRIVATE
  CONFIG_BOOT_SIGNATURE_TYPE_ECDSA_P256=1 CONFIG_BOOT_ECDSA_TINYCRYPT=1
  CONFIG_BOOT_USE_TINYCRYPT=1 CONFIG_BOOT_IMG_HASH_ALG_SHA256=1
  CONFIG_BOOT_SWAP_USING_OFFSET=1 CONFIG_BOOT_VALIDATE_SLOT0=1
  CONFIG_MCUBOOT_USE_TLV_ALLOW_LIST=1 CONFIG_MCUBOOT_STORAGE_WITH_ERASE=1
  CONFIG_BOOT_MAX_IMG_SECTORS=128 CONFIG_BOOT_FIH_PROFILE_OFF=1
  CONFIG_BOOT_GO_HOOKS=1 CONFIG_MCUBOOT_BOOT_MAX_ALIGN=8
  CONFIG_MCUBOOT_UTIL_LOG_LEVEL=0)
set(bootutil "${boot}/boot/bootutil/src")
target_sources(app PRIVATE src/main.c
  "${KFSW_WORKSPACE_ROOT}/kfsw-platform/src/mcuboot_hook.c"
  "${boot}/boot/zephyr/flash_map_extended.c"
  "${bootutil}/loader.c" "${bootutil}/bootutil_loader.c" "${bootutil}/bootutil_area.c"
  "${bootutil}/bootutil_misc.c" "${bootutil}/bootutil_public.c"
  "${bootutil}/swap_misc.c" "${bootutil}/swap_offset.c"
  "${bootutil}/image_validate.c" "${bootutil}/bootutil_img_hash.c"
  "${bootutil}/bootutil_find_key.c" "${bootutil}/image_ecdsa.c" "${bootutil}/tlv.c"
  "${bootutil}/fault_injection_hardening.c"
  "${boot}/ext/tinycrypt/lib/source/ecc.c"
  "${boot}/ext/tinycrypt/lib/source/ecc_dsa.c"
  "${boot}/ext/tinycrypt/lib/source/sha256.c"
  "${boot}/ext/tinycrypt/lib/source/utils.c"
  "${boot}/ext/mbedtls-asn1/src/asn1parse.c"
  "${boot}/ext/mbedtls-asn1/src/platform_util.c")
target_link_libraries(app PRIVATE kfsw::platform)
zephyr_link_libraries(-Wl,--wrap=flash_area_write -Wl,--wrap=flash_area_erase)

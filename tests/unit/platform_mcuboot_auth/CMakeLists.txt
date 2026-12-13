cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_platform_mcuboot_auth_tests LANGUAGES C)

set(boot "${ZEPHYR_MCUBOOT_MODULE_DIR}")
# Only an explicit setting is cached, so the default is never mistaken for one.
if(NOT DEFINED CACHE{KFSW_MCUBOOT_KEY} AND DEFINED ENV{KFSW_MCUBOOT_KEY})
  set(KFSW_MCUBOOT_KEY "$ENV{KFSW_MCUBOOT_KEY}" CACHE FILEPATH "Project signing key")
endif()
if(DEFINED CACHE{KFSW_MCUBOOT_KEY})
  set(key_is_explicit 1)
else()
  set(key_is_explicit 0)
  set(KFSW_MCUBOOT_KEY "$ENV{HOME}/.config/kfsw/mcuboot-signing-key.pem")
endif()
execute_process(
  COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py
          ${boot} "${KFSW_MCUBOOT_KEY}" ${key_is_explicit}
          ${CMAKE_CURRENT_BINARY_DIR}/fixtures.h
  COMMAND_ERROR_IS_FATAL ANY)
if(EXISTS "${KFSW_MCUBOOT_KEY}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KFSW_MCUBOOT_KEY}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../app/sysbuild.conf"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../app/sysbuild/mcuboot.conf")
target_include_directories(app PRIVATE include "${CMAKE_CURRENT_BINARY_DIR}"
  "${boot}/boot/bootutil/include" "${boot}/boot/bootutil/src"
  "${boot}/boot/zephyr/include" "${boot}/ext/tinycrypt/lib/include"
  "${boot}/ext/mbedtls-asn1/include")
target_sources(app PRIVATE src/main.c
  "${boot}/boot/bootutil/src/image_validate.c"
  "${boot}/boot/bootutil/src/bootutil_img_hash.c"
  "${boot}/boot/bootutil/src/bootutil_find_key.c"
  "${boot}/boot/bootutil/src/image_ecdsa.c"
  "${boot}/boot/bootutil/src/tlv.c"
  "${boot}/boot/bootutil/src/bootutil_misc.c"
  "${boot}/boot/bootutil/src/bootutil_public.c"
  "${boot}/boot/bootutil/src/fault_injection_hardening.c"
  "${boot}/ext/tinycrypt/lib/source/ecc.c"
  "${boot}/ext/tinycrypt/lib/source/ecc_dsa.c"
  "${boot}/ext/tinycrypt/lib/source/sha256.c"
  "${boot}/ext/tinycrypt/lib/source/utils.c"
  "${boot}/ext/mbedtls-asn1/src/asn1parse.c"
  "${boot}/ext/mbedtls-asn1/src/platform_util.c")

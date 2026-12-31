# The patch tool accepts the clean upstream source before applying a fix.
# Application builds and post-application checks require the corrected source.
if(KFSW_STORAGE_BACKEND STREQUAL "zms")
    set(clean_sha ca6788ad082dce80210e6e6bed989181f8b65a669416c0bb67ed29c9f5cb416a)
    set(patched_sha 3e53064c8a6d74b223cb4e29358fe570a346d5f997cd537e2240e6b633d006a4)
elseif(KFSW_STORAGE_BACKEND STREQUAL "nvs")
    set(clean_sha 21ad6c753b5bc8370502799568426ec69648ea41a8b0b263df0f3eb840f6767b)
    set(patched_sha 8a25422a43d60fbf955c152358d47844b683218bbf5a1cba12d4fe5b6986783b)
else()
    message(FATAL_ERROR "Unknown KFSW storage backend '${KFSW_STORAGE_BACKEND}'")
endif()

string(TOUPPER "${KFSW_STORAGE_BACKEND}" backend)
file(SHA256 "${ZEPHYR_BASE}/VERSION" version_sha)
if(NOT version_sha STREQUAL "b26afd22d6170ad801513bfeb33dafe848398bcf3aef5059781716b0295b0e32")
    message(FATAL_ERROR
        "${backend} storage requires Zephyr v4.4.3. "
        "The sector close fix requires pinned Zephyr v4.4.3. Check west.yml.")
endif()

set(source "subsys/kvss/${KFSW_STORAGE_BACKEND}/${KFSW_STORAGE_BACKEND}.c")
file(SHA256 "${ZEPHYR_BASE}/${source}" source_sha)
if(CMAKE_SCRIPT_MODE_FILE AND KFSW_ACCEPT_PRISTINE)
    if(NOT source_sha STREQUAL clean_sha AND NOT source_sha STREQUAL patched_sha)
        message(FATAL_ERROR "${source} conflicts with the pinned Zephyr ${backend} close error patch")
    endif()
elseif(NOT source_sha STREQUAL patched_sha)
    message(FATAL_ERROR
        "${backend} storage requires Zephyr v4.4.3 with the sector close fix. "
        "Run ./k-fsw/tools/zephyr-patch.sh from the workspace root.")
endif()

#!/usr/bin/env bash
# The unit suites under AddressSanitizer and LeakSanitizer: out-of-bounds
# reads and writes, use after free, and memory never released. 64-bit
# native_sim only; the 32-bit runtime needs the multilib sanitizers.
set -Eeuo pipefail

ci_dir="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
exec "$ci_dir/unit.sh" -p native_sim/native/64 --enable-asan --enable-lsan "$@"

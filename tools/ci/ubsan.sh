#!/usr/bin/env bash
# The unit suites under the undefined behaviour sanitizer, which catches signed
# overflow, bad shifts and misaligned loads that Valgrind doesn't see.
set -Eeuo pipefail

ci_dir="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
exec "$ci_dir/unit.sh" --enable-ubsan "$@"

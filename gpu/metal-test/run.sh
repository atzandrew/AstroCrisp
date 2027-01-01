#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# run.sh SSH [-d FOLDER] [OPTION ...] [TEST ...]: copies metal_test to a Mac and runs it there. SSH is a command that runs its argument in the Mac's shell. -d: where build.py has put the program, if not
# in build/metal-test. Options and tests are metal_test's own, e.g. --bundle /tmp/AstroG57Metal.bundle. Ends with its status: 0 only if all is right
set -euo pipefail
SSH=${1:?}; shift; D=$(cd "$(dirname "$0")/../.." && pwd)/build/metal-test
if [ "${1:-}" = -d ]; then D=$2; shift 2; fi
"$SSH" 'cat > /tmp/metal_test && chmod +x /tmp/metal_test' < "$D/metal_test"
"$SSH" "/tmp/metal_test$(for a; do printf ' %q' "$a"; done)"

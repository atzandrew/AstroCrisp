#!/usr/bin/env bash
# run.sh SSH [TEST...]: runs metal_test in macOS, each test (or those named) as a program of its own. SSH is a command that runs its argument there.
set -uo pipefail
cd "$(dirname "$0")/../.."; SSH=$1; shift
"$SSH" 'cat > /tmp/metal_test && chmod +x /tmp/metal_test' < build/metal-test/metal_test
"$SSH" "for t in ${*:-\$(/tmp/metal_test)}; do /tmp/metal_test \$t & p=\$!; ( sleep 60; kill -9 \$p 2>/dev/null ) & w=\$!; wait \$p; s=\$?; kill \$w 2>/dev/null; [ \$s -le 1 ] || echo \"OFF \$t: ended with status \$s\"; done"

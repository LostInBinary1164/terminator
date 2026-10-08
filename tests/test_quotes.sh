#!/bin/bash
set -e

# Test 1: Single quotes literal behavior
OUT1='literal: $HOME'
if [ "$OUT1" != "literal: \$HOME" ]; then
    echo "Single quote test failed!"
    exit 1
fi

# Test 2: Double quotes expansion
OUT2="expanded: $HOME"
if [ "$OUT2" = "expanded: \$HOME" ]; then
    echo "Double quote expansion test failed!"
    exit 1
fi

# Test 3: Command substitution
CURRENT_DIR=$(basename $(pwd))
if [ -z "$CURRENT_DIR" ]; then
    echo "Command substitution failed!"
    exit 1
fi

echo "Quoting and substitution tests passed successfully!"
exit 0

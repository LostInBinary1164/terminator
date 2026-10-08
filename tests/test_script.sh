#!/bin/bash
# Test basic variables
NAME="Terminator"
echo "Running test on $NAME"

# Test arguments and arithmetic conditions
COUNT=$#
if [ $COUNT -eq 0 ]; then
    echo "No arguments passed"
elif [ $COUNT -eq 1 ]; then
    echo "One argument: $1"
else
    echo "Multiple arguments"
fi

# Test string equality
STATUS="ready"
if [ "$STATUS" = "ready" ]; then
    echo "Status is ready"
else
    echo "Status is not ready"
fi

# Test nested conditions
VAL=42
if [ $VAL -gt 10 ]; then
    if [ $VAL -lt 50 ]; then
        echo "Value is between 10 and 50"
    fi
fi

exit 0

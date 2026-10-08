#!/bin/bash
set -e

TMPDIR="/tmp/terminator_pipe_test_$$"
mkdir -p "$TMPDIR"
cd "$TMPDIR"

# Test 1: I/O Redirection Output (>)
echo "line 3" > file.txt
echo "line 1" >> file.txt
echo "line 2" >> file.txt

# Test 2: Input Redirection (<)
sort < file.txt > sorted.txt
FIRST=$(head -n 1 sorted.txt)
if [ "$FIRST" != "line 1" ]; then
    echo "Redirection test failed!"
    exit 1
fi

# Test 3: Pipeline ( | )
COUNT=$(cat file.txt | sort | wc -l | tr -d ' ')
if [ "$COUNT" != "3" ]; then
    echo "Pipeline test failed!"
    exit 1
fi

# Test 4: Combined input and output redirection
sort < file.txt > result.txt
RES_COUNT=$(wc -l < result.txt | tr -d ' ')
if [ "$RES_COUNT" != "3" ]; then
    echo "Combined redirection test failed!"
    exit 1
fi

cd /
rm -rf "$TMPDIR"
echo "Pipeline and Redirection tests passed successfully!"
exit 0

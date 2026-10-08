#!/bin/bash
set -e

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR/.."

echo "=========================================="
echo "    TERMINATOR TEST SUITE EXECUTION       "
echo "=========================================="

echo ""
echo "--- Running Engine Unit Tests ---"
if [ -f tests/unit_tests ]; then
    ./tests/unit_tests
else
    make tests/unit_tests
    ./tests/unit_tests
fi

echo ""
echo "--- Running Pipeline & Redirection Tests ---"
bash tests/test_pipes.sh

echo ""
echo "--- Running Quoting & Substitution Tests ---"
bash tests/test_quotes.sh

echo ""
echo "--- Running Bash Script Tests ---"
bash tests/test_script.sh test_arg

echo ""
echo "--- Running Course Spec Check Script ---"
bash tests/check.sh tests/myprog.c
rm -f myprog
bash tests/check.sh nothere.c

echo ""
echo "=========================================="
echo "   ALL TEST SUITES COMPLETED WITH SUCCESS!"
echo "=========================================="

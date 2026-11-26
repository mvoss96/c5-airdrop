#!/bin/sh
# Build and run the unit tests of the decision code (firmware-v2/core) with the host g++,
# under the same rules as on the C5: C++17, no exceptions, no RTTI.
# Usage: sh firmware-v2/tests/run_tests.sh
set -e
cd "$(dirname "$0")/.."
mkdir -p build/tests
fail=0
for t in tests/unit/test_*.cpp; do
    name=$(basename "$t" .cpp)
    g++ -std=c++17 -fno-exceptions -fno-rtti -D_DEFAULT_SOURCE -O1 -g \
        -Wall -Wextra -Werror -Icore -Itests/unit "$t" core/*.cpp -o "build/tests/$name"
    "build/tests/$name" tests/reference || fail=1
done
if [ "$fail" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all tests passed"

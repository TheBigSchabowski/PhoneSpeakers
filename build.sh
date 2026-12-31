#!/bin/sh
# ./build.sh        builds build/router and build/test_tone
# ./build.sh test   also runs the tests (needs no phone, about 15 s)
set -eu
cd "$(dirname "$0")"
mkdir -p build
CXX="clang++ -std=c++20 -O2 -Wall -Wextra -Icore -Imac"
$CXX mac/router.cpp mac/NetSpeakers.cpp -framework CoreAudio -framework CoreFoundation -o build/router &
$CXX mac/test_tone.cpp mac/NetSpeakers.cpp -o build/test_tone &
wait
[ -x build/router ] && [ -x build/test_tone ]
if [ "${1:-}" = test ]; then
    $CXX -Wno-unused-parameter tests/net_test.cpp mac/NetSpeakers.cpp -o build/net_test
    $CXX tests/sink_test.cpp -o build/sink_test
    build/net_test
    build/sink_test
fi
echo "built build/router build/test_tone"

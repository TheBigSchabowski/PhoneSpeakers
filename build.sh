#!/bin/sh
# ./build.sh        Mac: build/router and build/test_tone. Linux: build/phone-speakers
# ./build.sh test   also runs the tests (needs no phone, Mac about 15 s, Linux about 30 s)
set -eu
cd "$(dirname "$0")"
mkdir -p build
if [ "$(uname)" = Linux ]; then
    # Needs g++ and the headers of PipeWire (Debian: libpipewire-0.3-dev, Arch: pipewire).
    CXX="g++ -std=c++20 -O2 -Wall -Wextra -Icore"
    gcc -O2 -c third_party/monocypher/monocypher.c -o build/monocypher.o
    $CXX -Wno-missing-field-initializers linux/main.cpp linux/Speakers.cpp build/monocypher.o \
        $(pkg-config --cflags --libs libpipewire-0.3) -o build/phone-speakers
    if [ "${1:-}" = test ]; then
        $CXX -Wno-unused-parameter tests/secure_test.cpp linux/Speakers.cpp build/monocypher.o -o build/secure_test
        $CXX tests/sink_test.cpp -o build/sink_test
        build/secure_test
        build/sink_test
    fi
    echo "built build/phone-speakers"
    exit
fi
CXX="clang++ -std=c++20 -O2 -Wall -Wextra -Icore -Imac"
$CXX mac/router.cpp mac/NetSpeakers.cpp -framework CoreAudio -framework CoreFoundation -o build/router &
$CXX mac/test_tone.cpp mac/NetSpeakers.cpp -o build/test_tone &
wait
[ -x build/router ] && [ -x build/test_tone ]
if [ "${1:-}" = test ]; then
    clang -O2 -c third_party/monocypher/monocypher.c -o build/monocypher.o
    $CXX -Wno-unused-parameter tests/net_test.cpp mac/NetSpeakers.cpp build/monocypher.o -o build/net_test
    $CXX tests/sink_test.cpp -o build/sink_test
    build/net_test
    build/sink_test
fi
echo "built build/router build/test_tone"

#!/bin/sh
# Mac: build + run tests/resampler_test.cpp (bridge::PolyphaseResampler vs JUCE's Lagrange / WindowedSinc)
# reuses the JUCE objects tests/bridge_test.sh builds in build/test (builds them if missing); its own objects go in
# build/resampler_test so bridge_test.sh's "build/test/*.o" link never sees a second main()
set -e
cd "$(dirname "$0")/.."
J=${JUCE:-$HOME/code/juce-9/modules}
D="-DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 -DJUCE_USE_CURL=0 -DNDEBUG=1 -DJUCE_MODULE_AVAILABLE_juce_core=1 -DJUCE_MODULE_AVAILABLE_juce_events=1 -DJUCE_MODULE_AVAILABLE_juce_audio_basics=1"
mkdir -p build/test build/resampler_test
[ -f build/test/juce_core.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_core/juce_core.mm -o build/test/juce_core.o
[ -f build/test/juce_events.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_events/juce_events.mm -o build/test/juce_events.o
[ -f build/test/juce_audio_basics.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_audio_basics/juce_audio_basics.mm -o build/test/juce_audio_basics.o
[ -f build/test/juce_ct.o ] || clang++ -std=c++17 -O2 -I$J $D -c $J/juce_core/juce_core_CompilationTime.cpp -o build/test/juce_ct.o
[ -f build/test/JuceHeader.h ] || printf '#pragma once\n#include <juce_core/juce_core.h>\n#include <juce_events/juce_events.h>\n#include <juce_audio_basics/juce_audio_basics.h>\nusing namespace juce;\n' > build/test/JuceHeader.h
clang++ -std=c++17 -O2 -Wall -Wextra -I$J -Ibuild/test $D -c tests/resampler_test.cpp -o build/resampler_test/resampler_test.o
clang++ -o build/resampler_test/resampler_test build/resampler_test/resampler_test.o build/test/juce_core.o build/test/juce_events.o build/test/juce_audio_basics.o build/test/juce_ct.o \
    -framework Foundation -framework AppKit -framework CoreAudio -framework Accelerate -framework IOKit -framework Security -lz
# the header alone, strict, as plain C++ (no JUCE) and for a 32-bit x86 target (compile only)
printf '#include "../../Source/PolyphaseResampler.h"\nint f(bridge::PolyphaseResampler& r,const float*i,float*o){return r.process(0.9,i,o,128);}\n' > build/resampler_test/hdr.cpp
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wconversion -fsyntax-only build/resampler_test/hdr.cpp
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -target i386-apple-macos10.13 -S -o build/resampler_test/hdr_i386.s build/resampler_test/hdr.cpp \
    && echo "header: 32-bit x86 (i386) compile OK, SSE mulps/addps in the output: $(grep -c -E 'mulps|addps' build/resampler_test/hdr_i386.s)"
./build/resampler_test/resampler_test

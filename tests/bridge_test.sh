#!/bin/sh
# Mac: build + run tests/bridge_test.cpp against JUCE 9 (juce_core + juce_audio_basics only)
set -e
cd "$(dirname "$0")/.."
J=${JUCE:-$HOME/code/juce-9/modules}
D="-DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 -DJUCE_USE_CURL=0 -DNDEBUG=1 -DJUCE_MODULE_AVAILABLE_juce_core=1 -DJUCE_MODULE_AVAILABLE_juce_events=1 -DJUCE_MODULE_AVAILABLE_juce_audio_basics=1"
mkdir -p build/test
[ -f build/test/juce_core.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_core/juce_core.mm -o build/test/juce_core.o
[ -f build/test/juce_events.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_events/juce_events.mm -o build/test/juce_events.o
[ -f build/test/juce_audio_basics.o ] || clang++ -std=c++17 -O2 -I$J $D -x objective-c++ -c $J/juce_audio_basics/juce_audio_basics.mm -o build/test/juce_audio_basics.o
[ -f build/test/juce_ct.o ] || clang++ -std=c++17 -O2 -I$J $D -c $J/juce_core/juce_core_CompilationTime.cpp -o build/test/juce_ct.o
[ -f build/test/JuceHeader.h ] || printf '#pragma once\n#include <juce_core/juce_core.h>\n#include <juce_events/juce_events.h>\n#include <juce_audio_basics/juce_audio_basics.h>\nusing namespace juce;\n' > build/test/JuceHeader.h
clang++ -std=c++17 -O2 -w -I$J -Ibuild/test $D -c tests/bridge_test.cpp -o build/test/bridge_test.o
clang++ -o build/test/bridge_test build/test/*.o -framework Foundation -framework AppKit -framework CoreAudio -framework Accelerate -framework IOKit -framework Security -lz
./build/test/bridge_test

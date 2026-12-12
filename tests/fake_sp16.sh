#!/bin/sh
set -e
cd "$(dirname "$0")/.."
J=${JUCE:-$HOME/code/juce-9/modules}
D="-DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 -DJUCE_USE_CURL=0 -DNDEBUG=1 -DJUCE_MODULE_AVAILABLE_juce_core=1 -DJUCE_MODULE_AVAILABLE_juce_events=1 -DJUCE_MODULE_AVAILABLE_juce_audio_basics=1"
sh tests/bridge_test.sh >/dev/null 2>&1 || true
mkdir -p build/test/fake; printf "#pragma once\n#include <juce_core/juce_core.h>\n#include <juce_events/juce_events.h>\n#include <juce_audio_basics/juce_audio_basics.h>\nusing namespace juce;\n" > build/test/fake/JuceHeader.h
clang++ -std=c++17 -O2 -w -I$J -Ibuild/test/fake $D -c tests/fake_sp16.cpp -o build/test/fake/fake_sp16.o
clang++ -o build/test/fake/fake_sp16 build/test/fake/fake_sp16.o build/test/juce_core.o build/test/juce_events.o build/test/juce_audio_basics.o build/test/juce_ct.o -framework Foundation -framework AppKit -framework CoreAudio -framework Accelerate -framework IOKit -framework Security -lz
echo built build/test/fake/fake_sp16

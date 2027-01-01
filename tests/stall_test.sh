#!/bin/sh
# Mac: TRACKS after a stall of the computer's audio, a stream that goes away, or one switched off. First run tests/bridge_test.sh (it builds JUCE). RECEIVER=<another Receiver.h> compares.
set -e; cd "$(dirname "$0")/.."; J=${JUCE:-$HOME/code/juce-9/modules}; R=${RECEIVER:-../Source/Receiver.h}
D="-DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 -DJUCE_STANDALONE_APPLICATION=1 -DJUCE_USE_CURL=0 -DNDEBUG=1 -DJUCE_MODULE_AVAILABLE_juce_core=1 -DJUCE_MODULE_AVAILABLE_juce_events=1 -DJUCE_MODULE_AVAILABLE_juce_audio_basics=1"
clang++ -std=c++17 -O2 -w -I$J -Ibuild/test $D "-DRECEIVER_H=\"$R\"" tests/stall_test.cpp build/test/juce_*.o -o build/test/stall_test -framework Foundation -framework AppKit -framework CoreAudio -framework Accelerate -framework IOKit -framework Security -lz
./build/test/stall_test

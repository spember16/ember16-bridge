#!/bin/sh
# Mac / Linux: build + run tests/push_test.cpp (no JUCE). With SP16_APP=<sp16-app checkout> it also decodes frames
# packed by EMBER16's own encoder. usage: [SP16_APP=~/code/sp16-app] tests/push_test.sh
set -e
cd "$(dirname "$0")/.."
mkdir -p build/test
X=; [ -n "$SP16_APP" ] && [ -f "$SP16_APP/juce/app/push/PushFrame.h" ] && X="-DSP16_PUSHFRAME -include $SP16_APP/juce/app/push/PushFrame.h"
clang++ -std=c++17 -O1 -Wall -Wextra $X -o build/test/push_test tests/push_test.cpp
./build/test/push_test
if [ -n "$SP16_APP" ] && [ -f "$SP16_APP/juce/app/push/PushCore.h" ]; then   # the seam against EMBER16's own Push layer
  clang++ -std=c++17 -O1 -Wall -Wno-unused-parameter "-DSP16_CORE_H=\"$SP16_APP/juce/app/push/PushCore.h\"" -o build/test/push_seam_test tests/push_seam_test.cpp -lpthread
  ./build/test/push_seam_test
fi

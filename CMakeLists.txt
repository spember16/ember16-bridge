cmake_minimum_required(VERSION 3.22)
project(EMBER16_BRIDGE VERSION 0.2.1)
# JUCE 9 (the same JUCE EMBER16 is built with): -DJUCE_DIR=<path to JUCE>, default ~/code/juce-9
set(JUCE_DIR "$ENV{HOME}/code/juce-9" CACHE PATH "JUCE source")
add_subdirectory(${JUCE_DIR} juce)
juce_add_gui_app(Ember16Bridge
    PRODUCT_NAME "EMBERLINE Bridge"
    COMPANY_NAME "EMBER16"
    BUNDLE_ID com.ember16.bridge
    VERSION 0.2.1)
# the brand fonts (Barlow, SIL Open Font License 1.1: Resources/fonts/OFL.txt)
juce_add_binary_data(EmberlineFonts SOURCES
    Resources/fonts/Barlow-Regular.ttf Resources/fonts/Barlow-Medium.ttf Resources/fonts/Barlow-SemiBold.ttf
    Resources/fonts/BarlowCondensed-SemiBold.ttf Resources/fonts/BarlowCondensed-Bold.ttf)
juce_generate_juce_header(Ember16Bridge)
target_sources(Ember16Bridge PRIVATE Source/Main.cpp Source/PushDisplayUsb.cpp)
target_compile_features(Ember16Bridge PRIVATE cxx_std_17)
target_compile_definitions(Ember16Bridge PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_APPLICATION_NAME_STRING="EMBERLINE Bridge" JUCE_APPLICATION_VERSION_STRING="0.2.1"
    JUCE_DISPLAY_SPLASH_SCREEN=0 JUCE_ASIO=0)
target_link_libraries(Ember16Bridge PRIVATE
    EmberlineFonts juce::juce_audio_formats
    juce::juce_audio_utils juce::juce_audio_devices juce::juce_gui_basics
    juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)
# [push2] Push 2's display: IOKit on macOS; WinUSB (Ableton's driver) on Windows; libusb-1.0 on Linux when found
# (else the Bridge forwards MIDI / LEDs only). Tests: tests/CMakeLists.txt (no JUCE).
if(APPLE)
    target_link_libraries(Ember16Bridge PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(WIN32)
    target_link_libraries(Ember16Bridge PRIVATE setupapi winusb)
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET libusb-1.0)
    endif()
    if(LIBUSB_FOUND)
        target_compile_definitions(Ember16Bridge PRIVATE BRIDGE_LIBUSB=1)
        target_link_libraries(Ember16Bridge PRIVATE PkgConfig::LIBUSB)
    endif()
endif()

cmake_minimum_required(VERSION 3.22)
project(EMBER16_BRIDGE VERSION 0.1.0)
# JUCE 9 (the same JUCE EMBER16 is built with): -DJUCE_DIR=<path to JUCE>, default ~/code/juce-9
set(JUCE_DIR "$ENV{HOME}/code/juce-9" CACHE PATH "JUCE source")
add_subdirectory(${JUCE_DIR} juce)
juce_add_gui_app(Ember16Bridge
    PRODUCT_NAME "EMBERLINE Bridge"
    COMPANY_NAME "EMBER16"
    BUNDLE_ID com.ember16.bridge
    VERSION 0.1.0)
juce_generate_juce_header(Ember16Bridge)
target_sources(Ember16Bridge PRIVATE Source/Main.cpp)
target_compile_features(Ember16Bridge PRIVATE cxx_std_17)
target_compile_definitions(Ember16Bridge PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_APPLICATION_NAME_STRING="EMBERLINE Bridge" JUCE_APPLICATION_VERSION_STRING="0.1.0"
    JUCE_DISPLAY_SPLASH_SCREEN=0 JUCE_ASIO=0)
target_link_libraries(Ember16Bridge PRIVATE
    juce::juce_audio_utils juce::juce_audio_devices juce::juce_gui_basics
    juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

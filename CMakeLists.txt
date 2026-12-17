cmake_minimum_required(VERSION 3.22)
project(EMBER16_BRIDGE VERSION 0.3.0)
# JUCE 9 (the same JUCE EMBER16 is built with): -DJUCE_DIR=<path to JUCE>, default ~/code/juce-9
set(JUCE_DIR "$ENV{HOME}/code/juce-9" CACHE PATH "JUCE source")
add_subdirectory(${JUCE_DIR} juce)
juce_add_gui_app(Ember16Bridge
    PRODUCT_NAME "EMBERLINE Bridge"
    COMPANY_NAME "EMBER16"
    BUNDLE_ID com.ember16.bridge
    VERSION 0.3.0)
# the brand fonts (Barlow, SIL Open Font License 1.1: Resources/fonts/OFL.txt)
juce_add_binary_data(EmberlineFonts SOURCES
    Resources/fonts/Barlow-Regular.ttf Resources/fonts/Barlow-Medium.ttf Resources/fonts/Barlow-SemiBold.ttf
    Resources/fonts/BarlowCondensed-SemiBold.ttf Resources/fonts/BarlowCondensed-Bold.ttf)
juce_generate_juce_header(Ember16Bridge)
target_sources(Ember16Bridge PRIVATE Source/Main.cpp)
target_compile_features(Ember16Bridge PRIVATE cxx_std_17)
target_compile_definitions(Ember16Bridge PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_APPLICATION_NAME_STRING="EMBERLINE Bridge" JUCE_APPLICATION_VERSION_STRING="0.3.0"
    JUCE_DISPLAY_SPLASH_SCREEN=0)
# Windows: ASIO output (lowest latency into an ASIO host such as VB-Matrix's virtual ASIO) when the Steinberg ASIO SDK
# is given: -DASIO_SDK_DIR=<folder with common/iasiodrv.h>. The SDK is used under its GPLv3 option (compatible with this
# app's AGPLv3) and is not stored in this repository; CI downloads it. ASIO is a trademark of Steinberg Media
# Technologies GmbH.
set(ASIO_SDK_DIR "" CACHE PATH "Steinberg ASIO SDK (Windows only)")
if(WIN32 AND ASIO_SDK_DIR AND EXISTS "${ASIO_SDK_DIR}/common/iasiodrv.h")
    target_compile_definitions(Ember16Bridge PRIVATE JUCE_ASIO=1)
    target_include_directories(Ember16Bridge PRIVATE "${ASIO_SDK_DIR}/common")
    message(STATUS "EMBERLINE Bridge: ASIO output on (${ASIO_SDK_DIR})")
else()
    target_compile_definitions(Ember16Bridge PRIVATE JUCE_ASIO=0)
endif()

# Windows: the EMBERLINE driver (win/driver): the SP-16's network audio as a 40-input ASIO device for hosts that
# combine devices (VB-Audio Matrix, Voicemeeter). Built 32- and 64-bit (match the host); plus its test host.
if(WIN32 AND ASIO_SDK_DIR AND EXISTS "${ASIO_SDK_DIR}/common/iasiodrv.h")
    configure_file(win/driver/Emberline.rc.in "${CMAKE_BINARY_DIR}/Emberline.rc" @ONLY)   # absolute font paths for rc.exe
    add_library(EmberlineDriver SHARED win/driver/EmberlineDriver.cpp win/driver/Emberline.def "${CMAKE_BINARY_DIR}/Emberline.rc")
    target_include_directories(EmberlineDriver PRIVATE win/driver "${ASIO_SDK_DIR}/common")
    target_compile_definitions(EmberlineDriver PRIVATE NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00 JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
        JUCE_STANDALONE_APPLICATION=0 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_MODULE_AVAILABLE_juce_core=1 JUCE_MODULE_AVAILABLE_juce_audio_basics=1)
    target_compile_features(EmberlineDriver PRIVATE cxx_std_17)
    target_link_libraries(EmberlineDriver PRIVATE juce::juce_core juce::juce_audio_basics juce::juce_recommended_config_flags)
    set_target_properties(EmberlineDriver PROPERTIES OUTPUT_NAME "Emberline" MSVC_RUNTIME_LIBRARY "MultiThreaded")
    add_executable(emberline-driver-test win/driver/DriverTest.cpp)
    target_include_directories(emberline-driver-test PRIVATE win/driver "${ASIO_SDK_DIR}/common")
    target_compile_definitions(emberline-driver-test PRIVATE NOMINMAX UNICODE _UNICODE)
    target_link_libraries(emberline-driver-test PRIVATE ole32)
    set_target_properties(emberline-driver-test PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
target_link_libraries(Ember16Bridge PRIVATE
    EmberlineFonts juce::juce_audio_formats
    juce::juce_audio_utils juce::juce_audio_devices juce::juce_gui_basics
    juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

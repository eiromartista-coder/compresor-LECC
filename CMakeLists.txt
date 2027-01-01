cmake_minimum_required(VERSION 3.22)
project(LeccRMS VERSION 1.0.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(LeccRMS
    PRODUCT_NAME "LECC Compresor"
    COMPANY_NAME "LECC"
    PLUGIN_MANUFACTURER_CODE Lecc
    PLUGIN_CODE Lcmp
    FORMATS VST3
    VST3_CATEGORIES Fx Dynamics)

target_sources(LeccRMS PRIVATE Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_compile_definitions(LeccRMS PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0)
target_link_libraries(LeccRMS PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

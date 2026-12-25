cmake_minimum_required(VERSION 3.22)
project(ShardLoop VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 20)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(ShardLoop PRODUCT_NAME "ShardLoop" COMPANY_NAME "Dmitry"
  PLUGIN_MANUFACTURER_CODE Dmtr PLUGIN_CODE Shlp FORMATS VST3 Standalone
  IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE VST3_CATEGORIES Instrument Sampler)
target_sources(ShardLoop PRIVATE Source/Plugin.cpp)
target_compile_definitions(ShardLoop PUBLIC JUCE_USE_MP3AUDIOFORMAT=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(ShardLoop PRIVATE juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)

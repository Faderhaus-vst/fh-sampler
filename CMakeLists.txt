cmake_minimum_required(VERSION 3.22)

# Statische MSVC-Runtime: das Plugin braucht kein extra VC++-Redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" APP_VERSION LIMIT_COUNT 1)
string(STRIP "${APP_VERSION}" APP_VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")

project(PbSampler VERSION ${APP_VERSION})

add_subdirectory(libs/JUCE)
include(design/DesignSystem.cmake)
include(kit/PbKit.cmake)

# Kollektion/Kategorie für den Faderhaus-Katalog stehen zentral in faderhaus.json (vorläufig: Instrumente / Sampler).

# Kern ohne Editor: das prüft der Messtest direkt
set(SAMPLER_CORE
    Source/KeyAnalyzer.cpp
    Source/SamplerCore.cpp
    Source/SamplerStems.cpp
    Source/StemModel.cpp
    Source/Stems/ClassicSeparator.cpp
    Source/SamplerProcessor.cpp)

# KI-Stems: Demucs v4 über demucs.cpp (MIT) + Eigen (MPL2, nur Header), eigene Bibliothek mit AVX2.
# Ohne OpenMP (bräuchte vcomp140.dll): parallel über eigene Threads (Source/DemucsRunner.cpp). Das Plugin prüft zur
# Laufzeit, ob die CPU AVX2 kann, sonst klassische Trennung.
file(GLOB DEMUCS_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/libs/demucs.cpp/src/*.cpp)
add_library(fh_demucs STATIC ${DEMUCS_SOURCES} Source/DemucsRunner.cpp)
target_include_directories(fh_demucs PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/demucs.cpp/src
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/demucs.cpp/vendor/eigen)
target_compile_features(fh_demucs PRIVATE cxx_std_17)
target_compile_definitions(fh_demucs PRIVATE NDEBUG EIGEN_DONT_PARALLELIZE)
set_target_properties(fh_demucs PROPERTIES POSITION_INDEPENDENT_CODE ON)   # Linux: wird in das Plugin (.so) gelinkt
if(MSVC)
    target_compile_options(fh_demucs PRIVATE /O2 /Ob2 /arch:AVX2 /bigobj /utf-8 /W0 /EHsc)
else()
    target_compile_options(fh_demucs PRIVATE -O2 -mavx2 -mfma -w)
endif()

pb_add_plugin(PbSampler
    NAME        "FH Sampler"
    CODE        Smpl
    SYNTH
    CATEGORIES  Instrument Sampler
    SOURCES     ${SAMPLER_CORE} Source/SamplerEditor.cpp
    STRINGS     Source/Strings.cpp)

# Time-Stretch/Pitch: Signalsmith Stretch + Linear (beide MIT, header-only, als Submodule in libs/)
set(SIGNALSMITH_INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/signalsmith-stretch/include
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/signalsmith-linear/include)

target_include_directories(PbSampler PRIVATE ${SIGNALSMITH_INCLUDES})
target_link_libraries(PbSampler PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_cryptography fh_demucs)
target_compile_definitions(PbSampler PRIVATE JUCE_USE_MP3AUDIOFORMAT=1)
if(MSVC)
    target_compile_options(PbSampler PRIVATE /bigobj)
endif()

# Messtest: Kern, Processor und Editor (Pflichtpunkte Strg-Einrasten und Raster unabhängig vom Projekttempo)
add_executable(PbSamplerTest Tests/SamplerTest.cpp)
target_link_libraries(PbSamplerTest PRIVATE PbSampler)
target_compile_definitions(PbSamplerTest PRIVATE $<TARGET_PROPERTY:PbSampler,COMPILE_DEFINITIONS>)
target_include_directories(PbSamplerTest PRIVATE $<TARGET_PROPERTY:PbSampler,INCLUDE_DIRECTORIES> ${CMAKE_CURRENT_SOURCE_DIR}/kit ${CMAKE_CURRENT_SOURCE_DIR}/Source)
target_compile_features(PbSamplerTest PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(PbSamplerTest PRIVATE /utf-8 /bigobj)
endif()
add_test(NAME PbSamplerTest COMMAND PbSamplerTest)

design_system_add_test()

# Host-Prüfung der gebauten .vst3 (wie pluginval, nicht im CI): PbSamplerHostCheck.exe "<...>\FH Sampler.vst3"
juce_add_console_app(PbSamplerHostCheck PRODUCT_NAME "PbSamplerHostCheck")
target_sources(PbSamplerHostCheck PRIVATE Tests/HostCheck.cpp)
target_include_directories(PbSamplerHostCheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kit)
target_compile_definitions(PbSamplerHostCheck PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(PbSamplerHostCheck PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
if(MSVC)
    target_compile_options(PbSamplerHostCheck PRIVATE /utf-8)
endif()

# Vergleich Trennung klassisch gegen KI mit bekannten Stems (nicht im CI):
#   PbSamplerStemBench.exe <ordner mit mix.wav vocals.wav bass.wav drums.wav other.wav> [modell.bin]
add_executable(PbSamplerStemBench Tests/StemBench.cpp)
target_link_libraries(PbSamplerStemBench PRIVATE PbSampler)
target_compile_definitions(PbSamplerStemBench PRIVATE $<TARGET_PROPERTY:PbSampler,COMPILE_DEFINITIONS>)
target_include_directories(PbSamplerStemBench PRIVATE $<TARGET_PROPERTY:PbSampler,INCLUDE_DIRECTORIES> ${CMAKE_CURRENT_SOURCE_DIR}/kit ${CMAKE_CURRENT_SOURCE_DIR}/Source)
target_compile_features(PbSamplerStemBench PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(PbSamplerStemBench PRIVATE /utf-8 /bigobj)
endif()

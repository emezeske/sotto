cmake_minimum_required(VERSION 3.28)
project(sotto LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "Sotto is Windows-only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
# Every executable lands beside the sherpa-onnx DLLs copied below.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

include(FetchContent)

# Prebuilt sherpa-onnx (with ONNX Runtime). Only its C API is used: the C++
# wrapper passes std::string across the DLL boundary, which breaks a Debug
# build against these Release DLLs. The matching header is vendored in
# third_party/; bump both together.
set(SHERPA_ONNX_VERSION 2.0.4)
FetchContent_Declare(sherpa_onnx_binaries
  URL https://github.com/k2-fsa/sherpa-onnx/releases/download/v${SHERPA_ONNX_VERSION}/sherpa-onnx-v${SHERPA_ONNX_VERSION}-win-x64-shared-MD-Release-no-tts-lib.tar.bz2
  URL_HASH SHA256=ef80beb418fa56d12c5863397848de3b3dd4fac1e61b7f8dc682174f1ea30ae4
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
# Encodes the dictation history's audio.
FetchContent_Declare(opus
  URL https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz
  URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(sherpa_onnx_binaries googletest opus)

set(SHERPA_ONNX_LIB_DIR ${sherpa_onnx_binaries_SOURCE_DIR}/lib)
add_library(sherpa_onnx_c SHARED IMPORTED)
set_target_properties(sherpa_onnx_c PROPERTIES
  IMPORTED_LOCATION ${SHERPA_ONNX_LIB_DIR}/sherpa-onnx-c-api.dll
  IMPORTED_IMPLIB ${SHERPA_ONNX_LIB_DIR}/sherpa-onnx-c-api.lib
  INTERFACE_INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sherpa-onnx/include
  INTERFACE_COMPILE_DEFINITIONS SHERPA_ONNX_BUILD_SHARED_LIBS
)

# ONNX Runtime must load from beside the exe: System32 has its own
# onnxruntime.dll, which the loader would otherwise find.
add_custom_target(sherpa_onnx_runtime
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${SHERPA_ONNX_LIB_DIR}/sherpa-onnx-c-api.dll
    ${SHERPA_ONNX_LIB_DIR}/onnxruntime.dll
    ${SHERPA_ONNX_LIB_DIR}/onnxruntime_providers_shared.dll
    ${CMAKE_BINARY_DIR}
)

add_library(sotto_core STATIC
  src/audio_capture.cc
  src/config.cc
  src/controller.cc
  src/dictionary.cc
  src/edit_tracker.cc
  src/file_transcription.cc
  src/focus_inspector.cc
  src/foreground_app.cc
  src/history.cc
  src/keyboard_hook.cc
  src/live_overlay.cc
  src/log.cc
  src/ogg_opus.cc
  src/login_startup.cc
  src/popup_style.cc
  src/preview_decoder.cc
  src/reply.cc
  src/speech_models.cc
  src/text_encoding.cc
  src/text_inserter.cc
  src/transcriber.cc
  src/tray_icon.cc
  src/unpasted_text_window.cc
  src/utterance_recognizer.cc
  src/wav_file.cc
)
target_include_directories(sotto_core PUBLIC src)
target_compile_definitions(sotto_core
  PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    SOTTO_MODELS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/models"
    SOTTO_DICTIONARY_FILE="${CMAKE_CURRENT_SOURCE_DIR}/dictionary.txt"
)
target_compile_options(sotto_core PUBLIC /W4 /permissive- /utf-8)
target_link_libraries(sotto_core
  PUBLIC sherpa_onnx_c ole32 oleaut32 avrt shell32 dwmapi shcore windowscodecs Opus::opus
)
add_dependencies(sotto_core sherpa_onnx_runtime)

# The tray app.
add_executable(sotto WIN32 src/main.cc src/sotto.rc)
target_link_libraries(sotto PRIVATE sotto_core)

# Runs WAV files through the live recognition path, for evaluation.
add_executable(sotto-transcribe src/transcribe_main.cc)
target_link_libraries(sotto-transcribe PRIVATE sotto_core)

enable_testing()
include(GoogleTest)
add_executable(sotto_tests
  src/dictionary_test.cc
  src/edit_tracker_test.cc
  src/history_test.cc
  src/keyboard_hook_test.cc
  src/live_overlay_test.cc
  src/ogg_opus_test.cc
  src/reply_test.cc
  src/speech_models_test.cc
  src/testing/temp_directory.cc
  src/testing/test_audio.cc
  src/text_encoding_test.cc
  src/transcriber_test.cc
  src/tray_icon_test.cc
  src/utterance_recognizer_test.cc
  src/wav_file_test.cc
)
target_link_libraries(sotto_tests PRIVATE sotto_core GTest::gmock_main)
# PRE_TEST lists the tests when ctest runs rather than at build time, so a
# build never has to start the test binary.
gtest_discover_tests(sotto_tests DISCOVERY_MODE PRE_TEST)

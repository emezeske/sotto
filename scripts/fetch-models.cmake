# Downloads the speech models into models/. Run from the repository root:
#   cmake -P scripts/fetch-models.cmake
# Files already present with the right hash are kept.

set(MODELS_DIR "${CMAKE_CURRENT_LIST_DIR}/../models")
set(RELEASE_URL "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models")
set(PARAKEET "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8")

set(EXPECTED_FILES
  "silero_vad.onnx|9e2449e1087496d8d4caba907f23e0bd3f78d91fa552479bb9c23ac09cbb1fd6"
  "${PARAKEET}/encoder.int8.onnx|92a10bd9c23936ea0566c29f963bc57c2a5df4261b6a8921c39abea66557ca8b"
  "${PARAKEET}/decoder.int8.onnx|4d097bae3bac5c96018d5293ba39f1b657296102b142affda40378f38b020f41"
  "${PARAKEET}/joiner.int8.onnx|77a29f3e5ac7d37074e0af465391b80f314015d5b97f0f90c6c7767f1d56f428"
  "${PARAKEET}/tokens.txt|ec182b70dd42113aff6c5372c75cac58c952443eb22322f57bbd7f53977d497d"
)

function(has_expected_hash relative_path expected result)
  set(${result} FALSE PARENT_SCOPE)
  if(EXISTS "${MODELS_DIR}/${relative_path}")
    file(SHA256 "${MODELS_DIR}/${relative_path}" actual)
    if(actual STREQUAL expected)
      set(${result} TRUE PARENT_SCOPE)
    endif()
  endif()
endfunction()

file(MAKE_DIRECTORY "${MODELS_DIR}")

has_expected_hash("silero_vad.onnx" "9e2449e1087496d8d4caba907f23e0bd3f78d91fa552479bb9c23ac09cbb1fd6" vad_ok)
if(NOT vad_ok)
  message(STATUS "Downloading silero_vad.onnx")
  file(DOWNLOAD "${RELEASE_URL}/silero_vad.onnx" "${MODELS_DIR}/silero_vad.onnx"
    EXPECTED_HASH SHA256=9e2449e1087496d8d4caba907f23e0bd3f78d91fa552479bb9c23ac09cbb1fd6)
endif()

has_expected_hash("${PARAKEET}/encoder.int8.onnx" "92a10bd9c23936ea0566c29f963bc57c2a5df4261b6a8921c39abea66557ca8b" parakeet_ok)
if(NOT parakeet_ok)
  set(archive "${MODELS_DIR}/${PARAKEET}.tar.bz2")
  message(STATUS "Downloading ${PARAKEET} (about 480 MB)")
  file(DOWNLOAD "${RELEASE_URL}/${PARAKEET}.tar.bz2" "${archive}" SHOW_PROGRESS STATUS status)
  list(GET status 0 status_code)
  if(NOT status_code EQUAL 0)
    message(FATAL_ERROR "Download failed: ${status}")
  endif()
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${MODELS_DIR}")
  file(REMOVE "${archive}")
endif()

foreach(entry IN LISTS EXPECTED_FILES)
  string(REPLACE "|" ";" parts "${entry}")
  list(GET parts 0 relative_path)
  list(GET parts 1 expected)
  has_expected_hash("${relative_path}" "${expected}" ok)
  if(NOT ok)
    message(FATAL_ERROR "${relative_path} is missing or does not match its expected hash")
  endif()
endforeach()
message(STATUS "Models are ready in ${MODELS_DIR}")

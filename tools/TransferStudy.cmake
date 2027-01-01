set(transferStudy "${src}/../tests/gpu/transfers")
add_executable(studio_transfer_study "${transferStudy}/Transfers.cpp")
target_include_directories(studio_transfer_study PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(studio_transfer_study PRIVATE studio_renderer)
set_target_properties(studio_transfer_study PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
studio_compute_module(studio_transfer_study "${transferStudy}/Image.slang" processImage studyProcessImage)
if(EXISTS "${DEPS}/stb/stb_image.h")
  target_include_directories(studio_transfer_study PRIVATE "${DEPS}/stb")
  target_sources(studio_transfer_study PRIVATE "${src}/assets/ImageCodecs.cpp")
  target_compile_definitions(studio_transfer_study PRIVATE STUDIO_STUDY_CODECS=1 _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME studio.gpu.transfers COMMAND Python3::Interpreter -B "${transferStudy}/run.py"
  --exe "$<TARGET_FILE:studio_transfer_study>" --out "${CMAKE_CURRENT_BINARY_DIR}/transfers")
add_test(NAME studio.gpu.stream COMMAND Python3::Interpreter -B "${transferStudy}/stream.py"
  --exe "$<TARGET_FILE:studio_transfer_study>" --out "${CMAKE_CURRENT_BINARY_DIR}/stream")
set_tests_properties(studio.gpu.transfers studio.gpu.stream PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90
  ENVIRONMENT "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")

add_executable(studio_upload_ranges "${transferStudy}/UploadRanges.cpp")
target_link_libraries(studio_upload_ranges PRIVATE studio_renderer studio_json)
set_target_properties(studio_upload_ranges PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.upload_ranges COMMAND studio_upload_ranges)
set_tests_properties(studio.gpu.upload_ranges PROPERTIES TIMEOUT 60 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")

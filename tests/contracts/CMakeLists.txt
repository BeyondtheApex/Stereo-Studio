add_executable(studio_contract_checks Native.cpp)
add_executable(studio_decode_cost EXCLUDE_FROM_ALL DecodeCost.cpp)
target_link_libraries(studio_decode_cost PRIVATE studio_contracts)
set_target_properties(studio_decode_cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
target_link_libraries(studio_contract_checks PRIVATE studio_runtime)
set_target_properties(studio_contract_checks PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio_contract_checks content)
add_test(NAME studio.contracts.native COMMAND studio_contract_checks "${PROJECT_SOURCE_DIR}/authoring/studio.ir.json")

if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.contracts.generated COMMAND "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/contracts/check.mjs")
  add_test(NAME studio.contracts.cross COMMAND "${STUDIO_CONTRACT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/cross.mjs"
      "$<TARGET_FILE:studio_contract_checks>")
  set_tests_properties(studio.contracts.cross PROPERTIES TIMEOUT 40)
  add_test(NAME studio.contracts.checkout COMMAND "${STUDIO_CONTRACT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/checkout.mjs")
  set_tests_properties(studio.contracts.checkout PROPERTIES TIMEOUT 140 ENVIRONMENT "FRAME_WORK=${STUDIO_WORK}")
endif()

# Opt-in, independent build against an added field. Requires the schema compiler.
if(STUDIO_CONTRACT_NODE)
  set(variant "${STUDIO_WORK}/contracts/variant/src")
  add_custom_target(studio_generate_variant
      COMMAND "${CMAKE_COMMAND}" -E env "FRAME_WORK=${STUDIO_WORK}" "${STUDIO_CONTRACT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/generation.mjs" --variant
      BYPRODUCTS "${variant}/contracts/generated/OutputsJson.cpp"
      VERBATIM)
  add_executable(studio_contract_extension EXCLUDE_FROM_ALL
      Extension.cpp "${variant}/contracts/generated/OutputsJson.cpp")
  add_dependencies(studio_contract_extension studio_generate_variant)
  target_compile_features(studio_contract_extension PRIVATE cxx_std_23)
  target_include_directories(studio_contract_extension PRIVATE "${variant}" "${src}")
  target_link_libraries(studio_contract_extension PRIVATE studio_json glm::glm Vulkan::Vulkan OpenXR::openxr_loader)
  target_compile_definitions(studio_contract_extension PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
     XR_USE_GRAPHICS_API_VULKAN XR_USE_PLATFORM_WIN32 GLM_FORCE_DEPTH_ZERO_TO_ONE)
  if(MSVC)
    target_compile_options(studio_contract_extension PRIVATE /utf-8 /EHsc /Zc:__cplusplus /Zc:preprocessor /permissive- /bigobj)
  endif()
  set_target_properties(studio_contract_extension PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_custom_target(studio_verify_extension COMMAND "$<TARGET_FILE:studio_contract_extension>" DEPENDS studio_contract_extension)
endif()

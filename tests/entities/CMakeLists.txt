add_executable(studio_asset_inputs Inputs.cpp)
target_link_libraries(studio_asset_inputs PRIVATE studio_assets)
set_target_properties(studio_asset_inputs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.entities.inputs COMMAND studio_asset_inputs)
set_tests_properties(studio.entities.inputs PROPERTIES TIMEOUT 30)

add_executable(studio_skin_streams ../gpu/SkinStreams.cpp)
target_link_libraries(studio_skin_streams PRIVATE studio_runtime)
set_target_properties(studio_skin_streams PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.entities.streams COMMAND studio_skin_streams
    "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/characters/studio.glb")
set_tests_properties(studio.entities.streams PROPERTIES TIMEOUT 60)

add_executable(studio_animation_views ../gpu/AnimationViews.cpp)
target_link_libraries(studio_animation_views PRIVATE studio_runtime)
set_target_properties(studio_animation_views PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.entities.animation_views COMMAND studio_animation_views
    "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/characters/studio.glb")
set_tests_properties(studio.entities.animation_views PROPERTIES TIMEOUT 60 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")

add_executable(studio_behavior_check Behaviors.cpp)
target_link_libraries(studio_behavior_check PRIVATE studio_runtime EnTT::EnTT)
set_target_properties(studio_behavior_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.entities.behaviors COMMAND studio_behavior_check
    "${CMAKE_CURRENT_SOURCE_DIR}/../../authoring/studio.ir.json")
set_tests_properties(studio.entities.behaviors PROPERTIES TIMEOUT 30)

add_executable(studio_entities_check Entities.cpp)
target_link_libraries(studio_entities_check PRIVATE studio_runtime EnTT::EnTT)
set_target_properties(studio_entities_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(MSVC)
  target_compile_options(studio_entities_check PRIVATE /W4)
endif()
add_test(NAME studio.entities.registry COMMAND studio_entities_check "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set_tests_properties(studio.entities.registry PROPERTIES TIMEOUT 60)

add_executable(studio_entities_cost Costs.cpp)
target_link_libraries(studio_entities_cost PRIVATE studio_runtime)
set_target_properties(studio_entities_cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(MSVC)
  target_compile_options(studio_entities_cost PRIVATE /W4)
endif()
add_test(NAME studio.entities.cast COMMAND studio_entities_cost
    "${CMAKE_CURRENT_SOURCE_DIR}/../../creation/meeting.ir.json" 16)
set_tests_properties(studio.entities.cast PROPERTIES TIMEOUT 90)

add_executable(studio_entities_candidate Candidate.cpp)
target_link_libraries(studio_entities_candidate PRIVATE studio_runtime)
set_target_properties(studio_entities_candidate PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(MSVC)
  target_compile_options(studio_entities_candidate PRIVATE /W4)
endif()
add_test(NAME studio.entities.candidate COMMAND studio_entities_candidate "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set_tests_properties(studio.entities.candidate PROPERTIES TIMEOUT 120)

add_executable(studio_entities_meta Reflection.cpp ReflectionSink.cpp)
target_link_libraries(studio_entities_meta PRIVATE studio_runtime EnTT::EnTT)
set_target_properties(studio_entities_meta PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}"
                      INTERPROCEDURAL_OPTIMIZATION OFF)
if(MSVC)
  target_compile_options(studio_entities_meta PRIVATE /W4)
endif()
add_test(NAME studio.entities.meta COMMAND studio_entities_meta
    "${CMAKE_CURRENT_SOURCE_DIR}/../../creation/meeting.ir.json" 12)
set_tests_properties(studio.entities.meta PROPERTIES TIMEOUT 60)

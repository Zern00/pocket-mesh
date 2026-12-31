# Compilers run on the build host even for an NDK cross build.
find_program(POCKETSCENE_SPIRV_CROSS spirv-cross NO_CMAKE_FIND_ROOT_PATH)
find_program(POCKETSCENE_GLSLC glslc NO_CMAKE_FIND_ROOT_PATH)
find_program(POCKETSCENE_SPIRV_VAL spirv-val NO_CMAKE_FIND_ROOT_PATH)
find_program(POCKETSCENE_PYTHON python3 NO_CMAKE_FIND_ROOT_PATH)
find_program(POCKETSCENE_GLSLANG glslangValidator NO_CMAKE_FIND_ROOT_PATH)
set(shader_inputs shaders/model.json shaders/scene.vert shaders/gbuffer.frag shaders/forward.frag
    shaders/fullscreen.vert shaders/post.frag tests/shaders/increment.comp
    tests/shaders/slots.vert tests/shaders/slots.frag)
set(shader_dependencies ${shader_inputs} shaders/object.glsl shaders/model.vert shaders/material.glsl
    shaders/model_gbuffer.frag shaders/model_forward.frag tools/shaders.py)
set(bundle_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
set(bundle "${bundle_dir}/scene_shaders.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${shader_dependencies})
set(signature "")
foreach(input IN LISTS shader_dependencies)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${input}" digest)
    string(APPEND signature "${digest}")
endforeach()
string(SHA256 signature "${signature}")
if(POCKETSCENE_SPIRV_CROSS AND POCKETSCENE_GLSLC AND POCKETSCENE_SPIRV_VAL AND POCKETSCENE_PYTHON)
    set(validate_es)
    if(POCKETSCENE_GLSLANG)
        set(validate_es --glsl-validator "${POCKETSCENE_GLSLANG}")
    endif()
    add_custom_command(OUTPUT "${bundle}"
        COMMAND "${POCKETSCENE_PYTHON}" tools/shaders.py --output "${bundle}"
            --cross "${POCKETSCENE_SPIRV_CROSS}" --compiler "${POCKETSCENE_GLSLC}"
            --validator "${POCKETSCENE_SPIRV_VAL}" ${validate_es} ${shader_inputs}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        DEPENDS ${shader_dependencies} "${POCKETSCENE_SPIRV_CROSS}"
            "${POCKETSCENE_GLSLC}" "${POCKETSCENE_SPIRV_VAL}" VERBATIM)
    file(GENERATE OUTPUT "${bundle_dir}/inputs.sha256" CONTENT "${signature}\n")
    add_custom_target(pocketscene_refresh_shaders
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${bundle}" "${bundle_dir}/inputs.sha256"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/prebuilt/"
        DEPENDS "${bundle}" VERBATIM)
else()
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/prebuilt/inputs.sha256" expected)
    if(NOT signature STREQUAL expected)
        message(FATAL_ERROR "Shader inputs changed. Install glslc, spirv-val, spirv-cross and Python 3 to regenerate the bundle.")
    endif()
    message(STATUS "Using bundled SPIR-V, GLSL ES and reflection")
    configure_file(shaders/prebuilt/scene_shaders.hpp "${bundle}" COPYONLY)
endif()
add_custom_target(pocketscene_shaders DEPENDS "${bundle}")
add_dependencies(pocketscene_renderer pocketscene_shaders)
target_include_directories(pocketscene_renderer PRIVATE "${bundle_dir}")

include(FetchContent)
set(GLM_BUILD_LIBRARY OFF CACHE BOOL "" FORCE)
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    glm
    URL https://codeload.github.com/g-truc/glm/tar.gz/refs/tags/1.0.1
    URL_HASH SHA256=9f3174561fd26904b23f0db5e560971cbf9b3cbda0b280f04d5c379d03bf234c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
)
FetchContent_MakeAvailable(glm)

add_library(
    pocketscene_renderer
    STATIC
        src/rhi/device.cpp
        src/rhi/execution.cpp
        src/scene/preview.cpp
        src/scene/import.cpp
        src/scene/models.cpp
        src/rhi/storage.cpp
        src/rhi/descriptors.cpp
)
add_library(PocketScene::Renderer ALIAS pocketscene_renderer)

target_include_directories(
    pocketscene_renderer
    PRIVATE src
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(pocketscene_renderer PUBLIC PocketScene::ProjectOptions glm::glm-header-only)
find_package(Threads REQUIRED)
target_link_libraries(pocketscene_renderer PUBLIC Threads::Threads)
pocketscene_enable_warnings(pocketscene_renderer)
include(shaders/bundle.cmake)
include(model-dependencies.cmake)

option(POCKETSCENE_ENABLE_HOST_GLES "Build the headless EGL/GLES backend on Linux" OFF)
if(ANDROID OR POCKETSCENE_ENABLE_HOST_GLES)
    target_sources(pocketscene_renderer PRIVATE
        src/rhi/gles3/context.cpp
        src/rhi/gles3/storage.cpp
        src/rhi/gles3/execution.cpp
        src/rhi/gles3/debug.cpp
        src/rhi/gles3/capabilities.cpp
    )
    if(ANDROID)
        target_link_libraries(pocketscene_renderer PRIVATE EGL GLESv3)
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(POCKETSCENE_GLES REQUIRED IMPORTED_TARGET egl glesv2)
        target_link_libraries(pocketscene_renderer PRIVATE PkgConfig::POCKETSCENE_GLES)
    endif()
else()
    target_sources(pocketscene_renderer PRIVATE src/rhi/gles3/unavailable.cpp)
endif()

option(POCKETSCENE_ENABLE_HOST_VULKAN "Build the headless Vulkan backend on the host" OFF)
if(ANDROID OR POCKETSCENE_ENABLE_HOST_VULKAN)
    target_sources(pocketscene_renderer PRIVATE
        src/rhi/vulkan/capabilities.cpp
        src/rhi/vulkan/context.cpp
        src/rhi/vulkan/storage.cpp
        src/rhi/vulkan/execution.cpp
        src/rhi/vulkan/vma.cpp
        src/rhi/vulkan/debug.cpp
    )
    option(POCKETSCENE_TEST_SHADER_OBJECTS "Exercise VK_EXT_shader_object instead of Vulkan 1.1 pipelines" OFF)
    if(POCKETSCENE_TEST_SHADER_OBJECTS)
        target_compile_definitions(pocketscene_renderer PRIVATE POCKETSCENE_TEST_SHADER_OBJECTS)
    endif()
    target_include_directories(pocketscene_renderer SYSTEM PRIVATE third_party/vma)
    target_compile_definitions(pocketscene_renderer PRIVATE
        VMA_VULKAN_VERSION=1001000 VMA_STATIC_VULKAN_FUNCTIONS=0
        VMA_DYNAMIC_VULKAN_FUNCTIONS=1 VMA_STATS_STRING_ENABLED=0)
    if(ANDROID)
        target_link_libraries(pocketscene_renderer PRIVATE vulkan android)
    else()
        find_package(Vulkan REQUIRED)
        if(BUILD_TESTING)
            target_compile_definitions(pocketscene_renderer PRIVATE POCKETSCENE_TEST_WSI)
        endif()
        target_link_libraries(pocketscene_renderer PRIVATE Vulkan::Vulkan)
    endif()
else()
    target_sources(pocketscene_renderer PRIVATE src/rhi/vulkan/unavailable.cpp)
endif()

option(POCKETSCENE_ENABLE_TRACY "Enable CPU zones and Vulkan timestamp collection" OFF)
if(POCKETSCENE_ENABLE_TRACY)
    set(POCKETSCENE_TRACY_ROOT "" CACHE PATH "Tracy source directory containing public/TracyClient.cpp")
    if(POCKETSCENE_TRACY_ROOT)
        add_library(pocketscene_tracy STATIC "${POCKETSCENE_TRACY_ROOT}/public/TracyClient.cpp")
        set_target_properties(pocketscene_tracy PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pocketscene_tracy SYSTEM PUBLIC "${POCKETSCENE_TRACY_ROOT}/public")
        target_compile_definitions(pocketscene_tracy PUBLIC TRACY_ENABLE TRACY_ON_DEMAND)
        target_link_libraries(pocketscene_tracy PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
        target_link_libraries(pocketscene_renderer PUBLIC pocketscene_tracy)
    else()
        find_package(Tracy CONFIG REQUIRED)
        target_link_libraries(pocketscene_renderer PUBLIC Tracy::TracyClient)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(pocketscene_failure_tests tests/rhi_failure_test.cpp tests/allocation_failure.cpp)
    target_link_libraries(pocketscene_failure_tests PRIVATE PocketScene::Renderer)
    target_include_directories(pocketscene_failure_tests PRIVATE src)
    pocketscene_enable_warnings(pocketscene_failure_tests)
    add_test(NAME renderer.execution.failure COMMAND pocketscene_failure_tests)
    if(NOT ANDROID AND (POCKETSCENE_ENABLE_HOST_GLES OR POCKETSCENE_ENABLE_HOST_VULKAN))
        add_executable(pocketscene_execution_tests tests/rhi_execution_test.cpp)
        target_link_libraries(pocketscene_execution_tests PRIVATE PocketScene::Renderer)
        target_include_directories(pocketscene_execution_tests PRIVATE "${bundle_dir}")
        add_dependencies(pocketscene_execution_tests pocketscene_shaders)
        pocketscene_enable_warnings(pocketscene_execution_tests)
        if(POCKETSCENE_PYTHON)
            set(fixtures "${CMAKE_CURRENT_BINARY_DIR}/models")
            add_test(NAME renderer.model.samples COMMAND "${POCKETSCENE_PYTHON}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/import_samples.py" "${fixtures}")
            set_tests_properties(renderer.model.samples PROPERTIES FIXTURES_SETUP import_samples)
            foreach(api IN ITEMS vk gl)
                if((api STREQUAL vk AND POCKETSCENE_ENABLE_HOST_VULKAN) OR
                   (api STREQUAL gl AND POCKETSCENE_ENABLE_HOST_GLES))
                    add_test(NAME renderer.model.${api} COMMAND pocketscene_execution_tests ${api}
                        "${fixtures}/triangle.glb" "${fixtures}/sample.gltf" "${fixtures}/sample.glb")
                    set_tests_properties(renderer.model.${api} PROPERTIES FIXTURES_REQUIRED import_samples
                        ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77 TIMEOUT 60)
                endif()
            endforeach()
        endif()
        add_executable(pocketscene_storage_tests tests/rhi_storage_test.cpp)
        target_link_libraries(pocketscene_storage_tests PRIVATE PocketScene::Renderer)
        pocketscene_enable_warnings(pocketscene_storage_tests)
    endif()
    add_executable(pocketscene_device_tests tests/rhi_device_test.cpp)
    if(POCKETSCENE_TEST_SHADER_OBJECTS)
        target_compile_definitions(pocketscene_device_tests PRIVATE POCKETSCENE_TEST_SHADER_OBJECTS)
    endif()
    target_link_libraries(pocketscene_device_tests PRIVATE PocketScene::Renderer)
    pocketscene_enable_warnings(pocketscene_device_tests)
    add_test(NAME renderer.device.contracts COMMAND pocketscene_device_tests)
    if(NOT ANDROID AND NOT POCKETSCENE_ENABLE_HOST_GLES AND NOT POCKETSCENE_ENABLE_HOST_VULKAN)
        add_test(NAME renderer.device.disabled COMMAND pocketscene_device_tests off)
    endif()
    if(POCKETSCENE_ENABLE_HOST_GLES AND NOT ANDROID)
        add_test(NAME renderer.execution.gles COMMAND pocketscene_execution_tests gl)
        add_test(NAME renderer.execution.gles30 COMMAND pocketscene_execution_tests gl)
        set_tests_properties(renderer.execution.gles PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "EGL_PLATFORM=surfaceless")
        set_tests_properties(renderer.execution.gles30 PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.0")
        add_test(NAME renderer.storage.gles COMMAND pocketscene_storage_tests gl)
        set_tests_properties(renderer.storage.gles PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
        add_test(NAME renderer.storage.gles30 COMMAND pocketscene_storage_tests gl)
        set_tests_properties(renderer.storage.gles30 PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "EGL_PLATFORM=surfaceless;MESA_GLES_VERSION_OVERRIDE=3.0;MESA_EXTENSION_OVERRIDE=-GL_EXT_texture_view -GL_OES_texture_view")
        add_test(NAME renderer.device.gles COMMAND pocketscene_device_tests gl)
        add_test(NAME renderer.device.fallback COMMAND pocketscene_device_tests fallback)
        set_tests_properties(renderer.device.gles renderer.device.fallback PROPERTIES
            ENVIRONMENT "EGL_PLATFORM=surfaceless" SKIP_RETURN_CODE 77)
        set_property(TEST renderer.device.fallback APPEND PROPERTY ENVIRONMENT
            "VK_DRIVER_FILES=/dev/null" "VK_ICD_FILENAMES=/dev/null")
    endif()
    if(POCKETSCENE_ENABLE_HOST_VULKAN AND NOT ANDROID)
        add_executable(pocketscene_present_tests tests/rhi_present_test.cpp)
        target_link_libraries(pocketscene_present_tests PRIVATE PocketScene::Renderer Vulkan::Vulkan)
        target_include_directories(pocketscene_present_tests PRIVATE src)
        pocketscene_enable_warnings(pocketscene_present_tests)
        add_test(NAME renderer.present.vulkan COMMAND pocketscene_present_tests)
        add_test(NAME renderer.present.legacy COMMAND pocketscene_present_tests)
        set_tests_properties(renderer.present.legacy PROPERTIES ENVIRONMENT "POCKETSCENE_TEST_NO_MAINTENANCE=1")
        set_tests_properties(renderer.present.vulkan renderer.present.legacy PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 25)
        add_test(NAME renderer.execution.vulkan COMMAND pocketscene_execution_tests vk)
        set_tests_properties(renderer.execution.vulkan PROPERTIES SKIP_RETURN_CODE 77)
        if(NOT POCKETSCENE_TEST_SHADER_OBJECTS)
            add_test(NAME renderer.execution.static-pipelines COMMAND pocketscene_execution_tests vk)
            set_tests_properties(renderer.execution.static-pipelines PROPERTIES
                ENVIRONMENT "POCKETSCENE_TEST_STATIC_PIPELINES=1" SKIP_RETURN_CODE 77)
        endif()
        add_test(NAME renderer.storage.vulkan COMMAND pocketscene_storage_tests vk)
        set_tests_properties(renderer.storage.vulkan PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME renderer.device.vulkan COMMAND pocketscene_device_tests vk)
        set_tests_properties(renderer.device.vulkan PROPERTIES SKIP_RETURN_CODE 77)
    endif()

    add_executable(pocketscene_rhi_compute_smoke tests/rhi_compute_smoke.cpp)
    target_link_libraries(pocketscene_rhi_compute_smoke PRIVATE PocketScene::Renderer)
    pocketscene_enable_warnings(pocketscene_rhi_compute_smoke)
    target_include_directories(pocketscene_rhi_compute_smoke PRIVATE "${bundle_dir}")
    add_dependencies(pocketscene_rhi_compute_smoke pocketscene_shaders)
    foreach(backend IN ITEMS gles3 vulkan)
        set(test_name "renderer.rhi.compute.${backend}")
        add_test(NAME "${test_name}" COMMAND pocketscene_rhi_compute_smoke "${backend}")
        set_tests_properties("${test_name}" PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "EGL_PLATFORM=surfaceless")
    endforeach()
endif()

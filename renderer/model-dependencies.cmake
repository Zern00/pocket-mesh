# Build the same sources for desktop tests and the NDK. Avoid fastgltf's
# unpinned configure-time download of the simdjson amalgamation.
function(pocketscene_model_sources name url digest)
    FetchContent_Declare(${name} URL ${url} URL_HASH SHA256=${digest}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR pocketscene-source-only)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

pocketscene_model_sources(fastgltf https://codeload.github.com/spnda/fastgltf/tar.gz/refs/tags/v0.9.0
    0bb564e127b14c22f062db50f89381dd2e0a20dbaf4987ca138a4ae8728712f9)
pocketscene_model_sources(simdjson https://codeload.github.com/simdjson/simdjson/tar.gz/refs/tags/v3.12.3
    d0af071f2f4187d8b26b556e83ef832b634bd5feb4e2f537b9dabbd334d4e334)
pocketscene_model_sources(mikktspace https://codeload.github.com/mmikk/MikkTSpace/tar.gz/3e895b49d05ea07e4c2133156cfa94369e19e409
    aeba65ddee85a679133d510d71d00b108f603752f90b15b9ecf7777033f6e351)
pocketscene_model_sources(stb https://codeload.github.com/nothings/stb/tar.gz/f0569113c93ad095470c54bf34a17b36646bbbb5
    4d05c96640ae3a8cbdafdad8d344b50ce610802f78aee80154acdb8e266282e0)

enable_language(C)
add_library(pocketscene_model_deps STATIC
    ${fastgltf_SOURCE_DIR}/src/fastgltf.cpp ${fastgltf_SOURCE_DIR}/src/base64.cpp
    ${fastgltf_SOURCE_DIR}/src/io.cpp ${simdjson_SOURCE_DIR}/singleheader/simdjson.cpp
    ${mikktspace_SOURCE_DIR}/mikktspace.c src/scene/stb.cpp)
target_compile_features(pocketscene_model_deps PUBLIC cxx_std_20)
target_include_directories(pocketscene_model_deps SYSTEM PUBLIC
    ${fastgltf_SOURCE_DIR}/include ${mikktspace_SOURCE_DIR} ${stb_SOURCE_DIR}
    PRIVATE ${simdjson_SOURCE_DIR}/singleheader)
target_link_libraries(pocketscene_renderer PRIVATE pocketscene_model_deps)

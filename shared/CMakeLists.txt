add_library(pocketscene_contracts INTERFACE)
add_library(PocketScene::Contracts ALIAS pocketscene_contracts)
target_include_directories(pocketscene_contracts INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pocketscene_contracts INTERFACE PocketScene::ProjectOptions)

if(BUILD_TESTING)
    add_executable(pocketscene_contract_tests tests/anchor_test.cpp)
    target_link_libraries(pocketscene_contract_tests PRIVATE PocketScene::Contracts)
    pocketscene_enable_warnings(pocketscene_contract_tests)
    add_test(NAME contracts.anchor COMMAND pocketscene_contract_tests
        "${PROJECT_SOURCE_DIR}/schemas/examples/anchors.tsv")
endif()

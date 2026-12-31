add_library(
    pocketscene_jni
    SHARED
        native_renderer_bridge.cpp
        preview_bridge.cpp
)
set_target_properties(pocketscene_jni PROPERTIES OUTPUT_NAME "pocketscene-jni")

target_link_libraries(
    pocketscene_jni
    PRIVATE
        PocketScene::ProjectOptions
        PocketScene::Renderer
        log android
)
pocketscene_enable_warnings(pocketscene_jni)

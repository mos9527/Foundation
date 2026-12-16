add_library(Foundation_Asset STATIC Scene.cpp Lightmap.cpp)
target_include_directories(Foundation_Asset PUBLIC "${FOUNDATION_ROOT_DIR}")
target_link_libraries(Foundation_Asset PUBLIC Foundation_ResourceData)
add_subdirectory(Importer)

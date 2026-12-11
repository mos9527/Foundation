include(FetchContent)
FetchContent_Declare(lua
    URL https://www.lua.org/ftp/lua-5.5.1.tar.gz
    URL_HASH SHA256=1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(lua)
configure_file("${lua_SOURCE_DIR}/doc/readme.html" "${DERIVED_DATA_DIR}/Licenses/Lua.html" COPYONLY)
file(GLOB lua_sources "${lua_SOURCE_DIR}/src/*.c")
list(REMOVE_ITEM lua_sources "${lua_SOURCE_DIR}/src/lua.c" "${lua_SOURCE_DIR}/src/luac.c")
add_library(Foundation_Lua STATIC ${lua_sources})
target_include_directories(Foundation_Lua SYSTEM PUBLIC "${lua_SOURCE_DIR}/src")
if(UNIX)
    target_link_libraries(Foundation_Lua PUBLIC m)
endif()

add_library(Foundation_Scripting STATIC Package.cpp)
target_include_directories(Foundation_Scripting PUBLIC ..)
target_link_libraries(Foundation_Scripting PUBLIC Foundation_Lua PRIVATE Foundation_Core)

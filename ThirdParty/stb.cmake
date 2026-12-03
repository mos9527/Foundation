include_guard(GLOBAL)

add_library(ThirdParty_STB STATIC "${CMAKE_CURRENT_LIST_DIR}/stb_image.cpp")
target_include_directories(ThirdParty_STB PUBLIC "${stb_SOURCE_DIR}")
# GCC needs optimization to propagate immediate operands to stb's SIMD intrinsics.
target_compile_options(ThirdParty_STB PRIVATE $<$<CXX_COMPILER_ID:GNU>:-O2>)

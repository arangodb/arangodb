add_library(arango_icu STATIC
  RegexMatcher.cpp)

target_include_directories(arango_icu SYSTEM PUBLIC ${ICU64_INCLUDE_DIR})

target_link_libraries(arango_icu
  PUBLIC arango_basic_utils
         arango_basic_errors
         ${ICU64_LIBS})

add_dependencies(arango_icu iculegacy_build)

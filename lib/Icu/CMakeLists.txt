add_library(arango_icu STATIC
  src/RegexMatcher.cpp)

target_include_directories(arango_icu PUBLIC include)

target_link_libraries(arango_icu
  PUBLIC arango_basic_utils
         arango_basic_errors
         ${ICU64_LIBS})

add_dependencies(arango_icu iculegacy_build)

add_library(arango_schema_validation STATIC
  src/Validation.cpp)

target_include_directories(arango_schema_validation PUBLIC include)

target_link_libraries(arango_schema_validation
  PUBLIC taocpp::json
         velocypack
         arango_icu)

add_library(arango::validation ALIAS arango_schema_validation)

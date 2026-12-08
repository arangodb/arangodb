add_library(arango_sampling INTERFACE
  Sampling.h)
target_include_directories(arango_sampling INTERFACE
  ${PROJECT_SOURCE_DIR}/lib)

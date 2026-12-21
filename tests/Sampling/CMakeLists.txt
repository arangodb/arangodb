add_library(arango_tests_sampling OBJECT
  SamplingTest.cpp)
target_link_libraries(arango_tests_sampling PRIVATE
  arango_sampling
  gtest)

add_executable(arangodbtests_sampling EXCLUDE_FROM_ALL)
target_link_libraries(arangodbtests_sampling
  arango_tests_sampling
  arango_sampling
  arango_crashhandler_light
  gtest_main)

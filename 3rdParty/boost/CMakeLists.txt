include(FetchContent)

set(BOOST_VERSION "1.93.0")
set(BOOST_VERSION ${BOOST_VERSION} PARENT_SCOPE)
set(BOOST_SHA256 "86e28244650fe9204838a7e74fd08e3a31ba4913cafe9cd9e4da30fa192646e5")

set(BOOST_INCLUDE_LIBRARIES
  algorithm
  asio
  container
  container_hash
  core
  crc
  hash2
  intrusive
  lockfree
  predef
  property_tree
  range
  system
  thread
  throw_exception
  type_traits
  uuid
)

set(BOOST_FETCH_OPTIONS
  URL https://github.com/boostorg/boost/releases/download/boost-${BOOST_VERSION}/boost-${BOOST_VERSION}-cmake.tar.xz
  URL_HASH SHA256=${BOOST_SHA256}
)
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  list(APPEND BOOST_FETCH_OPTIONS DOWNLOAD_EXTRACT_TIMESTAMP OFF)
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.25")
  list(APPEND BOOST_FETCH_OPTIONS SYSTEM)
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.28")
  list(APPEND BOOST_FETCH_OPTIONS EXCLUDE_FROM_ALL)
endif()

FetchContent_Declare(Boost ${BOOST_FETCH_OPTIONS})
FetchContent_MakeAvailable(Boost)

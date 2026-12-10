target_sources(arango_auth PRIVATE
  Backend.cpp
  RbacFeature.cpp
  ServiceImpl.cpp
  Service.cpp
  BackendImpl.cpp)

add_subdirectory(Cache)

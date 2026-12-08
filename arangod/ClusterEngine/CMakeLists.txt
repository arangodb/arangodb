add_library(arango_cluster_engine STATIC
  ClusterCollection.cpp
  ClusterCollectionSample.cpp
  ClusterEngine.cpp
  ClusterIndex.cpp
  ClusterIndexFactory.cpp
  ClusterSelectivityEstimates.cpp
  ClusterTransactionCollection.cpp
  ClusterTransactionState.cpp)

target_link_libraries(arango_cluster_engine
  arango_collection_sample_request
  arango_health
  arango_indexes
  arango_sampling)

target_include_directories(arango_cluster_engine PUBLIC
  ${IRESEARCH_INCLUDE})
target_include_directories(arango_cluster_engine PRIVATE
  "${PROJECT_SOURCE_DIR}/arangod"
  "${PROJECT_SOURCE_DIR}/${ENTERPRISE_INCLUDE_DIR}")

add_library(arango_cluster_engine_rest STATIC
  ClusterRestCollectionHandler.cpp
  ClusterRestHandlers.cpp
  ClusterRestReplicationHandler.cpp
  ClusterRestWalHandler.cpp)

target_link_libraries(arango_cluster_engine_rest
  PUBLIC
    arango_cluster_engine
    arango_common_rest_handler)

target_include_directories(arango_cluster_engine_rest PRIVATE
  "${PROJECT_SOURCE_DIR}/arangod"
  "${PROJECT_SOURCE_DIR}/${ENTERPRISE_INCLUDE_DIR}")
add_library(arango_common_rest_handler STATIC
  RestCollectionHandler.cpp
  RestReplicationHandler.cpp)

target_link_libraries(arango_common_rest_handler
  arango_cluster_methods
  arango_utils
  arango_iresearch)

target_include_directories(arango_common_rest_handler PRIVATE
  "${PROJECT_SOURCE_DIR}/arangod"
  "${PROJECT_SOURCE_DIR}/${ENTERPRISE_INCLUDE_DIR}")

# ###############################################################################
# # OpenAPI spec embedding
# ###############################################################################

# Generate hex-encoded OpenAPI specification files. info.version is set from
# ARANGO-VERSION here, so builds with a changed version (nightlies) embed it
# too; scripts/ci/check-version.sh keeps the checked-in value equal to it.
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/openapi-v1.csx
  COMMAND ${CMAKE_COMMAND}
  -DSRC="${PROJECT_SOURCE_DIR}/OpenAPI/openapi-v1.json"
  -DDST="${CMAKE_CURRENT_BINARY_DIR}/openapi-v1.csx"
  -DARANGODB_VERSION="${ARANGODB_VERSION}"
  -P "${PROJECT_SOURCE_DIR}/cmake/EmbedOpenAPI.cmake"
  DEPENDS
  ${PROJECT_SOURCE_DIR}/OpenAPI/openapi-v1.json
  ${PROJECT_SOURCE_DIR}/cmake/EmbedOpenAPI.cmake
  ${PROJECT_SOURCE_DIR}/ARANGO-VERSION
  COMMENT "Hex-encoding OpenAPI specification API v1"
)

add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/openapi-experimental.csx
  COMMAND ${CMAKE_COMMAND}
  -DSRC="${PROJECT_SOURCE_DIR}/OpenAPI/openapi-experimental.json"
  -DDST="${CMAKE_CURRENT_BINARY_DIR}/openapi-experimental.csx"
  -DARANGODB_VERSION="${ARANGODB_VERSION}"
  -P "${PROJECT_SOURCE_DIR}/cmake/EmbedOpenAPI.cmake"
  DEPENDS
  ${PROJECT_SOURCE_DIR}/OpenAPI/openapi-experimental.json
  ${PROJECT_SOURCE_DIR}/cmake/EmbedOpenAPI.cmake
  ${PROJECT_SOURCE_DIR}/ARANGO-VERSION
  COMMENT "Hex-encoding OpenAPI specification API experimental"
)

# Create a custom target for the generated files
add_custom_target(
  openapi-hex-files
  DEPENDS
  ${CMAKE_CURRENT_BINARY_DIR}/openapi-v1.csx
  ${CMAKE_CURRENT_BINARY_DIR}/openapi-experimental.csx
)

add_library(arango_rest_handler STATIC
  RestAccessTokenHandler.cpp
  RestAdminClusterHandler.cpp
  RestAdminDeploymentHandler.cpp
  RestAdminLogHandler.cpp
  RestAdminServerHandler.cpp
  RestAqlFunctionsHandler.cpp
  RestAuthHandler.cpp
  RestAuthReloadHandler.cpp
  RestBaseHandler.cpp
  RestCompactHandler.cpp
  RestCrashHandler.cpp
  RestCursorHandler.cpp
  RestDatabaseHandler.cpp
  RestDebugHandler.cpp
  RestDocumentHandler.cpp
  RestDumpHandler.cpp
  RestEdgesHandler.cpp
  RestEngineHandler.cpp
  RestExplainHandler.cpp
  RestImportHandler.cpp
  RestIndexHandler.cpp
  RestJobHandler.cpp
  RestKeyGeneratorsHandler.cpp
  RestLicenseHandler.cpp
  RestOpenApiHandler.cpp
  RestOptionsBaseHandler.cpp
  RestOptionsDescriptionHandler.cpp
  RestOptionsHandler.cpp
  RestPublicOptionsHandler.cpp
  RestQueryCacheHandler.cpp
  RestQueryHandler.cpp
  RestQueryPlanCacheHandler.cpp
  RestShutdownHandler.cpp
  RestStatusHandler.cpp
  RestSupervisionStateHandler.cpp
  RestSupportInfoHandler.cpp
  RestSystemReportHandler.cpp
  RestTimeHandler.cpp
  RestTransactionHandler.cpp
  RestTtlHandler.cpp
  RestUsersHandler.cpp
  RestVersionHandler.cpp
  RestViewHandler.cpp
  RestVocbaseBaseHandler.cpp
  RestWalAccessHandler.cpp)

if(USE_MAINTAINER_MODE)
  target_sources(arango_rest_handler PRIVATE
    RestTestHandler.cpp)
endif()

target_link_libraries(arango_rest_handler
  PUBLIC
    arango_auth
    arango_actor
    arango_basic_utils
    arango_iresearch
    arango_sharding
    arango::validation
    rocksdb_interface
    immer
    velocypack)

if(USE_ENTERPRISE)
  target_link_libraries(arango_rest_handler
    PUBLIC
      arango_enterprise_audit
      arango_enterprise_rest_handler)
endif()

target_include_directories(arango_rest_handler PRIVATE
  "${PROJECT_SOURCE_DIR}/arangod"
  "${PROJECT_SOURCE_DIR}/${ENTERPRISE_INCLUDE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}")

add_dependencies(arango_rest_handler openapi-hex-files)
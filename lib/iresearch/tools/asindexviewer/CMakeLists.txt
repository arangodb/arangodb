cmake_minimum_required(VERSION 3.20)
project(asindexviewer LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ------------------------------------------------------------------------------
# Executable
# ------------------------------------------------------------------------------
add_executable(asindexviewer
    main.cpp
)

# ------------------------------------------------------------------------------
# Include directories
# ------------------------------------------------------------------------------
target_include_directories(asindexviewer PRIVATE
    ${CMAKE_SOURCE_DIR}/lib/iresearch/core
    ${CMAKE_SOURCE_DIR}/lib/
    ${CMAKE_SOURCE_DIR}/3rdParty
)

# ------------------------------------------------------------------------------
# Libraries
# ------------------------------------------------------------------------------
target_link_libraries(asindexviewer PRIVATE
    iresearch-static
    format-1_0-s
    arango_inspection
)

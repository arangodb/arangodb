# -*- mode: CMAKE; -*-

# ------------------------------------------------------------------------------
# General
# ------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)
message(STATUS "CMake version: ${CMAKE_MAJOR_VERSION}.${CMAKE_MINOR_VERSION}.${CMAKE_PATCH_VERSION}")
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release
    CACHE STRING
    "Choose the type of build, options are: None Debug Release RelWithDebInfo MinSizeRel."
    FORCE
  )
endif()

if(NOT(CMAKE_BUILD_TYPE STREQUAL "Debug"
  OR CMAKE_BUILD_TYPE STREQUAL "Release"
  OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"
  OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel"
  OR CMAKE_BUILD_TYPE STREQUAL "None"))
  message(FATAL_ERROR "expecting CMAKE_BUILD_TYPE: None Debug Release RelWithDebInfo MinSizeRel, got ${CMAKE_BUILD_TYPE}.")
endif()

string(TOUPPER ${CMAKE_BUILD_TYPE} CMAKE_BUILD_TYPE_UPPER)

# where to find CMAKE modules
set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake ${CMAKE_MODULE_PATH})

# be verbose about flags used
option(VERBOSE "be verbose about flags used" OFF)

# treat warnings as errors on some platforms
option(USE_FAIL_ON_WARNINGS "treat warnings as errors" ON)

# use strictly required OpenSSL version(from ./VERSIONS file)
option(USE_STRICT_OPENSSL_VERSION "use strictly required OpenSSL version(from ./VERSIONS file)" OFF)

option(USE_MINIMAL_DEBUGINFO "use minimal debug symbols for builds containing debug information" OFF)

find_package(Git 1.5.3 REQUIRED)

# ------------------------------------------------------------------------------
# VERSION information
# ------------------------------------------------------------------------------

# The version is written in one place only: the first line of ARANGO-VERSION.
#
# stable release:   MAJOR.MINOR.PATCH                 4.0.1
# hot fix:          MAJOR.MINOR.PATCH.FIXNUMBER       4.0.1.2
# unstable release: MAJOR.MINOR.PATCH-TYPE.NUMBER     4.0.1-rc.1 (alpha, beta, rc)
# nightly:          MAJOR.MINOR.PATCH-nightly[.DATE]  4.0.1-nightly.20261207
# devel:            MAJOR.MINOR.PATCH-devel           4.0.1-devel
#
# These are mapped to the following variables:
#
# ARANGODB_VERSION_MAJOR = MAJOR
# ARANGODB_VERSION_MINOR = MINOR
# ARANGODB_VERSION_PATCH = PATCH
#
# for all but stable releases, otherwise undefined:
#
# ARANGODB_VERSION_RELEASE_TYPE   = FIXNUMBER, TYPE, nightly or devel
# ARANGODB_VERSION_RELEASE_NUMBER = NUMBER or DATE, undefined if there is none
#
set(ARANGODB_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/ARANGO-VERSION")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ARANGODB_VERSION_FILE}")
file(STRINGS "${ARANGODB_VERSION_FILE}" ARANGODB_VERSION_LINE LIMIT_COUNT 1)
string(STRIP "${ARANGODB_VERSION_LINE}" ARANGODB_VERSION_LINE)

if(NOT ARANGODB_VERSION_LINE MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)(\\.[1-9][0-9]*|-devel|-nightly|-(alpha|beta|rc|nightly)\\.[0-9]+)?$")
  message(FATAL_ERROR "ARANGO-VERSION: unsupported version '${ARANGODB_VERSION_LINE}', expected "
                      "X.Y.Z, X.Y.Z.N, X.Y.Z-devel, X.Y.Z-nightly[.N] or X.Y.Z-<alpha|beta|rc>.N")
endif()

set(ARANGODB_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(ARANGODB_VERSION_MINOR "${CMAKE_MATCH_2}")
set(ARANGODB_VERSION_PATCH "${CMAKE_MATCH_3}")
set(ARANGODB_VERSION_SUFFIX "${CMAKE_MATCH_4}")
unset(ARANGODB_VERSION_RELEASE_TYPE)
unset(ARANGODB_VERSION_RELEASE_NUMBER)

if(ARANGODB_VERSION_SUFFIX MATCHES "^\\.(.+)$")
  # hot fix: the fix number is kept as release type
  set(ARANGODB_VERSION_RELEASE_TYPE "${CMAKE_MATCH_1}")
elseif(ARANGODB_VERSION_SUFFIX MATCHES "^-([a-z]+)\\.(.+)$")
  set(ARANGODB_VERSION_RELEASE_TYPE "${CMAKE_MATCH_1}")
  set(ARANGODB_VERSION_RELEASE_NUMBER "${CMAKE_MATCH_2}")
elseif(ARANGODB_VERSION_SUFFIX MATCHES "^-([a-z]+)$")
  set(ARANGODB_VERSION_RELEASE_TYPE "${CMAKE_MATCH_1}")
endif()

# Nightly builds (BUILD_REPO_INFO=nightly) derive their version from
# ARANGO-VERSION and the build date, so the source tree stays untouched:
# MAJOR.MINOR.PATCH-nightly.YYYYMMDD, whatever release type the file names.
if(BUILD_REPO_INFO STREQUAL "nightly")
  if(NOT ARANGODB_BUILD_DATE MATCHES "^([0-9][0-9][0-9][0-9])-([0-9][0-9])-([0-9][0-9]) [0-9][0-9]:[0-9][0-9]:[0-9][0-9]$")
    message(FATAL_ERROR "BUILD_REPO_INFO=nightly needs ARANGODB_BUILD_DATE as \"YYYY-MM-DD HH:MM:SS\", got '${ARANGODB_BUILD_DATE}'")
  endif()
  set(ARANGODB_VERSION_RELEASE_TYPE "nightly")
  set(ARANGODB_VERSION_RELEASE_NUMBER "${CMAKE_MATCH_1}${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
endif()

# semantic version
set(ARANGODB_PLAIN_VERSION "${ARANGODB_VERSION_MAJOR}.${ARANGODB_VERSION_MINOR}.${ARANGODB_VERSION_PATCH}")

if(DEFINED ARANGODB_VERSION_RELEASE_TYPE)
  if(DEFINED ARANGODB_VERSION_RELEASE_NUMBER)
    set(ARANGODB_VERSION "${ARANGODB_PLAIN_VERSION}-${ARANGODB_VERSION_RELEASE_TYPE}.${ARANGODB_VERSION_RELEASE_NUMBER}")
  else()
    set(ARANGODB_VERSION "${ARANGODB_PLAIN_VERSION}-${ARANGODB_VERSION_RELEASE_TYPE}")
  endif()
else()
  set(ARANGODB_VERSION "${ARANGODB_PLAIN_VERSION}")
endif()

set(ARANGODB_JS_VERSION "js")

message(STATUS "ARANGODB PLAIN VERSION: ${ARANGODB_PLAIN_VERSION}")
message(STATUS "ARANGODB VERSION: ${ARANGODB_VERSION}")
message(STATUS "ARANGODB JS VERSION: ${ARANGODB_JS_VERSION}")

# ###############################################################################
# SNAP version
# ###############################################################################
set(ARANGODB_SNAP_REVISION "1")

message(STATUS "SNAP REVISION: ${ARANGODB_SNAP_REVISION}")

# ------------------------------------------------------------------------------
#
# ------------------------------------------------------------------------------
project(arangodb4 LANGUAGES CXX C ASM VERSION ${ARANGODB_VERSION_MAJOR}.${ARANGODB_VERSION_MINOR})

# Enable CMake's Testing facilities.
#
# This enables you to use the add_test cmake command to add a test which is
# automatically run by executing ctest
enable_testing()

set(BUILD_SHARED_LIBS OFF)

# required for clang completion in editors - must be set after creating project
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(USE_FAIL_ON_WARNINGS
  AND CMAKE_GENERATOR MATCHES "^Visual Studio"
  AND CMAKE_GENERATOR_TOOLSET STREQUAL "ClangCL")
  message(WARNING [[
    clang-cl is used with USE_FAIL_ON_WARNINGS(i.e. /WX).
    The build will probably fail, because system header includes aren't passed
    as system header includes to clang-cl through the VS toolchain.
  ]])
endif()

# Static executables:
option(STATIC_EXECUTABLES "produce static executables" OFF)

# FIPS mode: dynamic glibc so OpenSSL can dlopen fips.so.
option(USE_FIPS "Enable OpenSSL FIPS provider support" OFF)

if(STATIC_EXECUTABLES)
  set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
  if(USE_FIPS)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static-libstdc++ -static-libgcc")
    execute_process(
      COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libatomic.a
      OUTPUT_VARIABLE _libatomic_path
      OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE LIBATOMIC_RESULT
    )
    if(LIBATOMIC_RESULT OR NOT EXISTS "${_libatomic_path}")
      message(FATAL_ERROR "Static libatomic not found (required for USE_FIPS).")
    endif()
    message(STATUS "FIPS: forcing static libatomic from ${_libatomic_path}")
    add_library(atomic STATIC IMPORTED GLOBAL)
    set_target_properties(atomic PROPERTIES IMPORTED_LOCATION "${_libatomic_path}")
  else()
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")
  endif()
endif()

# If enterprise add USE_ENTERPRISE flag to all targets
if(USE_ENTERPRISE)
  add_definitions("-DUSE_ENTERPRISE=1")
endif()

# enable dtrace
option(USE_DTRACE "enable dtrace probes" OFF)

if(USE_DTRACE)
  add_definitions("-DUSE_DTRACE=1")
endif()

# enable code coverage
option(USE_COVERAGE "enable gcov code coverage" OFF)

if(USE_COVERAGE)
  add_compile_options(-fno-stack-protector -fprofile-arcs -ftest-coverage)
  add_link_options(--coverage)
  add_definitions("-DUSE_COVERAGE=1")
endif()

# enable Enterprise Edition features
set(ENTERPRISE_INCLUDE_DIR "enterprise")
option(USE_ENTERPRISE "enable enterprise build" OFF)

# for the packages
set(ARANGODB_PACKAGE_VENDOR "ArangoDB GmbH")
set(ARANGODB_PACKAGE_CONTACT "info@arango.ai")
set(ARANGODB_DISPLAY_NAME "ArangoDB")
set(ARANGODB_URL_INFO_ABOUT "https://arango.ai")
set(ARANGODB_HELP_LINK "https://docs.arango.ai/arangodb/${ARANGODB_VERSION_MAJOR}.${ARANGODB_VERSION_MINOR}/")
set(ARANGODB_CONTACT "hackers@arango.ai")
set(ARANGODB_FRIENDLY_STRING "ArangoDB - the native multi-model graph database")

# binaries
set(BIN_ARANGOBACKUP arangobackup)
set(BIN_ARANGOD arangod)
set(BIN_ARANGODUMP arangodump)
set(BIN_ARANGOEXPORT arangoexport)
set(BIN_ARANGOIMPORT arangoimport)
set(BIN_ARANGORESTORE arangorestore)
set(BIN_ARANGOSH arangosh)
set(BIN_ARANGOVPACK arangovpack)

# test binaries
set(BIN_ARANGODB_TESTS arangodbtests)
set(CLEAN_AUTOGENERATED_FILES)
set(PACKAGES_LIST)
set(COPY_PACKAGES_LIST)
set(CLEAN_PACKAGES_LIST)
set(INSTALL_CONFIGFILES_LIST)

# ------------------------------------------------------------------------------
# update files containing VERSION information
# ------------------------------------------------------------------------------
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/Basics/build.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/lib/Basics/build.h"
  NEWLINE_STYLE UNIX
)

option(ARANGODB_BUILD_DATE "Specific build date set from the outside(leave empty to auto-generate)" "")

if(ARANGODB_BUILD_DATE STREQUAL "" OR ARANGODB_BUILD_DATE STREQUAL "OFF")
  if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/lib/Basics/build-date.h")
    # auto-generate build date
    string(TIMESTAMP ARANGODB_BUILD_DATE "%Y-%m-%d %H:%M:%S")
    set(GENERATE_BUILD_DATE ON)
  else()
    # build-date.h file already exists. whatever is in there will be kept
    set(GENERATE_BUILD_DATE OFF)
  endif()
else()
  # forcefully recreate build-date.h file from provided date
  set(GENERATE_BUILD_DATE ON)
endif()

if(NOT DEFINED GENERATE_BUILD_DATE OR GENERATE_BUILD_DATE)
  set(GENERATE_BUILD_DATE ON CACHE INTERNAL "whether we should generate the build date")
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/lib/Basics/build-date.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/lib/Basics/build-date.h"
    NEWLINE_STYLE UNIX
  )
else()
  set(GENERATE_BUILD_DATE OFF CACHE INTERNAL "whether we should generate the build date")
endif()

# ###############################################################################
# # Find the git revision
# ###############################################################################
function(determine_repository_version source_dir build_repository have_build_repository)
  # Get commit hash
  execute_process(
    WORKING_DIRECTORY ${source_dir}
    COMMAND ${GIT_EXE} rev-parse --short HEAD
    OUTPUT_VARIABLE COMMIT_RAW
  )

  if(NOT COMMIT_RAW)
    message(FATAL_ERROR "Can't extract current commit with the command: 'git rev-parse --short HEAD'")
  endif()

  string(STRIP ${COMMIT_RAW} COMMIT_SHORT)

  if(NOT DEFINED BUILD_REPO_INFO OR BUILD_REPO_INFO STREQUAL "default")
    execute_process(
      WORKING_DIRECTORY ${source_dir}
      COMMAND ${GIT_EXE} branch --show-current
      OUTPUT_VARIABLE BRANCH_NAME_RAW)

    if(NOT BRANCH_NAME_RAW)
      # For example, in docker we do 'checkout'. Hence, it is impossible to detect branch
      set(${build_repository} "${COMMIT_SHORT}" PARENT_SCOPE)
      set(${have_build_repository} "1" PARENT_SCOPE)
    else()
      string(STRIP ${BRANCH_NAME_RAW} BRANCH_NAME)
      set(${build_repository} "refs/${BRANCH_NAME} ${COMMIT_SHORT}" PARENT_SCOPE)
      set(${have_build_repository} "1" PARENT_SCOPE)
    endif()
  elseif(BUILD_REPO_INFO STREQUAL "release")
    if("${ARANGODB_VERSION_RELEASE_NUMBER}" STREQUAL "" AND ARANGODB_VERSION_RELEASE_TYPE MATCHES "^[1-9][0-9]*$")
      string(REPLACE "-" "." RELEASE_TAG ${ARANGODB_VERSION})
    else()
      set(RELEASE_TAG ${ARANGODB_VERSION})
    endif()

    set(RELEASE_TAG "v${RELEASE_TAG}")
    execute_process(
      WORKING_DIRECTORY ${source_dir}
      COMMAND ${GIT_EXE} describe --all --tags --match ${RELEASE_TAG}
      OUTPUT_VARIABLE TAG_RAW)

    if(NOT TAG_RAW)
      message(FATAL_ERROR "Can't extract tag using the command: 'git describe --all --tags --match v${ARANGODB_PLAIN_VERSION}")
    else()
      string(STRIP ${TAG_RAW} TAG)
      set(${build_repository} "refs/${TAG} ${COMMIT_SHORT}" PARENT_SCOPE)
      set(${have_build_repository} "1" PARENT_SCOPE)
    endif()
  elseif(BUILD_REPO_INFO STREQUAL "nightly")
    set(${build_repository} "refs/head/${ARANGODB_VERSION_MAJOR}.${ARANGODB_VERSION_MINOR} ${COMMIT_SHORT}" PARENT_SCOPE)
    set(${have_build_repository} "1" PARENT_SCOPE)
  else()
    set(${build_repository} "GIT FAILED TO RETRIEVE THE VERSION - UNSUPPORTED BUILD MODE" PARENT_SCOPE)
    set(${have_build_repository} "1" PARENT_SCOPE)
  endif()
endfunction()

find_program(GIT_EXE git)

if(DEFINED GIT_EXE AND IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.git")
  determine_repository_version(${CMAKE_SOURCE_DIR} ARANGODB_BUILD_REPOSITORY HAVE_ARANGODB_BUILD_REPOSITORY)
else()
  set(ARANGODB_BUILD_REPOSITORY "")
  set(HAVE_ARANGODB_BUILD_REPOSITORY "0")
endif()

if(DEFINED GIT_EXE AND USE_ENTERPRISE AND IS_DIRECTORY "${CMAKE_SOURCE_DIR}/enterprise/.git")
  determine_repository_version(${CMAKE_SOURCE_DIR}/enterprise ENTERPRISE_BUILD_REPOSITORY HAVE_ENTERPRISE_BUILD_REPOSITORY)
else()
  set(ENTERPRISE_BUILD_REPOSITORY "")
  set(HAVE_ENTERPRISE_BUILD_REPOSITORY "0")
endif()

# With REQUIRE_CLEAN_SOURCE=On (CircleCI), configure fails unless the source
# tree is exactly its commit: nothing modified, deleted or untracked in
# arangodb, its submodules (none at another commit either) and enterprise.
# Files git ignores (build directories) do not count. Off for local builds.
option(REQUIRE_CLEAN_SOURCE "fail unless the source tree is exactly its commit" OFF)
if(REQUIRE_CLEAN_SOURCE)
  set(CLEAN_SOURCE_DIRS "${CMAKE_SOURCE_DIR}")
  if(USE_ENTERPRISE)
    list(APPEND CLEAN_SOURCE_DIRS "${CMAKE_SOURCE_DIR}/enterprise")
  endif()
  foreach(dir IN LISTS CLEAN_SOURCE_DIRS)
    # GIT_OPTIONAL_LOCKS=0: git status must not write into .git
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E env GIT_OPTIONAL_LOCKS=0
              ${GIT_EXE} status --porcelain --ignore-submodules=none
      WORKING_DIRECTORY "${dir}"
      RESULT_VARIABLE CLEAN_SOURCE_RESULT
      OUTPUT_VARIABLE CLEAN_SOURCE_CHANGES
      ERROR_VARIABLE CLEAN_SOURCE_ERROR
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT CLEAN_SOURCE_RESULT EQUAL 0)
      message(FATAL_ERROR "REQUIRE_CLEAN_SOURCE: git status failed in ${dir}: ${CLEAN_SOURCE_ERROR}")
    endif()
    if(NOT CLEAN_SOURCE_CHANGES STREQUAL "")
      message(FATAL_ERROR "REQUIRE_CLEAN_SOURCE: ${dir} differs from its commit:\n${CLEAN_SOURCE_CHANGES}")
    endif()
  endforeach()
  message(STATUS "Source tree is exactly its commit (REQUIRE_CLEAN_SOURCE)")
endif()

if(DEFINED OSKAR_BUILD_REPOSITITORY)
  set(HAVE_OSKAR_BUILD_REPOSITORY "1")
else()
  set(OSKAR_BUILD_REPOSITORY "")
  set(HAVE_OSKAR_BUILD_REPOSITORY "0")
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/Basics/build-repository.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/lib/Basics/build-repository.h"
  NEWLINE_STYLE UNIX
)

if(VERBOSE)
  message(STATUS "ARANGODB_BUILD_REPOSITORY=\"${ARANGODB_BUILD_REPOSITORY}\"")
  message(STATUS "ENTERPRISE_BUILD_REPOSITORY=\"${ENTERPRISE_BUILD_REPOSITORY}\"")
endif()

# ###############################################################################
# # OPERATING SYSTEM
# ###############################################################################
if(CMAKE_SYSTEM_NAME MATCHES ".*Linux")
  set(LINUX TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES "kFreeBSD.*")
  set(FREEBSD TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES "kNetBSD.*|NetBSD.*")
  set(NETBSD TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES "kOpenBSD.*|OpenBSD.*")
  set(OPENBSD TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES ".*GNU.*")
  set(GNU TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES ".*BSDI.*")
  set(BSDI TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES "DragonFly.*|FreeBSD")
  set(FREEBSD TRUE)
elseif(CMAKE_SYSTEM_NAME MATCHES "SYSV5.*")
  set(SYSV5 TRUE)
endif()

# ------------------------------------------------------------------------------
# LINUX system call GETTID
# ------------------------------------------------------------------------------
option(CHECK_GETTID "check for the existance of gettid" ON)

if(CHECK_GETTID)
  message(STATUS "Checking for gettid, use '-DCHECK_GETTID=Off' if cross compiling")
  try_compile(GETTID_COMPILE_TEST
    SOURCE_FROM_FILE "check_tid_compilex.c" ${CMAKE_SOURCE_DIR}/cmake/check_tid_compile.c
  )

  if(GETTID_COMPILE_TEST)
    message(STATUS "gettid appears to be available at compile time.")
    add_definitions("-DHAVE_SYS_GETTID=1")
  else()
    message(STATUS "gettid does NOT appear to be available at compile time.")
  endif()
endif()

# ------------------------------------------------------------------------------
# user options
# ------------------------------------------------------------------------------

option(USE_JEMALLOC "use jemalloc memory allocator" OFF)

option(USE_MIMALLOC "use mimalloc memory allocator (mutually exclusive with jemalloc)" ON)

# mimalloc and jemalloc both override the global malloc/free; only one can be
# linked into the process. Selecting mimalloc therefore disables jemalloc.
if(USE_MIMALLOC)
  if(USE_JEMALLOC)
    message(STATUS "USE_MIMALLOC is ON -> disabling USE_JEMALLOC (allocators are mutually exclusive)")
  endif()
  set(USE_JEMALLOC OFF CACHE BOOL "use jemalloc memory allocator" FORCE)
endif()

option(USE_LIBUNWIND "use libunwind for stack traces" ON)

option(USE_BUILD_ID_READER "Add code to read arangod's build-id from within arangod" ON)

if(USE_BUILD_ID_READER)
  add_definitions(-DUSE_BUILD_ID_READER=true)
else()
  add_definitions(-DUSE_BUILD_ID_READER=false)
endif()

# Guess whether we're using mold. Please note that we need to add "-Wl," in front of
# the linker flags and ensure that we pass them as seperate arguments, ie pass as one
# string. Other CMAKE will group the arguments wrongly.
set(mold_test_flags " --version ${CMAKE_EXE_LINKER_FLAGS}")
string(REPLACE " " " -Wl," mold_test_flags "${mold_test_flags}")

execute_process(
  COMMAND "${CMAKE_CXX_COMPILER} ${mold_test_flags}"
  OUTPUT_VARIABLE LINKER_VERSION_OUT)

if(LINKER_VERSION_OUT MATCHES ^mold)
  SET(LINKER_IS_MOLD TRUE)
  message(STATUS "Using MOLD")
else()
  SET(LINKER_IS_MOLD FALSE)
  message(STATUS "Not using MOLD")
endif()

# mold doesn't support the linker scripts currently used for the build id reader, and will result in the error
# mold: fatal: /home/tobias/Documents/ArangoDB/arangodb/arangodb/lib/BuildId/BuildId.ld:1: build_id_start = ADDR(.note.gnu.build-id);
# ^ unknown linker script token
# . Let's warn about this early, and how to work around it:
if(LINKER_IS_MOLD AND USE_BUILD_ID_READER)
  message(SEND_ERROR "It looks like you're using mold as a linker. That doesn't work together with USE_BUILD_ID_READER. Either disable USE_BUILD_ID_READER, or use another linker.")
endif()

# ###############################################################################
# # EXTERNAL PROGRAMS
# ###############################################################################
set(MAKE make)

find_package(PythonInterp 3 EXACT REQUIRED)

set($ENV{PYTHON_EXECUTABLE} ${PYTHON_EXECUTABLE})
execute_process(
  COMMAND ${PYTHON_EXECUTABLE} -c "from shutil import which"
  RESULT_VARIABLE EXIT_CODE
  OUTPUT_QUIET
)

if(NOT "${EXIT_CODE}" EQUAL "0")
  message(FATAL_ERROR "python shutil.which package is required! ")
endif()

# FIXME the build containers seem to have a
# /usr/bin/ch(mod|own) to prevent the search
# to find those files the NO_DEFAULT_PATH
# argument is passed
find_program(MAKE make gmake)

include(ProcessorCount)
ProcessorCount(NPROC)
if(NPROC EQUAL 0)
  set(NPROC 1)
endif()
set(MAKE_JOBS "-j${NPROC}" CACHE STRING "Parallel job flag for external project make invocations")

find_program(
  CHMOD_EXECUTABLE chmod
  PATHS "/bin/" "/usr/bin/"
  NO_DEFAULT_PATH
)
message(STATUS "chmod found in ${CHMOD_EXECUTABLE}")
find_program(
  CHOWN_EXECUTABLE chown
  PATHS "/bin" "/usr/bin"
  NO_DEFAULT_PATH
)
message(STATUS "chown found in ${CHOWN_EXECUTABLE}")

# ###############################################################################
# # ARCHITECTURE
# ###############################################################################
math(EXPR BITS "8*${CMAKE_SIZEOF_VOID_P}")

# ###############################################################################
# # COMPILER FEATURES
# ###############################################################################
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  set(CMAKE_COMPILER_IS_CLANG 1)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
  set(CMAKE_COMPILER_IS_CLANG 1)
endif()

set(BASE_FLAGS "" CACHE STRING "base flags")
set(BASE_C_FLAGS "${CMAKE_C_FLAGS}   $ENV{CFLAGS}" CACHE STRING "base C flags")
set(BASE_CXX_FLAGS "${CMAKE_CXX_FLAGS} $ENV{CXXFLAGS}" CACHE STRING "base C++ flags")
set(BASE_LD_FLAGS "$ENV{LDFLAGS}" CACHE STRING "base linker flags")
set(BASE_LIBS "$ENV{LIBS}" CACHE STRING "base libraries")

include(CheckCompilerVersion)

CheckCompilerVersion(
  22.0 # Clang
)

if(CMAKE_COMPILER_IS_CLANG)
  list(APPEND BASE_LIBS atomic)
endif()

# need c++26
# XXX this should really be set on a per target level using cmake compile_features capabilities
set(CMAKE_CXX_STANDARD 26)

# turn off compiler language extensions(e.g. don't use -std=gnu++26, but
# -std=c++26).
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${BASE_LD_FLAGS}")

# need threads
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if(THREADS_HAVE_PTHREAD_ARG)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -pthread")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -pthread")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -pthread")
endif()

# ###############################################################################
# # TARGET ARCHITECTURE
# ###############################################################################
include(OptimizeForArchitecture)
set(BASE_FLAGS "${BASE_FLAGS} ${ARCHITECTURE_OPTIMIZATIONS}")

# ###############################################################################
# # BACKTRACE
# ###############################################################################

# iresearch uses backtrace, so we need to find and link libexecinfo
# for the case that we are on libmusl and not on glibc
find_package(Backtrace)

if(Backtrace_LIBRARY)
  set(BT_LIBS ${Backtrace_LIBRARY} CACHE PATH "Debug Helper libraries")
else()
  set(BT_LIBS "" CACHE PATH "Debug Helper libraries")
endif()

# ###############################################################################
# # ASSEMBLER OPTIMIZATIONS
# ###############################################################################

# Allow to prohibit assembler optimization code explicitly
if(ARCH_AMD64)
  SET(ASM_OPTIMIZATIONS_DEFAULT ON)
else(ARCH_AMD64)
  SET(ASM_OPTIMIZATIONS_DEFAULT OFF)
endif(ARCH_AMD64)

option(ASM_OPTIMIZATIONS "whether hand-optimized assembler code should be used"
  ${ASM_OPTIMIZATIONS_DEFAULT})

if(ASM_OPTIMIZATIONS)
  add_definitions("-DASM_OPTIMIZATIONS=1")
else(ASM_OPTIMIZATIONS)
  add_definitions("-DASM_OPTIMIZATIONS=0")
endif(ASM_OPTIMIZATIONS)

# ###############################################################################
# # MAINTAINER MODE
# ###############################################################################
option(USE_MAINTAINER_MODE
  "whether we want to have assertions and other development features"
  OFF
)

if(USE_MAINTAINER_MODE)
  add_definitions("-DIRESEARCH_DEBUG")

  add_definitions("-DARANGODB_ENABLE_MAINTAINER_MODE=1")

  if((CMAKE_COMPILER_IS_GNUCC OR CMAKE_COMPILER_IS_CLANG) AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_definitions("-D_FORTIFY_SOURCE=3")
  endif()

  # these are required for generateREADME.sh
  find_program(FGREP_EXECUTABLE fgrep)
  find_program(SED_EXECUTABLE sed)
  find_program(AWK_EXECUTABLE awk)
endif()

# flex and bison are required to generate the AQL lexer/parser from
# arangod/Aql/Parser/tokens.ll and arangod/Aql/Parser/grammar.y.
# Bison >= 3.0 (Jul 2013) is required at least for the `error=<category>`
# --warnings syntax we pass was added in 3.0.
# Flex >= 2.6.0 (Sep 2015) is the oldest we have actually tested; 2.6.4
# (May 2017) is still the latest release. Older 2.5.x may also work but
# is not exercised.
find_package(FLEX 2.6 REQUIRED)
find_package(BISON 3.0 REQUIRED)

option(USE_GOOGLE_TESTS "Compile C++ unit tests" ON)

if(USE_GOOGLE_TESTS)
  add_definitions("-DARANGODB_USE_GOOGLE_TESTS=1")
endif()

################################################################################
## clang-tidy (static analysis during the build)
################################################################################
#
# When USE_CLANG_TIDY is ON, clang-tidy runs on every first-party C++
# translation unit as it is compiled, via the CXX_CLANG_TIDY target property.
# This is separate from utils/clang-tidy.sh (which runs clang-tidy standalone
# over compile_commands.json); both read the same check configuration from the
# .clang-tidy files, so results are consistent.
#
# * The default is OFF.
#   Rationale: it's expensive (†), plus, at the time of this writing, we get a
#   bunch of warnings.
# * The configuration for checks and header filters is part of .clang-tidy, not
#   cmake.
# * The 3rdParty subdirectories are excluded: CMAKE_CXX_CLANG_TIDY is set after
#   add_subdirectory(3rdParty), so it's not inherited by it.
# * Note that clang-tidy gets passed the very same flags as the compiler. If
#   a different compiler than clang is used, it might not understand everything.
#
# (†) On my machine, compiling (only) arango_aql takes ~150s. Running clang-tidy
#     on the same files takes ~530s. Which means a build time
#     increase of about factor 4.5. This was with ccache disabled, -j32,
#     and arango_aql contained 345 translation units.
#     Of course, YMMV, and don't extrapolate it for a full build, as 3rdParty
#     libraries are not checked. It's just here to give a rough idea.
option(USE_CLANG_TIDY "run clang-tidy on first-party sources during the build" OFF)

if(USE_CLANG_TIDY)
  find_program(CLANG_TIDY_EXE NAMES clang-tidy DOC "Path to clang-tidy executable")
  if(NOT CLANG_TIDY_EXE)
    # Don't skip checks if they've been requested
    message(FATAL_ERROR
      "USE_CLANG_TIDY is ON but clang-tidy was not found on PATH. Install it "
      "(the pinned toolchain ships a matching clang-tidy), or reconfigure with "
      "-DUSE_CLANG_TIDY=OFF.")
  endif()
  message(STATUS "clang-tidy enabled for first-party targets: ${CLANG_TIDY_EXE}")
  if(NOT CMAKE_COMPILER_IS_CLANG)
    # clang-tidy still runs (CMake passes --driver-mode=g++), but the clang
    # front-end may not understand every compiler-specific flag/pragma, so
    # results can differ from a real clang build.
    message(WARNING
      "USE_CLANG_TIDY is ON but the C++ compiler is not clang "
      "(${CMAKE_CXX_COMPILER_ID}). clang-tidy uses a clang front-end; some "
      "compiler-specific flags may be misparsed and results may differ. "
      "Building with clang is recommended when running clang-tidy.")
  endif()
  # --quiet suppresses the per-file "N warnings generated" summary lines. Checks
  # and header filtering come from the .clang-tidy files (one source of truth),
  # so they are intentionally not passed on the command line here.
  set(CLANG_TIDY_COMMAND "${CLANG_TIDY_EXE}" "--quiet")
endif()

include(debugInformation)

# ###############################################################################
# # FAILURE TESTS
# ###############################################################################
option(USE_FAILURE_TESTS
  "whether we want to have failure tests compiled in"
  OFF
)

if(USE_FAILURE_TESTS)
  add_definitions("-DARANGODB_ENABLE_FAILURE_TESTS=1")
endif()

# ###############################################################################
# # INTERPROCEDURAL OPTIMIZATION(LINK TIME OPTIMIZATION)
# ###############################################################################
set(USE_IPO AUTO CACHE STRING "Use interprocedural optimization: ON, OFF or AUTO")
set_property(CACHE USE_IPO PROPERTY STRINGS AUTO ON OFF)

set(IPO_ENABLED False)

# Determine value if IPO_ENABLED from USE_IPO and CMAKE_BUILD_TYPE
if(USE_IPO STREQUAL "AUTO")
  # When USE_IPO=AUTO, enable IPO for optimized / release builds.
  # But to work around a g++ segfault triggered by using both -flto and
  # -fno-devirtualize-functions, we disable IPO when using google tests, because
  # this will set no-devirtualize. See
  # https://gcc.gnu.org/bugzilla/show_bug.cgi?id=91387 and
  # https://gcc.gnu.org/bugzilla/show_bug.cgi?id=91375.
  # So this check may be removed later as soon as we use fixed gcc versions.
  # - Tobias, 2019-08-08
  if(NOT USE_GOOGLE_TESTS AND
    (CMAKE_BUILD_TYPE STREQUAL "Release"
    OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"
    OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel"))
    set(IPO_ENABLED True)
  else()
    set(IPO_ENABLED False)
  endif()
elseif(USE_IPO)
  set(IPO_ENABLED True)
else()
  set(IPO_ENABLED False)
endif()

message(STATUS "IPO_ENABLED: ${IPO_ENABLED}")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ${IPO_ENABLED})

if(IPO_ENABLED)
  add_definitions("-DARANGODB_USE_IPO=1")
endif()

# ###############################################################################
# # LIBRARIES
# ###############################################################################

# ------------------------------------------------------------------------------
# IMPLICIT INCLUDES AND LIBRARY DIRECTORIES
# ------------------------------------------------------------------------------
function(CREATE_FLAGS OUTPUT GLUE)
  set(_TMP_RESULT "")

  foreach(arg ${ARGN})
    set(_TMP_RESULT "${_TMP_RESULT} ${GLUE}${arg}")
  endforeach()

  set(${OUTPUT} "${_TMP_RESULT}" PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------------------
# RESOLV and RT
# ------------------------------------------------------------------------------
set(SYS_LIBS ${SYS_LIBS} resolv rt)

# ------------------------------------------------------------------------------
# JEMALLOC
# ------------------------------------------------------------------------------
option(USE_JEMALLOC_PROF "use jemalloc profiler" ON)
option(USE_JEMALLOC_CHECKS "use jemalloc extended safety checks" ON)

if(USE_JEMALLOC)
  add_definitions("-DARANGODB_HAVE_JEMALLOC=1")
else()
  # Must not compile in profiling stuff if we are not using JEMALLOC
  set(USE_JEMALLOC_PROF OFF)
endif()

if(USE_JEMALLOC_PROF)
  add_definitions("-DUSE_MEMORY_PROFILE=1")
endif()

if(USE_MIMALLOC)
  add_definitions("-DARANGODB_HAVE_MIMALLOC=1")
endif()

# ------------------------------------------------------------------------------
# LIBUNWIND
# ------------------------------------------------------------------------------
if(USE_LIBUNWIND)
  add_definitions("-DARANGODB_HAVE_LIBUNWIND=1")
endif()

# ------------------------------------------------------------------------------
# NDEBUG
# ------------------------------------------------------------------------------
add_definitions(-DNDEBUG)

# ###############################################################################
# # FLAGS
# ###############################################################################
include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)

# Tests whether an argument can be passed to the C compiler without diagnostics,
# and appends it to the first variable if possible.
# If called with multiple arguments, they are tested and possibly appended
# independently.
function(add_c_flags_if_supported var)
  foreach(flag ${ARGN})
    set(flag_var_name "C_COMPILER_SUPPORTS_${flag}")

    # Note that this compiles a test file, also using CMAKE_C_FLAGS, which
    # may thus affect the result.
    # Also note that check_c_compiler_flag *internally caches* the result for
    # per *var_name*, forcing us to use a unique variable for each call with the
    # same option.
    # An alternative(albeit more costly) would be to unset the variable each time.
    check_c_compiler_flag(${flag} "${flag_var_name}")
    set(is_supported ${${flag_var_name}})

    if(is_supported)
      set(${var} "${${var}} ${flag}")
    endif()
  endforeach()

  set(${var} "${${var}}" PARENT_SCOPE)
endfunction()

# Tests whether an argument can be passed to the C++ compiler without diagnostics,
# and appends it to the first variable if possible.
# If called with multiple arguments, they are tested and possibly appended
# independently.
function(add_cxx_flags_if_supported var)
  foreach(flag ${ARGN})
    set(flag_var_name "CXX_COMPILER_SUPPORTS_${flag}")

    # Note that this compiles a test file, also using CMAKE_CXX_FLAGS, which
    # may thus affect the result.
    # Also note that check_cxx_compiler_flag *internally caches* the result for
    # per *var_name*, forcing us to use a unique variable for each call with the
    # same option.
    # An alternative(albeit more costly) would be to unset the variable each time.
    check_cxx_compiler_flag(${flag} "${flag_var_name}")
    set(is_supported ${${flag_var_name}})

    if(is_supported)
      set(${var} "${${var}} ${flag}")
    endif()
  endforeach()

  set(${var} "${${var}}" PARENT_SCOPE)
endfunction()

function(add_compile_warnings_flags)
  if(USE_FAIL_ON_WARNINGS)
    add_compile_options(-Werror -Wno-error=deprecated-declarations)

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      # This option has too many false positives
      add_compile_options(-Wno-error=maybe-uninitialized)

      # This prevents useful partial initializations
      add_compile_options(-Wno-missing-field-initializers)
    endif()
  endif()
endfunction()

if(VERBOSE)
  message(STATUS)
endif()

# compiler options
set(EXTRA_C_FLAGS "")
set(EXTRA_CXX_FLAGS "")

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  message(STATUS "Compiler type GNU: ${CMAKE_CXX_COMPILER}")
  set(BASE_FLAGS "-Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations ${BASE_FLAGS}")
  set(EXTRA_CXX_FLAGS "-Wsuggest-override -Wnon-virtual-dtor")

  if(CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "11.1.0")
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=nonnull")
  endif()

  if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "13.0.0")
    # the following warning types need to be suppressed with newer
    # versions of g++, as they produce a lot of false positives.
    # if the no-error directives are removed, a lot 3rdParty libraries
    # such as date, fmt, and immer cannot be compiled anymore.
    # https://gcc.gnu.org/bugzilla/buglist.cgi?bug_status=__open__&content=stringop-overread&no_redirect=1&product=gcc
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=dangling-reference")
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=array-bounds")
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=overloaded-virtual")
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=stringop-overflow")
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-error=stringop-overread")
  endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(STATUS "Compiler type CLANG: ${CMAKE_CXX_COMPILER}")

  # -Wno-error=unused-command-line-argument is needed otherwise snappy configure step
  # might fails when we use additional compiler flags like fcoverage...
  set(BASE_FLAGS "-Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-error=unused-command-line-argument ${BASE_FLAGS}")
  set(EXTRA_CXX_FLAGS "-Wnon-virtual-dtor")

  if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "11.0")
    # clang 11 and higher supports -Wsuggest-override. older versions don't
    set(EXTRA_CXX_FLAGS "-Wsuggest-override ${EXTRA_CXX_FLAGS}")
  endif()

  if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "19.0")
    # We explicitly want to be able to use field initializers for partial initialization.
    set(EXTRA_CXX_FLAGS "${EXTRA_CXX_FLAGS} -Wno-missing-designated-field-initializers")
  endif()
else()
  # unknown compiler
  message(STATUS "Compiler type UNKNOWN: ${CMAKE_CXX_COMPILER}")
  set(BASE_FLAGS "-Wall ${BASE_FLAGS}")
endif()

# flags for builds without debug symbols
set(NODEBUGINFO_FLAGS "-g0")

# flags for builds with debug symbols
if(USE_MINIMAL_DEBUGINFO)
  # minimal debug symbols
  set(DEBUGINFO_FLAGS "-g1 -gno-column-info -gz")
else()
  # full debug symbols
  set(DEBUGINFO_FLAGS "-g -gz")
endif()

# c
# note: when building one of the build types, CMake will automatically combine
# the base flags from CMAKE_C_FLAGS with build type-specific flags in
# CMAKE_C_FLAGS_${CMAKE_BUILD_TYPE}.
# there is no need to repeat the base flags in the build-type specific flags!
set(CMAKE_C_FLAGS "" CACHE INTERNAL "default C compiler flags")
set(CMAKE_C_FLAGS_DEBUG "${DEBUGINFO_FLAGS} -O0 -D_DEBUG=1" CACHE INTERNAL "C debug flags")
set(CMAKE_C_FLAGS_MINSIZEREL "${NODEBUGINFO_FLAGS} -Os" CACHE INTERNAL "C minimal size flags")
set(CMAKE_C_FLAGS_RELEASE "${NODEBUGINFO_FLAGS} -O3 -fomit-frame-pointer" CACHE INTERNAL "C release flags")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "${DEBUGINFO_FLAGS} -O3 -fno-omit-frame-pointer" CACHE INTERNAL "C release with debug info flags")

# cxx
# note: when building one of the build types, CMake will automatically combine
# the base flags from CMAKE_CXX_FLAGS with build type-specific flags in
# CMAKE_CXX_FLAGS_${CMAKE_BUILD_TYPE}.
# there is no need to repeat the base flags in the build-type specific flags!
set(CMAKE_CXX_FLAGS "" CACHE INTERNAL "default C++ compiler flags")
set(CMAKE_CXX_FLAGS_DEBUG "${DEBUGINFO_FLAGS} -O0 -D_DEBUG=1" CACHE INTERNAL "C++ debug flags")
set(CMAKE_CXX_FLAGS_MINSIZEREL "${NODEBUGINFO_FLAGS} -Os" CACHE INTERNAL "C++ minimal size flags")
set(CMAKE_CXX_FLAGS_RELEASE "${NODEBUGINFO_FLAGS} -O3 -fomit-frame-pointer" CACHE INTERNAL "C++ release flags")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${DEBUGINFO_FLAGS} -O3 -fno-omit-frame-pointer" CACHE INTERNAL "C++ release with debug info flags")

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  # On Darwin -fstandalone-debug is enabled by default, so we don't need
  # to add it for AppleClang.
  set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -fstandalone-debug")
  set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} -fstandalone-debug")
endif()

# put together the final flags
set(CMAKE_C_FLAGS "${BASE_FLAGS} ${BASE_C_FLAGS} ${CMAKE_C_FLAGS} ${EXTRA_C_FLAGS}")
set(CMAKE_CXX_FLAGS "${BASE_FLAGS} ${BASE_CXX_FLAGS} ${CMAKE_CXX_FLAGS} ${EXTRA_CXX_FLAGS}")

if(VERBOSE)
  message(STATUS "Info BASE_FLAGS:     ${BASE_FLAGS}")
  message(STATUS "Info BASE_C_FLAGS:   ${BASE_C_FLAGS}")
  message(STATUS "Info BASE_CXX_FLAGS: ${BASE_CXX_FLAGS}")
  message(STATUS "Info BASE_LD_FLAGS:  ${BASE_LD_FLAGS}")
  message(STATUS "Info BASE_LIBS:      ${BASE_LIBS}")
  message(STATUS)

  message(STATUS "Info EXTRA_C_FLAGS:   ${EXTRA_C_FLAGS}")
  message(STATUS "Info EXTRA_CXX_FLAGS: ${EXTRA_CXX_FLAGS}")
  message(STATUS)

  if(NOT CMAKE_BUILD_TYPE STREQUAL "None")
    message(STATUS "Info CMAKE_C_FLAGS:   ${CMAKE_C_FLAGS}")
    message(STATUS "Info CMAKE_CXX_FLAGS: ${CMAKE_CXX_FLAGS}")
  endif()

  message(STATUS "Info CMAKE_C_FLAGS_${CMAKE_BUILD_TYPE_UPPER}:   ${CMAKE_C_FLAGS_${CMAKE_BUILD_TYPE_UPPER}}")
  message(STATUS "Info CMAKE_CXX_FLAGS_${CMAKE_BUILD_TYPE_UPPER}: ${CMAKE_CXX_FLAGS_${CMAKE_BUILD_TYPE_UPPER}}")

  message(STATUS "Info CMAKE_EXE_LINKER_FLAGS: ${CMAKE_EXE_LINKER_FLAGS}")
  message(STATUS)
endif()

if(ARANGODB_DEBUG_CMAKE)
  get_directory_property(DirDefs DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} COMPILE_DEFINITIONS)

  foreach(d ${DirDefs})
    message(STATUS "Found Define: " ${d})
  endforeach()

  message(STATUS "DirDefs: ${DirDefs}")
endif()

# ###############################################################################
# # OpenSSL
# ###############################################################################
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/VERSIONS")
  message(FATAL_ERROR "expecting ${CMAKE_CURRENT_LIST_DIR}/VERSIONS")
else()
  file(READ "${CMAKE_CURRENT_LIST_DIR}/VERSIONS" ARANGODB_VERSIONS_CONTENT)
  set(TARGET_OS "LINUX")

  if(USE_STRICT_OPENSSL_VERSION)
    set(OPENSSL_VERSION_PATTERN ".*OPENSSL_${TARGET_OS}[ ]+\"([^\"]*).*")
  else()
    set(OPENSSL_VERSION_PATTERN ".*OPENSSL_${TARGET_OS}[ ]+\"([0-9]\.[0-9]\.[^0-9\"]*).*")
  endif()

  string(REGEX MATCH
    "${OPENSSL_VERSION_PATTERN}"
    ARANGODB_REQUIRED_OPENSSL_VERSION
    "${ARANGODB_VERSIONS_CONTENT}")

  if("${CMAKE_MATCH_1}" STREQUAL "")
    message(FATAL_ERROR "expecting OPENSSL_${TARGET_OS} in ${CMAKE_CURRENT_LIST_DIR}/VERSIONS")
  else()
    set(ARANGODB_REQUIRED_OPENSSL_VERSION "${CMAKE_MATCH_1}")

    if(USE_STRICT_OPENSSL_VERSION)
      set(MSG_ARANGODB_REQUIRED_OPENSSL_VERSION "${ARANGODB_REQUIRED_OPENSSL_VERSION}")
    else()
      set(MSG_ARANGODB_REQUIRED_OPENSSL_VERSION "${ARANGODB_REQUIRED_OPENSSL_VERSION}*")
    endif()

    message(STATUS "Required OpenSSL version: ${MSG_ARANGODB_REQUIRED_OPENSSL_VERSION}")
  endif()
endif()

if(NOT DEFINED OPENSSL_ROOT_DIR OR "${OPENSSL_ROOT_DIR}" STREQUAL "")
  if(DEFINED ENV{OPENSSL_ROOT_DIR} AND NOT "$ENV{OPENSSL_ROOT_DIR}" STREQUAL "")
    set(OPENSSL_ROOT_DIR "$ENV{OPENSSL_ROOT_DIR}")
  endif()
else()
  set(ENV{OPENSSL_ROOT_DIR} "${OPENSSL_ROOT_DIR}")
endif()

unset(OPENSSL_FOUND CACHE)
unset(OPENSSL_INCLUDE_DIR CACHE)
unset(OPENSSL_CRYPTO_LIBRARY CACHE)
unset(OPENSSL_SSL_LIBRARY CACHE)
unset(OPENSSL_LIBRARIES CACHE)
unset(OPENSSL_VERSION CACHE)

if(DEFINED OPENSSL_ROOT_DIR AND NOT "${OPENSSL_ROOT_DIR}" STREQUAL "")
  message(STATUS "Use OPENSSL_ROOT_DIR: ${OPENSSL_ROOT_DIR}")
endif()

find_package(OpenSSL REQUIRED)

if(OPENSSL_FOUND AND USE_STRICT_OPENSSL_VERSION)
  if(NOT "${OPENSSL_VERSION}" MATCHES "${ARANGODB_REQUIRED_OPENSSL_VERSION}")
    message(FATAL_ERROR "Wrong OpenSSL version was found: ${OPENSSL_VERSION}! Required version: ${MSG_ARANGODB_REQUIRED_OPENSSL_VERSION}!")
  endif()
endif()

message(STATUS "Use OpenSSL include dir ${OPENSSL_INCLUDE_DIR}")

add_definitions(-DARANGODB_OPENSSL_VERSION=\"${OPENSSL_VERSION}\")
add_definitions(-DARANGODB_OPENSSL_VERSION_MAJOR=${OPENSSL_VERSION_MAJOR})
add_definitions(-DARANGODB_OPENSSL_VERSION_MINOR=${OPENSSL_VERSION_MINOR})

if(OPENSSL_VERSION)
  string(REPLACE "." ";" OPENSSL_VERSION_LIST ${OPENSSL_VERSION})
  list(GET OPENSSL_VERSION_LIST 0 OPENSSL_VERSION_MAJOR)
  list(GET OPENSSL_VERSION_LIST 1 OPENSSL_VERSION_MINOR)

  if("${OPENSSL_VERSION_MAJOR}" GREATER 0 AND "${OPENSSL_VERSION_MINOR}" GREATER 0)
    option(USE_OPENSSL_NO_SSL2
      "do not use OPENSSL_NO_SSL2"
      ON
    )
  else()
    option(USE_OPENSSL_NO_SSL2
      "do not use OPENSSL_NO_SSL2"
      OFF
    )
  endif()
endif()

if(USE_OPENSSL_NO_SSL2)
  add_definitions(-DOPENSSL_NO_SSL2)
endif()

if(USE_FIPS)
  add_definitions(-DUSE_FIPS=1)
  message(STATUS "FIPS provider support enabled")
endif()

# ###############################################################################
# # 3RD PARTY
# ###############################################################################

# ------------------------------------------------------------------------------
# Boost
# ------------------------------------------------------------------------------
add_definitions(-DBOOST_UUID_RANDOM_PROVIDER_FORCE_POSIX=1) # fix random provider
add_definitions(-DBOOST_ALL_NO_LIB=1) # disable boost autolink on windows
add_subdirectory(3rdParty EXCLUDE_FROM_ALL) # TODO: specific includes

add_definitions("-DARANGODB_BOOST_VERSION=\"${BOOST_VERSION}\"")

# ------------------------------------------------------------------------------
# ZLIB
# ------------------------------------------------------------------------------
add_definitions("-DARANGODB_ZLIB_VERSION=\"${ZLIB_VERSION}\"")
link_directories("${PROJECT_BINARY_DIR}/bin")

# ------------------------------------------------------------------------------
# FAISS
# ------------------------------------------------------------------------------
find_package(ZLIB REQUIRED) # TODO should be removed, see ZLIB above

# This is hardcoded since we know exactly with which OpenMP version we want to build
add_definitions(-DARANGODB_OPENMP_VERSION="5.1")

if(STATIC_EXECUTABLES)
  # These variables are used when linking BIN_ARANGOD
  # and are specific for how we build our docker build
  # containers
  # TODO avoid hard coded paths
  if(ARCH_AMD64)
    set(LAPACK_LIBRARIES "/usr/lib/x86_64-linux-gnu/lapack/liblapack.a" CACHE PATH "LAPACK static library path")
    set(BLAS_LIBRARIES "/usr/lib/x86_64-linux-gnu/libblas.a" CACHE PATH "BLAS static library path")
  else()
    set(LAPACK_LIBRARIES "/usr/lib/aarch64-linux-gnu/lapack/liblapack.a" CACHE PATH "LAPACK static library path")
    set(BLAS_LIBRARIES "/usr/lib/aarch64-linux-gnu/libblas.a" CACHE PATH "BLAS static library path")
  endif()

  message(STATUS "LAPACK: ${LAPACK_LIBRARIES}")
  message(STATUS "BLAS: ${BLAS_LIBRARIES}")

  # faiss must be built with LLVM's libomp: clang generates no OpenMP code for
  # libgomp
  # The build image provides a static libomp in /opt/omp
  find_library(LIBOMP omp PATHS /opt/omp NO_DEFAULT_PATH)
  if(NOT LIBOMP)
    message(FATAL_ERROR "libomp.a not found in /opt/omp")
  endif()
  message(STATUS "Using static libomp: ${LIBOMP}")

  set(OpenMP_C_FLAGS "-fopenmp=libomp")
  set(OpenMP_CXX_FLAGS "-fopenmp=libomp")
  set(OpenMP_C_LIB_NAMES "omp;pthread")
  set(OpenMP_CXX_LIB_NAMES "omp;pthread")
  set(OpenMP_omp_LIBRARY "${LIBOMP}")
  set(OpenMP_pthread_LIBRARY "pthread")

  if(USE_FIPS)
    # Ask the compiler that links (it knows its GCC installation's libgfortran)
    # rather than a gfortran driver, which the build image does not ship.
    execute_process(
      COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libgfortran.a
      OUTPUT_VARIABLE GFORTRAN_STATIC
      OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE GFORTRAN_RESULT
    )
    if(GFORTRAN_RESULT OR NOT EXISTS "${GFORTRAN_STATIC}")
      message(FATAL_ERROR "Static libgfortran not found (required for USE_FIPS).")
    endif()
    message(STATUS "Using static libgfortran: ${GFORTRAN_STATIC}")
    set(FAISS_EXE_LINKER_FLAGS "-fopenmp=libomp -L/opt/omp ${LAPACK_LIBRARIES} ${GFORTRAN_STATIC}")
  else()
    set(FAISS_EXE_LINKER_FLAGS "-fopenmp=libomp -L/opt/omp -llapack -lgfortran")
  endif()
else()
  set(BLA_STATIC Off)
  set(BLA_VENDOR OpenBLAS)

  # clang generates OpenMP code only for libomp, so let FindOpenMP pick the
  find_package(OpenMP REQUIRED)

  message(STATUS "OpenMP_CXX_VERSION: ${OpenMP_CXX_VERSION}")
  message(STATUS "OpenMP_CXX_FLAGS: ${OpenMP_CXX_FLAGS}")
  message(STATUS "OpenMP_CXX_LIB_NAMES: ${OpenMP_CXX_LIB_NAMES}")
  message(STATUS "OpenMP_omp_LIBRARY: ${OpenMP_omp_LIBRARY}")
  message(STATUS "OpenMP_CXX_LIBRARIES: ${OpenMP_CXX_LIBRARIES}")

  find_package(LAPACK)
  find_package(BLAS)

  set(FAISS_EXE_LINKER_FLAGS "${OpenMP_CXX_FLAGS}")

  foreach(lapack_lib ${LAPACK_LIBRARIES})
    message(STATUS "Using LAPACK library: ${lapack_lib}")
    set(FAISS_EXE_LINKER_FLAGS "${FAISS_EXE_LINKER_FLAGS} ${lapack_lib}")
  endforeach()
endif()

# It could be so easy if add_subdirectory allowed to pass variables
# Instead be need to save the original, modify, add, and restore
# thew flags.
set(CMAKE_EXE_LINKER_FLAGS_ORIG "${CMAKE_EXE_LINKER_FLAGS}")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${FAISS_EXE_LINKER_FLAGS}")

set(FAISS_ENABLE_GPU OFF CACHE BOOL "Disable GPU optimizations")
set(FAISS_ENABLE_PYTHON OFF CACHE BOOL "Disable Python bindings")
set(FAISS_ENABLE_RAFT OFF CACHE BOOL "Disable RAFT")
set(BUILD_TESTING OFF CACHE BOOL "Disable FAISS tests" FORCE)

# Select faiss SIMD kernels at runtime based on the CPU.
set(FAISS_OPT_LEVEL "dd" CACHE STRING "FAISS SIMD level" FORCE)

add_subdirectory(3rdParty/faiss EXCLUDE_FROM_ALL)

add_library(faiss_interface INTERFACE)
target_include_directories(faiss_interface SYSTEM INTERFACE ${PROJECT_SOURCE_DIR}/3rdParty/faiss)

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS_ORIG}")

# ------------------------------------------------------------------------------
# RocksDB
# ------------------------------------------------------------------------------
add_dependencies(rocksdb snappy)

if(USE_JEMALLOC)
  add_dependencies(rocksdb jemalloc_build)
  link_directories("${JEMALLOC_HOME}/lib")
endif()

# ------------------------------------------------------------------------------
# VELOCYPACK
# ------------------------------------------------------------------------------
add_definitions("-DVELOCYPACK_XXHASH=1")

# ------------------------------------------------------------------------------
# V8
# ------------------------------------------------------------------------------
set(V8_LINK_DIRECTORIES "${LINK_DIRECTORIES}" CACHE INTERNAL "" FORCE)
add_definitions("-DARANGODB_V8_VERSION=\"${V8_VERSION}\"")

foreach(LINK_DIR ${V8_LINK_DIRECTORIES})
  link_directories("${LINK_DIR}")
endforeach()

################################################################################
## PATHS, installation, packages
################################################################################

add_subdirectory(Documentation)
include(ArangoDBInstall)

################################################################################
## ERRORS FILES
################################################################################

# If "make clean" removes these files, afterwards neither "make" nor "cmake" work any more.
set_directory_properties(PROPERTIES CLEAN_NO_CUSTOM "On")

# js/common/bootstrap/errors.js is generated from the same errors.dat, but it
# is committed because the JavaScript files are used from the source tree;
# scripts/ci/check-generated-files.sh checks that it is up to date.
set(ERROR_FILES
  lib/Basics/voc-errors.h
  lib/Basics/error-registry.h
)

set(ERROR_FILES_GEN)
set(ERRORS_DAT lib/Basics/errors.dat)

foreach(m IN LISTS ERROR_FILES)
  get_filename_component(GEN_BASENAME "${m}" NAME)

  add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/${m}
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/utils/generateErrorfile.py ${CMAKE_SOURCE_DIR}/${ERRORS_DAT} ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp ${CMAKE_BINARY_DIR}/${m}
    COMMAND ${CMAKE_COMMAND} -E remove ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp
    DEPENDS ${CMAKE_SOURCE_DIR}/${ERRORS_DAT} ${CMAKE_SOURCE_DIR}/utils/generateErrorfile.py
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Building errors file ${m}"
    VERBATIM
  )

  list(APPEND ERROR_FILES_GEN ${CMAKE_BINARY_DIR}/${m})
endforeach()

add_custom_target(errorfiles ALL DEPENDS ${ERROR_FILES_GEN})

# Error files for the drivers (TypeScript, Python, Go), made in the build
# directory only (error-files/), never installed or packaged, and checked
# against errors.dat by utils/checkErrorFiles.py. AUTO (the default) makes
# them for release and nightly builds, decided anew at every configure.
set(GENERATE_ERROR_FILES_OTHER_LANGUAGES AUTO CACHE STRING
  "generate the error files for the drivers (TypeScript, Python, Go): AUTO (release and nightly builds), ON or OFF")
set_property(CACHE GENERATE_ERROR_FILES_OTHER_LANGUAGES PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${GENERATE_ERROR_FILES_OTHER_LANGUAGES}" DRIVER_ERROR_FILES_MODE)
if(DRIVER_ERROR_FILES_MODE STREQUAL "AUTO")
  if(BUILD_REPO_INFO STREQUAL "release" OR BUILD_REPO_INFO STREQUAL "nightly")
    set(DRIVER_ERROR_FILES_ENABLED ON)
  else()
    set(DRIVER_ERROR_FILES_ENABLED OFF)
  endif()
elseif(DRIVER_ERROR_FILES_MODE MATCHES "^(ON|TRUE|YES|1)$")
  set(DRIVER_ERROR_FILES_ENABLED ON)
elseif(DRIVER_ERROR_FILES_MODE MATCHES "^(OFF|FALSE|NO|0)$")
  set(DRIVER_ERROR_FILES_ENABLED OFF)
else()
  message(FATAL_ERROR "GENERATE_ERROR_FILES_OTHER_LANGUAGES must be AUTO, ON or OFF, got '${GENERATE_ERROR_FILES_OTHER_LANGUAGES}'")
endif()
message(STATUS "Driver error files (GENERATE_ERROR_FILES_OTHER_LANGUAGES=${GENERATE_ERROR_FILES_OTHER_LANGUAGES}): ${DRIVER_ERROR_FILES_ENABLED}")

if(DRIVER_ERROR_FILES_ENABLED)
  set(DRIVER_ERROR_FILES_DIR ${CMAKE_BINARY_DIR}/error-files)
  set(DRIVER_ERROR_FILES)
  foreach(f errors.ts errno.py error.go)
    add_custom_command(
      OUTPUT ${DRIVER_ERROR_FILES_DIR}/${f}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${DRIVER_ERROR_FILES_DIR}
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/utils/generateErrorfile.py ${CMAKE_SOURCE_DIR}/${ERRORS_DAT} ${DRIVER_ERROR_FILES_DIR}/${f}.tmp ${ARANGODB_VERSION}
      COMMAND ${CMAKE_COMMAND} -E rename ${DRIVER_ERROR_FILES_DIR}/${f}.tmp ${DRIVER_ERROR_FILES_DIR}/${f}
      DEPENDS ${CMAKE_SOURCE_DIR}/${ERRORS_DAT} ${CMAKE_SOURCE_DIR}/utils/generateErrorfile.py ${ARANGODB_VERSION_FILE}
      COMMENT "Building driver error file ${f}"
      VERBATIM
    )
    list(APPEND DRIVER_ERROR_FILES ${DRIVER_ERROR_FILES_DIR}/${f})
  endforeach()

  add_custom_command(
    OUTPUT ${DRIVER_ERROR_FILES_DIR}/checked.stamp
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/utils/checkErrorFiles.py ${CMAKE_SOURCE_DIR}/${ERRORS_DAT} ${DRIVER_ERROR_FILES} --stamp ${DRIVER_ERROR_FILES_DIR}/checked.stamp
    DEPENDS ${DRIVER_ERROR_FILES} ${CMAKE_SOURCE_DIR}/utils/checkErrorFiles.py
    COMMENT "Checking driver error files"
    VERBATIM
  )
  add_custom_target(drivererrorfiles ALL DEPENDS ${DRIVER_ERROR_FILES_DIR}/checked.stamp)
endif()

set(EXIT_CODE_FILES
  lib/Basics/exitcodes.h
  js/common/bootstrap/exitcodes.js
)

set(EXIT_CODE_FILES_GEN)
set(EXIT_CODES_DAT lib/Basics/exitcodes.dat)

foreach(m IN LISTS EXIT_CODE_FILES)
  get_filename_component(GEN_BASENAME "${m}" NAME)
  add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/${m}
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/utils/generateExitCodesFiles.py ${CMAKE_SOURCE_DIR}/${EXIT_CODES_DAT} ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp ${CMAKE_BINARY_DIR}/${m}
    COMMAND ${CMAKE_COMMAND} -E remove ${CMAKE_BINARY_DIR}/${GEN_BASENAME}.tmp
    DEPENDS ${CMAKE_SOURCE_DIR}/${EXIT_CODES_DAT} ${CMAKE_SOURCE_DIR}/utils/generateExitCodesFiles.py
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Building exitcode file ${m}"
    VERBATIM
  )

  list(APPEND EXIT_CODE_FILES_GEN ${CMAKE_BINARY_DIR}/${m})
endforeach()

add_custom_target(exitcodefiles ALL DEPENDS ${EXIT_CODE_FILES_GEN})

# ###############################################################################
# # SUB-PROJECTS
# ###############################################################################
list(INSERT SYSTEM_LIBRARIES 0
  ${BT_LIBS}
  ${ZLIB_LIBS}
  ${ICU_LIBS}
  ${ICU64_LIBS}
  ${OPENSSL_LIBRARIES}
  ${BASE_LIBS}
  ${SYS_LIBS}
  ${CMAKE_DL_LIBS}
  ${CMAKE_THREAD_LIBS_INIT}
)

# Enable clang-tidy for first-party code. Set here -- after the 3rdParty and
# faiss subdirectories above -- so they do not inherit the CXX_CLANG_TIDY
# property. Everything configured from here on (lib, including lib/iresearch,
# client-tools, arangod, enterprise) inherits it. See the USE_CLANG_TIDY block
# earlier.
if(USE_CLANG_TIDY)
  set(CMAKE_CXX_CLANG_TIDY ${CLANG_TIDY_COMMAND})
endif()

add_subdirectory(lib)
add_subdirectory(client-tools)
add_subdirectory(arangod)

if(USE_GOOGLE_TESTS)
  add_subdirectory(tests)
endif()

add_custom_target(packages
  DEPENDS ${PACKAGES_LIST}
)

add_custom_target(copy_packages
  DEPENDS ${COPY_PACKAGES_LIST}
)

add_custom_target(clean_packages
  DEPENDS ${CLEAN_PACKAGES_LIST}
)

add_custom_target(clean_autogenerated_files
  DEPENDS ${CLEAN_AUTOGENERATED_FILES}
)

message(STATUS "building for git revision: ${ARANGODB_BUILD_REPOSITORY}")

if(USE_ENTERPRISE)
  add_definitions("-DUSE_ENTERPRISE=1")
  add_subdirectory(enterprise)
endif()

add_custom_target(arangodb
  DEPENDS arangod client-tools)

add_subdirectory(utils/gdb-pretty-printers/immer/test)

# Generate JS_SHA1SUM.txt over everything installed into the JS directory.
# Declared last on purpose: install rules run in declaration order (CMP0082),
# so this executes after every other install rule — including the client-tools
# and enterprise JS files added by the add_subdirectory calls above — and the
# checksum always matches the final installed tree.
install(CODE "set(ARANGODB_INSTALLED_JS_DIR \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATAROOTDIR_ARANGO}/${ARANGODB_JS_VERSION}\")")
install(SCRIPT ${CMAKE_SOURCE_DIR}/cmake/GenerateJsSha1Sum.cmake)

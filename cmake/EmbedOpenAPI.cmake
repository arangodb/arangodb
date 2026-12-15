# Usage: cmake -DSRC=<openapi-*.json> -DDST=<file.csx> -DARANGODB_VERSION=<version> -P EmbedOpenAPI.cmake
#
# Writes the OpenAPI specification SRC to DST as a comma-separated list of hex
# bytes for embedding into arangod. info.version becomes
# "<ARANGODB_VERSION> (<label>)", keeping the label in parentheses from SRC,
# so the version always comes from ARANGO-VERSION.

file(READ "${SRC}" spec)
string(JSON old ERROR_VARIABLE error GET "${spec}" info version)
if(error)
  message(FATAL_ERROR "${SRC}: no info.version (${error})")
endif()
set(label "")
if(old MATCHES " (\\([^)]*\\))$")
  set(label " ${CMAKE_MATCH_1}")
endif()
set(new "${ARANGODB_VERSION}${label}")

# Replace only the first occurrence of the old value, so every other byte of
# the specification stays as it is, then check it was the one in info.version.
string(FIND "${spec}" "\"${old}\"" pos)
string(LENGTH "\"${old}\"" len)
math(EXPR after "${pos} + ${len}")
string(SUBSTRING "${spec}" 0 ${pos} head)
string(SUBSTRING "${spec}" ${after} -1 tail)
set(spec "${head}\"${new}\"${tail}")
string(JSON check GET "${spec}" info version)
if(NOT check STREQUAL new)
  message(FATAL_ERROR "${SRC}: could not set info.version")
endif()

# file(READ ... HEX) reads files only, so the versioned spec goes through one
file(WRITE "${DST}.json" "${spec}")
file(READ "${DST}.json" hex HEX)
string(REGEX REPLACE "(..)" "0x\\1, " hex "${hex}")
file(WRITE "${DST}" "${hex}")

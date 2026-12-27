#!/usr/bin/env python3
from __future__ import print_function
import csv, sys, os.path, re, io

# wrap text after x characters
def wrap(string, width=80, ind1=0, ind2=0, prefix=''):
  string = prefix + ind1 * " " + string
  newstring = ""
  string = string.replace("\n", " ")

  while len(string) > width:
    marker = width - 1
    while not string[marker].isspace():
      marker = marker - 1

    newline = string[0:marker] + "\n"
    newstring = newstring + newline
    string = prefix + ind2 * " " + string[marker + 1:]

  return newstring + string

def shortName(error):
  return error[0][len("ERROR_"):] if error[0].startswith("ERROR_") else error[0]

def to_camel_case(snake_str):
  return "".join(x.capitalize() for x in snake_str.lower().split("_"))

def oneLine(string):
  return " ".join(string.split())

# generate Go file from errors (error.go, for the Go driver)
def genGoFile(errors, version):
  names = ["Err" + to_camel_case(shortName(e)) for e in errors]
  out = "// auto-generated file generated from errors.dat\n"\
      + "\n"\
      + f"// ArangoDB {version}\n"\
      + "\n"\
      + "package driver\n"\
      + "\n"\
      + "const (\n"
  for name, e in zip(names, errors):
    out += f"\t// {oneLine(e[2])}\n"
    out += f"\t{name} = {e[1]}\n"
  out += ")\n"
  return out

# generate TypeScript file from errors (errors.ts, for the JavaScript driver)
def genTsFile(errors, version):
  out = prologue\
      + f"/// ArangoDB {version}\n"\
      + "\n"
  for e in errors:
    out += f"export const {e[0]} = {e[1]};\n"

  out += "\nexport const errors = {\n"
  for e in errors:
    out += f"  {e[0]}: {{ code: {e[1]}, message: {quotedErrorMessage(e)} }},\n"
  out += "} as const;\n"

  out += """
export type ErrorType = keyof typeof errors;

export function fromCode(code: number): ErrorType {
  for (const [key, value] of Object.entries(errors)) {
    if (value.code === code) {
      return key as ErrorType;
    }
  }
  return "ERROR_FAILED";
}
"""
  return out

# generate javascript file from errors
def genJsFile(errors):
  jslint = "/*jshint maxlen: 240 */\n\n"

  out = jslint \
      + prologue\
      + "(function () {\n"\
      + "  \"use strict\";\n"\
      + "  var internal = require(\"internal\");\n"\
      + "\n"\
      + "  internal.errors = {\n"

  # print individual errors
  i = 0
  for e in errors:
    name = "\"" + e[0] + "\""
    msg  = e[2].replace("\n", " ").replace("\\", "").replace("\"", "\\\"")
    out = out\
        + "    " + name.ljust(30) + " : { \"code\" : " + e[1] + ", \"message\" : \"" + msg + "\" }"

    i = i + 1

    if i < len(errors):
      out = out + ",\n"
    else:
      out = out + "\n"


  out = out\
      + "  };\n"\
      + "\n"\
      + "  // For compatibility with <= 3.3\n"\
      + "  internal.errors.ERROR_ARANGO_COLLECTION_NOT_FOUND = internal.errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND;\n"\
      + "}());\n"\
      + "\n"

  return out

# generate Python file from errors (errno.py, for the Python driver)
def genPyFile(errors, version):
  out = f'"""ArangoDB {version} error codes, generated from errors.dat by utils/generateErrorfile.py."""\n'
  for e in errors:
    out += f"\n# {oneLine(e[2])}\n{shortName(e)} = {e[1]}\n"
  return out

def quotedErrorMessage(error):
    msg  = error[2].replace("\n", " ").replace("\\", "").replace("\"", "\\\"")
    return "\"" + msg + "\""

def errorName(error):
    return "TRI_" + error[0]

# generate C header file from errors
def genCHeaderFile(errors):
  wiki = "// Error codes and meanings\n"\
       + "// The following errors might be raised when running ArangoDB:\n"

  header = """
#pragma once

#include "Basics/ErrorCode.h"

/* clang-format off */
""" \
           + wiki

  # print individual errors
  for e in errors:
    header = header\
           + "\n"\
           + "/// " + e[1] + ": " + e[0] + "\n"\
           + wrap(e[2], 80, 0, 0, "/// \"") + "\"\n"\
           + wrap(e[3], 80, 0, 0, "/// ") + "\n"\
           + "#define " + errorName(e).ljust(65) + " (::ErrorCode{" + e[1] + "})\n"

  return header

def genErrorRegistryHeaderFile(errors):
    template = """
#pragma once

#include "Basics/voc-errors.h"

/* clang-format off */

namespace frozen {{
template<>
struct elsa<ErrorCode> {{
  constexpr auto operator()(ErrorCode const& value, std::size_t seed) const -> std::size_t {{
    return elsa<int>{{}}.operator()(static_cast<int>(value), seed);
  }}
}};
}}  // namespace frozen

#include <frozen/unordered_map.h>

// for format macro constants, e.g. PRId64
#include <cinttypes>

namespace arangodb::error {{
constexpr static frozen::unordered_map<ErrorCode, const char*, {numErrorMessages}> ErrorMessages = {{
{initializerList}
}};
}}
"""
    initializerList = '\n'.join([
        "    {" + errorName(e) + ",  // " + e[1] + "\n" + \
        "      " + quotedErrorMessage(e) + "},"
        for e in errors
    ])

    return template.format(numErrorMessages = len(errors), initializerList = initializerList)


# define some globals
prologue = "/// auto-generated file generated from errors.dat\n"\
         + "\n"

usage = "usage: {} <sourcefile> <outfile> [<version>]\n"\
        "  outfile: errors.js, voc-errors.h, error-registry.h, or with <version>\n"\
        "  errors.ts, errno.py, error.go (optionally with a .tmp suffix)".format(sys.argv[0])

if len(sys.argv) < 3 or len(sys.argv) > 4:
  print(usage, file=sys.stderr)
  sys.exit(1)

source = sys.argv[1]
version = sys.argv[3] if len(sys.argv) == 4 else None

# read input file

errors = []
with io.open(source, encoding="utf-8", newline=None) as source_fh:
    errors = csv.reader(io.open(source, encoding="utf-8", newline=None))

    errorsList = []

    r1 = re.compile(r'^#.*')

    for e in errors:
      if len(e) == 0:
        continue

      if r1.match(e[0]):
        continue

      if e[0] == "" or e[1] == "" or e[2] == "" or e[3] == "":
        print("invalid error declaration file: {}".format(source), file=sys.stderr)
        sys.exit()

      errorsList.append(e)

outfile = sys.argv[2]
extension = os.path.splitext(outfile)[1]

basename = os.path.basename(outfile)
filename = basename if extension != ".tmp" else os.path.splitext(basename)[0]

generators = {
  "errors.js": genJsFile,
  "voc-errors.h": genCHeaderFile,
  "error-registry.h": genErrorRegistryHeaderFile,
}
# files for the drivers; they name the version, which the committed errors.js
# must not, so that a version bump does not change it
versionedGenerators = {
  "errors.ts": genTsFile,
  "errno.py": genPyFile,
  "error.go": genGoFile,
}

if filename in generators and version is None:
  out = generators[filename](errorsList)
elif filename in versionedGenerators and version is not None:
  out = versionedGenerators[filename](errorsList, version)
else:
  print(usage, file=sys.stderr)
  sys.exit(1)

with io.open(outfile, mode="w", encoding="utf-8", newline="") as out_fh:
    out_fh.write(out)

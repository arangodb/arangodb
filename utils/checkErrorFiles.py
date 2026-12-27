#!/usr/bin/env python3
"""Checks the error files that utils/generateErrorfile.py makes from errors.dat.

--js <errors.js>: the committed errors.js must be exactly what the generator
  makes from errors.dat.
<file>...: driver error files that a build made (errors.ts, errno.py,
  error.go); each error must be in them once, with its code, under a valid
  and unique name, and errno.py must run.

usage: checkErrorFiles.py <errors.dat> [--js <errors.js>] [<file>...] [--stamp <file>]
"""
import csv
import io
import keyword
import os.path
import re
import subprocess
import sys
import tempfile


def read_errors(source):
  errors = []
  with io.open(source, encoding="utf-8", newline=None) as fh:
    for e in csv.reader(fh):
      if len(e) == 0 or e[0].startswith("#"):
        continue
      errors.append((e[0], int(e[1])))
  return errors


def short_name(name):
  return name[len("ERROR_"):] if name.startswith("ERROR_") else name


def camel_case(name):
  return "".join(x.capitalize() for x in name.lower().split("_"))


def collect(pattern, text):
  found = {}
  duplicates = []
  for name, code in re.findall(pattern, text, re.MULTILINE):
    if name in found:
      duplicates.append(name)
    found[name] = int(code)
  return found, duplicates


def compare(what, expected, found, duplicates):
  problems = [f"{what}: {name} defined more than once" for name in duplicates]
  for name, code in expected.items():
    if name not in found:
      problems.append(f"{what}: {name} missing")
    elif found[name] != code:
      problems.append(f"{what}: {name} is {found[name]}, errors.dat says {code}")
  for name in found:
    if name not in expected:
      problems.append(f"{what}: {name} is not in errors.dat")
  return problems


def check_py(text, errors):
  expected = {short_name(n): c for n, c in errors}
  problems = []
  for name in expected:
    if not name.isidentifier() or keyword.iskeyword(name):
      problems.append(f"errno.py: {name} is not a valid Python name")
  namespace = {}
  try:
    exec(compile(text, "errno.py", "exec"), namespace)
  except Exception as ex:  # any error in the generated code
    return problems + [f"errno.py: does not run: {ex}"]
  found = {k: v for k, v in namespace.items()
           if not k.startswith("__") and isinstance(v, int)}
  _, duplicates = collect(r"^(\w+) = (-?\d+)$", text)
  return problems + compare("errno.py", expected, found, duplicates)


def check_ts(text, errors):
  expected = dict(errors)
  found, duplicates = collect(r"^export const (\w+) = (-?\d+);$", text)
  problems = compare("errors.ts constants", expected, found, duplicates)
  found, duplicates = collect(
      r'^  (\w+): \{ code: (-?\d+), message: "(?:[^"\\]|\\.)*" \},$', text)
  problems += compare("errors.ts errors", expected, found, duplicates)
  for token in ("export const errors = {", "} as const;",
                "export function fromCode(code: number): ErrorType {"):
    if token not in text:
      problems.append(f"errors.ts: '{token}' missing")
  if text.count("{") != text.count("}"):
    problems.append("errors.ts: unbalanced braces")
  if "ERROR_FAILED" not in expected:
    problems.append("errors.ts: fromCode falls back to ERROR_FAILED, which errors.dat lacks")
  return problems


def check_go(text, errors):
  expected = {"Err" + camel_case(short_name(n)): c for n, c in errors}
  found, duplicates = collect(r"^\t(\w+) *= (-?\d+)$", text)
  problems = compare("error.go", expected, found, duplicates)
  if len(set(expected)) != len(errors):
    problems.append("error.go: different errors map to the same Go name")
  if not re.search(r"^package driver$", text, re.MULTILINE):
    problems.append("error.go: 'package driver' missing")
  if not re.search(r"^const \($(.|\n)*^\)$", text, re.MULTILINE):
    problems.append("error.go: const block missing")
  return problems


CHECKS = {"errno.py": check_py, "errors.ts": check_ts, "error.go": check_go}


def check_js(source, committed):
  generator = os.path.join(os.path.dirname(os.path.abspath(__file__)), "generateErrorfile.py")
  with tempfile.TemporaryDirectory() as tmp:
    generated = os.path.join(tmp, "errors.js")
    subprocess.run([sys.executable, generator, source, generated], check=True)
    with open(generated, "rb") as a, open(committed, "rb") as b:
      if a.read() == b.read():
        return []
  return [f"{committed} is out of date with {source}, regenerate it with:\n"
          f"  python3 utils/generateErrorfile.py lib/Basics/errors.dat js/common/bootstrap/errors.js"]


def take_option(argv, name):
  if name not in argv:
    return argv, None
  i = argv.index(name)
  if i + 1 >= len(argv):
    raise SystemExit(__doc__)
  return argv[:i] + argv[i + 2:], argv[i + 1]


def main(argv):
  argv, stamp = take_option(argv, "--stamp")
  argv, js = take_option(argv, "--js")
  if len(argv) < 2 or (js is None and len(argv) < 3):
    print(__doc__, file=sys.stderr)
    return 1
  source = argv[1]
  problems = check_js(source, js) if js is not None else []
  errors = read_errors(source)
  for path in argv[2:]:
    name = os.path.basename(path)
    if name not in CHECKS:
      print(f"unknown file {path}", file=sys.stderr)
      return 1
    with io.open(path, encoding="utf-8") as fh:
      problems += CHECKS[name](fh.read(), errors)
  for p in problems:
    print(p, file=sys.stderr)
  if problems:
    return 1
  if stamp:
    with open(stamp, "w") as fh:
      fh.write("ok\n")
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv))

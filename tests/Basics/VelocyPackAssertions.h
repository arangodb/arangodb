////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
////////////////////////////////////////////////////////////////////////////////

#pragma once

#include <gtest/gtest.h>

#include "Basics/VelocyPackHelper.h"

#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/Iterator.h>
#include <velocypack/Slice.h>

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace arangodb::tests {
namespace detail {

inline std::string childPath(std::string const& path, std::string_view key) {
  return path.empty() ? std::string{key} : path + "." + std::string{key};
}

inline std::string describe(velocypack::Slice slice) {
  return slice.isNone() ? "<none>" : slice.toJson();
}

inline bool sameLeaf(velocypack::Slice expected, velocypack::Slice actual) {
  // 2 and 2.0 differ, integer encodings don't
  if (!(expected.isInteger() && actual.isInteger()) &&
      expected.type() != actual.type()) {
    return false;
  }
  return basics::VelocyPackHelper::equal(expected, actual, /*useUTF8*/ false);
}

inline void collectVPackDiffs(velocypack::Slice expected,
                              velocypack::Slice actual, std::string const& path,
                              std::vector<std::string>& diffs) {
  if (expected.isObject() && actual.isObject()) {
    std::set<std::string_view> seenExpected;
    for (auto pair : velocypack::ObjectIterator(expected)) {
      auto const key = pair.key.stringView();
      if (!seenExpected.insert(key).second) {
        diffs.push_back(childPath(path, key) + ": duplicate in expected");
      } else if (auto const other = actual.get(key); other.isNone()) {
        diffs.push_back(childPath(path, key) + ": missing");
      } else {
        collectVPackDiffs(pair.value, other, childPath(path, key), diffs);
      }
    }
    std::set<std::string_view> seenActual;
    for (auto pair : velocypack::ObjectIterator(actual)) {
      auto const key = pair.key.stringView();
      if (!seenActual.insert(key).second) {
        diffs.push_back(childPath(path, key) + ": duplicate in actual");
      } else if (expected.get(key).isNone()) {
        diffs.push_back(childPath(path, key) + ": unexpected " +
                        pair.value.toJson());
      }
    }
    return;
  }
  auto const mismatch = [&] {
    diffs.push_back((path.empty() ? "<root>" : path) + ": expected " +
                    describe(expected) + ", actual " + describe(actual));
  };
  if (expected.isArray() && actual.isArray()) {
    // equal() treats a missing element as null
    if (expected.length() != actual.length()) {
      mismatch();
      return;
    }
    for (velocypack::ValueLength i = 0; i < expected.length(); ++i) {
      collectVPackDiffs(expected.at(i), actual.at(i),
                        path + "[" + std::to_string(i) + "]", diffs);
    }
    return;
  }
  if (!sameLeaf(expected, actual)) {
    mismatch();
  }
}

}  // namespace detail

// stricter than VelocyPackHelper::equal, lists every path that differs
inline ::testing::AssertionResult EqualsVPack(velocypack::Slice expected,
                                              velocypack::Slice actual) {
  std::vector<std::string> diffs;
  detail::collectVPackDiffs(expected, actual, "", diffs);
  if (diffs.empty()) {
    return ::testing::AssertionSuccess();
  }
  auto failure = ::testing::AssertionFailure() << "differs at";
  for (auto const& diff : diffs) {
    failure << "\n  " << diff;
  }
  return failure << "\nexpected " << detail::describe(expected) << "\n  actual "
                 << detail::describe(actual);
}

inline velocypack::Builder withoutKeys(velocypack::Slice object,
                                       std::vector<std::string> const& keys) {
  for (auto const& key : keys) {
    if (!object.hasKey(key)) {
      ADD_FAILURE() << "no key " << key << " to strip from " << object.toJson();
    }
  }
  return velocypack::Collection::remove(object, keys);
}

}  // namespace arangodb::tests

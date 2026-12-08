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
///
////////////////////////////////////////////////////////////////////////////////
#include "RestHandler/CollectionSampleRequest.h"

#include "Basics/voc-errors.h"
#include "Inspection/VPack.h"

#include <absl/strings/str_cat.h>

#include <charconv>

namespace arangodb {
namespace {

struct DecimalUint64Transformer {
  using SerializedType = std::string;

  auto toSerialized(std::uint64_t value, std::string& result) const
      -> inspection::Status {
    result = formatSampleSeed(value);
    return {};
  }

  auto fromSerialized(std::string const& text, std::uint64_t& result) const
      -> inspection::Status {
    auto const* end = text.data() + text.size();
    auto const [stop, error] = std::from_chars(text.data(), end, result);
    if (text.empty() || error != std::errc{} || stop != end) {
      return {"must be an unsigned 64-bit integer in decimal notation"};
    }
    return {};
  }
};

auto checkCountLimit(std::uint64_t count, CollectionSampleLimits const& limits)
    -> inspection::Status {
  if (count > limits.maxCount) {
    return {absl::StrCat("must not be greater than ", limits.maxCount,
                         ", the value of --collection-sample.max-count")};
  }
  return {};
}

}  // namespace

template<class Inspector>
auto inspect(Inspector& f, CollectionSampleFormat& x) {
  return f.enumeration(x).values(CollectionSampleFormat::kKeys, "keys");
}

template<class Inspector>
auto inspect(Inspector& f, CollectionSampleRequest& x) {
  if constexpr (Inspector::isLoading) {
    auto const& limits = f.getContext();
    return f.object(x).fields(
        f.field("format", x.format),
        f.field("count", x.count).invariant([&limits](std::uint64_t count) {
          return checkCountLimit(count, limits);
        }),
        f.field("seed", x.seed).transformWith(DecimalUint64Transformer{}),
        f.field("shuffle", x.shuffle).fallback(true));
  } else {
    return f.object(x).fields(
        f.field("format", x.format), f.field("count", x.count),
        f.field("seed", x.seed).transformWith(DecimalUint64Transformer{}),
        f.field("shuffle", x.shuffle));
  }
}

auto formatSampleSeed(std::uint64_t seed) -> std::string {
  return std::to_string(seed);
}

auto parseCollectionSampleRequest(velocypack::Slice body,
                                  CollectionSampleLimits const& limits)
    -> ResultT<CollectionSampleRequest> {
  auto request = CollectionSampleRequest{};
  auto const status = velocypack::deserializeWithStatus(
      body, request, inspection::ParseOptions{}, limits);
  if (!status.ok()) {
    auto message =
        status.path().empty()
            ? status.error()
            : absl::StrCat("attribute '", status.path(), "': ", status.error());
    return Result{TRI_ERROR_BAD_PARAMETER, std::move(message)};
  }
  return request;
}

auto buildShardSampleBody(CollectionSampleFormat format, std::uint64_t count,
                          std::uint64_t seed) -> velocypack::Builder {
  // The Coordinator shuffles the merged result of all shards, which makes a
  // shuffle on the DB-Servers redundant.
  auto request = CollectionSampleRequest{
      .format = format, .count = count, .seed = seed, .shuffle = false};
  auto body = velocypack::Builder{};
  velocypack::serialize(body, request);
  return body;
}

}  // namespace arangodb

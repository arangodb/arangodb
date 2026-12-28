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
#include "VocBase/CollectionSampleOptions.h"

#include "Basics/voc-errors.h"
#include "Inspection/VPack.h"

#include <absl/strings/str_cat.h>

#include <charconv>
#include <optional>
#include <string>

namespace arangodb {
namespace {

// Null leaves the seed unchanged, like a missing attribute: the server then
// uses the seed it drew for the request.
struct DecimalUint64Transformer {
  using SerializedType = std::optional<std::string>;

  auto toSerialized(std::uint64_t value, SerializedType& result) const
      -> inspection::Status {
    result = formatSampleSeed(value);
    return {};
  }

  auto fromSerialized(SerializedType const& text, std::uint64_t& result) const
      -> inspection::Status {
    if (!text.has_value()) {
      return {};
    }
    auto const* end = text->data() + text->size();
    auto const [stop, error] = std::from_chars(text->data(), end, result);
    if (text->empty() || error != std::errc{} || stop != end) {
      return {"must be an unsigned 64-bit integer in decimal notation"};
    }
    return {};
  }
};

auto checkCountLimit(std::uint64_t count, CollectionSampleLimits const& limits)
    -> inspection::Status {
  if (limits.maxCount != 0 && count > limits.maxCount) {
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
auto inspect(Inspector& f, CollectionSampleOptions& x) {
  if constexpr (Inspector::isLoading) {
    auto const& limits = f.getContext();
    return f.object(x).fields(
        f.field("format", x.format),
        f.field("count", x.count).invariant([&limits](std::uint64_t count) {
          return checkCountLimit(count, limits);
        }),
        f.field("seed", x.seed)
            .fallback(f.keep())
            .transformWith(DecimalUint64Transformer{}));
  } else {
    return f.object(x).fields(
        f.field("format", x.format), f.field("count", x.count),
        f.field("seed", x.seed).transformWith(DecimalUint64Transformer{}));
  }
}

auto formatSampleSeed(std::uint64_t seed) -> std::string {
  return std::to_string(seed);
}

auto parseCollectionSampleRequest(velocypack::Slice body,
                                  CollectionSampleLimits const& limits,
                                  std::uint64_t defaultSeed)
    -> ResultT<CollectionSampleOptions> {
  auto request = CollectionSampleOptions{.seed = defaultSeed};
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

auto buildShardSampleBody(CollectionSampleOptions const& options)
    -> velocypack::Builder {
  auto body = velocypack::Builder{};
  velocypack::serialize(body, options);
  return body;
}

}  // namespace arangodb

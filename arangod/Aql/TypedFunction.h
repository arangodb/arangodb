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

#pragma once

#include "Aql/AqlValue.h"
#include "Aql/AqlValueMaterializer.h"
#include "Aql/Functions.h"
#include "Basics/Meta/FunctionTraits.h"
#include "Basics/Meta/TypeList.h"
#include "Basics/system-compiler.h"

#include <cmath>
#include <concepts>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <velocypack/Iterator.h>
#include <velocypack/Options.h>
#include <velocypack/Slice.h>

namespace arangodb::aql::functions {
namespace typed {

// Thrown if an argument does not match the declared parameter type.
// TypedFunction::invoke converts it into an "invalid argument" warning.
struct InvalidArgument {};

// Passed on for a missing optional argument. Not constexpr, because the
// AqlValue constructors are not.
inline AqlValue const NullArgument{AqlValueHintNull{}};

inline void expect(bool condition) {
  if (!condition) {
    throw InvalidArgument{};
  }
}

// Converts a velocypack value into a C++ value of type T. Each
// specialization provides
//  - matches(slice): a cheap check if the value can be a T. It is exact for
//    all types except arrays, where it only checks the container type. It
//    selects the alternative of a variant.
//  - validate(slice): a full check if the value can be a T, including all
//    elements of an array.
//  - parseUnchecked(slice): converts a value for which validate() is true.
template<typename T>
struct SliceParser;

// Converts a velocypack value into a T, or throws InvalidArgument.
template<typename T>
T parseSlice(velocypack::Slice slice) {
  expect(SliceParser<T>::validate(slice));
  return SliceParser<T>::parseUnchecked(slice);
}

// Any value, converted to T with the casting rules of AQL (e.g. TO_NUMBER()
// for double). For functions that cast their input instead of rejecting it.
template<typename T>
struct Coerced;

template<>
struct Coerced<double> {
  double value;
};

// An AQL object. Objects are schemaless, so the function inspects the
// attributes itself. The slice points into the function argument, which
// outlives the call.
class Object {
 public:
  explicit Object(velocypack::Slice slice) : _slice(slice) {
    TRI_ASSERT(slice.isObject());
  }

  velocypack::Slice slice() const noexcept { return _slice; }

 private:
  velocypack::Slice _slice;
};

// Converts a range argument into a T. Defined below, after AcceptsRange.
template<typename T>
struct RangeParser;

// An AQL array whose elements are valid Ts. The elements are converted while
// iterating, so nothing is copied. Use parseSlice<Array<T>>() to create one
// from a slice that is not validated yet. The slice points into the function
// argument, which outlives the call, or into the materialized copy of a range
// argument, which the Array owns.
template<typename T>
class Array {
 public:
  class Iterator {
   public:
    using value_type = T;
    using difference_type = std::ptrdiff_t;

    explicit Iterator(velocypack::Slice slice) : _it(slice) {}

    T operator*() const { return SliceParser<T>::parseUnchecked(_it.value()); }
    Iterator& operator++() noexcept {
      _it.next();
      return *this;
    }
    void operator++(int) noexcept { _it.next(); }
    bool operator==(std::default_sentinel_t) const noexcept {
      return !_it.valid();
    }

   private:
    velocypack::ArrayIterator _it;
  };

  explicit Array(velocypack::Slice slice) : _slice(slice) {
    TRI_ASSERT(slice.isArray());
  }

  Iterator begin() const { return Iterator{_slice}; }
  std::default_sentinel_t end() const noexcept { return {}; }
  std::size_t size() const { return _slice.length(); }
  bool empty() const { return _slice.isEmptyArray(); }
  velocypack::Slice slice() const noexcept { return _slice; }

 private:
  friend struct RangeParser<Array>;

  Array(velocypack::Slice slice,
        std::shared_ptr<AqlValueMaterializer const> materializedRange)
      : _slice(slice), _materializedRange(std::move(materializedRange)) {
    TRI_ASSERT(slice.isArray());
  }

  velocypack::Slice _slice;
  // Shared, so that copies of the Array keep the slice valid.
  std::shared_ptr<AqlValueMaterializer const> _materializedRange;
};

template<>
struct SliceParser<bool> {
  static bool matches(velocypack::Slice slice) { return slice.isBool(); }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static bool parseUnchecked(velocypack::Slice slice) {
    return slice.getBool();
  }
};

template<>
struct SliceParser<double> {
  static bool matches(velocypack::Slice slice) { return slice.isNumber(); }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static double parseUnchecked(velocypack::Slice slice) {
    return slice.getNumber<double>();
  }
};

// Accepts only numbers with an integral value that fit into T. AQL does not
// distinguish between integers and doubles, so 3.0 is a valid integer.
template<std::integral T>
  requires(!std::same_as<T, bool>)
struct SliceParser<T> {
  static bool matches(velocypack::Slice slice) {
    if (!slice.isNumber<T>()) {
      return false;
    }
    if (slice.isDouble()) {
      double const d = slice.getDouble();
      return std::trunc(d) == d;
    }
    return true;
  }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static T parseUnchecked(velocypack::Slice slice) {
    return slice.getNumber<T>();
  }
};

// The view points into the function argument, which outlives the call.
template<>
struct SliceParser<std::string_view> {
  static bool matches(velocypack::Slice slice) { return slice.isString(); }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static std::string_view parseUnchecked(velocypack::Slice slice) {
    return slice.stringView();
  }
};

template<>
struct SliceParser<std::string> {
  static bool matches(velocypack::Slice slice) { return slice.isString(); }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static std::string parseUnchecked(velocypack::Slice slice) {
    return slice.copyString();
  }
};

// Any value, for values the function inspects itself (e.g. the elements of
// an Array<velocypack::Slice>).
template<>
struct SliceParser<velocypack::Slice> {
  static bool matches(velocypack::Slice) { return true; }
  static bool validate(velocypack::Slice) { return true; }
  static velocypack::Slice parseUnchecked(velocypack::Slice slice) {
    return slice;
  }
};

template<typename T>
struct SliceParser<std::optional<T>> {
  static bool matches(velocypack::Slice slice) {
    return slice.isNull() || SliceParser<T>::matches(slice);
  }
  static bool validate(velocypack::Slice slice) {
    return slice.isNull() || SliceParser<T>::validate(slice);
  }
  static std::optional<T> parseUnchecked(velocypack::Slice slice) {
    if (slice.isNull()) {
      return std::nullopt;
    }
    return SliceParser<T>::parseUnchecked(slice);
  }
};

template<>
struct SliceParser<Object> {
  static bool matches(velocypack::Slice slice) { return slice.isObject(); }
  static bool validate(velocypack::Slice slice) { return matches(slice); }
  static Object parseUnchecked(velocypack::Slice slice) {
    return Object{slice};
  }
};

template<typename T>
struct SliceParser<Array<T>> {
  static bool matches(velocypack::Slice slice) { return slice.isArray(); }
  static bool validate(velocypack::Slice slice) {
    if (!matches(slice)) {
      return false;
    }
    for (velocypack::Slice element : velocypack::ArrayIterator(slice)) {
      if (!SliceParser<T>::validate(element)) {
        return false;
      }
    }
    return true;
  }
  static Array<T> parseUnchecked(velocypack::Slice slice) {
    return Array<T>{slice};
  }
};

template<typename T>
constexpr bool IsArrayType = false;
template<typename T>
constexpr bool IsArrayType<Array<T>> = true;

// Uses the first alternative that matches the value, so the order of the
// alternatives matters (e.g. put int64_t before double).
template<typename... Ts>
struct SliceParser<std::variant<Ts...>> {
  // matches() only checks the container type of arrays, so two array
  // alternatives cannot be told apart.
  static_assert((IsArrayType<Ts> + ...) <= 1,
                "variant must not have more than one array alternative");

  static bool matches(velocypack::Slice slice) {
    return (SliceParser<Ts>::matches(slice) || ...);
  }
  static bool validate(velocypack::Slice slice) {
    return validateFirstMatch<Ts...>(slice);
  }
  static std::variant<Ts...> parseUnchecked(velocypack::Slice slice) {
    return parseFirstMatch<Ts...>(slice);
  }

 private:
  template<typename T, typename... Rest>
  static bool validateFirstMatch(velocypack::Slice slice) {
    if (SliceParser<T>::matches(slice)) {
      return SliceParser<T>::validate(slice);
    }
    if constexpr (sizeof...(Rest) > 0) {
      return validateFirstMatch<Rest...>(slice);
    } else {
      return false;
    }
  }

  template<typename T, typename... Rest>
  static std::variant<Ts...> parseFirstMatch(velocypack::Slice slice) {
    if (SliceParser<T>::matches(slice)) {
      return std::variant<Ts...>{std::in_place_type<T>,
                                 SliceParser<T>::parseUnchecked(slice)};
    }
    if constexpr (sizeof...(Rest) > 0) {
      return parseFirstMatch<Rest...>(slice);
    } else {
      TRI_ASSERT(false) << "parseUnchecked called with an invalid value";
      ADB_UNREACHABLE;
    }
  }
};

template<typename T>
constexpr bool IsOptional = false;
template<typename T>
constexpr bool IsOptional<std::optional<T>> = true;

// Whether a value of type T can be parsed from an integer.
template<typename T>
constexpr bool AcceptsInteger =
    std::is_arithmetic_v<T> && !std::same_as<T, bool>;
template<>
inline constexpr bool AcceptsInteger<velocypack::Slice> = true;
template<typename T>
constexpr bool AcceptsInteger<std::optional<T>> = AcceptsInteger<T>;
template<typename... Ts>
constexpr bool AcceptsInteger<std::variant<Ts...>> =
    (AcceptsInteger<Ts> || ...);

// Whether a value of type T can be parsed from a range. A range is an array
// of integers.
template<typename T>
constexpr bool AcceptsRange = false;
template<typename T>
constexpr bool AcceptsRange<Array<T>> = AcceptsInteger<T>;
template<typename T>
constexpr bool AcceptsRange<std::optional<T>> = AcceptsRange<T>;
template<typename... Ts>
constexpr bool AcceptsRange<std::variant<Ts...>> = (AcceptsRange<Ts> || ...);

// Whether T has a velocypack::Slice outside of an Array. Such a slice could
// not receive a range argument, because nothing would own the materialized
// copy.
template<typename T>
constexpr bool HasTopLevelSlice = false;
template<>
inline constexpr bool HasTopLevelSlice<velocypack::Slice> = true;
template<typename T>
constexpr bool HasTopLevelSlice<std::optional<T>> = HasTopLevelSlice<T>;
template<typename... Ts>
constexpr bool HasTopLevelSlice<std::variant<Ts...>> =
    (HasTopLevelSlice<Ts> || ...);

// A range has no slice, so the Array that receives it owns a materialized
// copy. Only defined for types where AcceptsRange is true.
template<typename T>
struct RangeParser<Array<T>> {
  static Array<T> parse(AqlValue const& range) {
    // TODO: For a known target type such as Array<int64_t>, iterate the range
    // bounds directly and skip the detour via a materialized velocypack array.
    auto materializer =
        std::make_shared<AqlValueMaterializer>(&velocypack::Options::Defaults);
    velocypack::Slice slice = materializer->slice(range);
    expect(SliceParser<Array<T>>::validate(slice));
    return Array<T>{slice, std::move(materializer)};
  }
};

template<typename T>
struct RangeParser<std::optional<T>> {
  static std::optional<T> parse(AqlValue const& range) {
    return RangeParser<T>::parse(range);
  }
};

template<typename... Ts>
struct RangeParser<std::variant<Ts...>> {
  static std::variant<Ts...> parse(AqlValue const& range) {
    return parseFirstAccepting<Ts...>(range);
  }

 private:
  template<typename T, typename... Rest>
  static std::variant<Ts...> parseFirstAccepting(AqlValue const& range) {
    if constexpr (AcceptsRange<T>) {
      return std::variant<Ts...>{std::in_place_type<T>,
                                 RangeParser<T>::parse(range)};
    } else {
      return parseFirstAccepting<Rest...>(range);
    }
  }
};

// Converts one AQL function argument into a C++ value of type T, or throws
// InvalidArgument.
template<typename T>
struct ArgumentParser {
  static_assert(!HasTopLevelSlice<T>,
                "use AqlValue for a parameter that accepts any value");

  static T parse(AqlValue const& value) {
    // A range has no slice, so it must be checked for every T
    if (value.type() == AqlValue::RANGE) {
      if constexpr (AcceptsRange<T>) {
        return RangeParser<T>::parse(value);
      } else {
        throw InvalidArgument{};
      }
    }
    return parseSlice<T>(value.slice());
  }
};

// Accepts any value, for functions that do their own type handling.
template<>
struct ArgumentParser<AqlValue> {
  static AqlValue parse(AqlValue const& value) { return value; }
};

template<>
struct ArgumentParser<Coerced<double>> {
  static Coerced<double> parse(AqlValue const& value) {
    return {value.toDouble()};
  }
};

// Converts the result of a typed function into an AqlValue.
template<typename T>
AqlValue toAqlValue(T&& value) {
  using U = std::remove_cvref_t<T>;
  if constexpr (std::same_as<U, AqlValue>) {
    return std::forward<T>(value);
  } else if constexpr (IsOptional<U>) {
    if (!value.has_value()) {
      return AqlValue(AqlValueHintNull());
    }
    return toAqlValue(*std::forward<T>(value));
  } else if constexpr (std::same_as<U, bool>) {
    return AqlValue(AqlValueHintBool(value));
  } else if constexpr (std::floating_point<U>) {
    // NaN and infinity become null, like in all other AQL functions.
    return numberValue(static_cast<double>(value), true);
  } else if constexpr (std::signed_integral<U>) {
    return AqlValue(AqlValueHintInt(static_cast<int64_t>(value)));
  } else if constexpr (std::unsigned_integral<U>) {
    return AqlValue(AqlValueHintUInt(static_cast<uint64_t>(value)));
  } else if constexpr (std::convertible_to<U const&, std::string_view>) {
    return AqlValue(std::string_view{value});
  } else {
    static_assert(false, "unsupported result type");
  }
}

// Splits the parameters of execute into an optional leading
// ExpressionContext* and the parameters that receive the AQL arguments.
template<typename Parameters>
struct ExecuteParameters {
  static constexpr bool TakesContext = false;
  using Arguments = Parameters;
};

template<typename... Args>
struct ExecuteParameters<meta::TypeList<ExpressionContext*, Args...>> {
  static constexpr bool TakesContext = true;
  using Arguments = meta::TypeList<Args...>;
};

}  // namespace typed

// Adapts an AQL function with a typed signature to FunctionImplementation.
// `F` provides
//
//   static constexpr std::string_view Name = "MY_FUNCTION";
//   static R execute(ExpressionContext*, Args...);  or
//   static R execute(Args...);
//
// `invoke` converts the AQL arguments to `Args...`, calls `F::execute` and
// converts the result back to an AqlValue. If an argument does not match its
// type, `invoke` registers an "invalid argument" warning and returns null.
// `execute` can also throw typed::InvalidArgument to get the same result.
//
// Supported argument types: bool, integral types, double, std::string,
// std::string_view, Array<T>, Object, std::optional<T> (optional arguments
// or null), std::variant<Ts...>, AqlValue (any value), and Coerced<double>
// (any value, cast to a number). Array elements
// can also be velocypack::Slice (any value). Views and slices are only valid
// during the call.
//
// The arity check still happens in the parser, based on the argument string
// passed on registration.
template<typename F>
struct TypedFunction {
  using Traits = meta::FunctionTraits<decltype(&F::execute)>;
  using Parameters = typed::ExecuteParameters<typename Traits::Arguments>;

  static AqlValue invoke(ExpressionContext* ctx, AstNode const&,
                         VPackFunctionParametersView parameters) {
    using Arguments = typename Parameters::Arguments;
    return invokeWith(ctx, parameters, Arguments{},
                      std::make_index_sequence<Arguments::size()>{});
  }

 private:
  template<typename... Args, std::size_t... Is>
  static AqlValue invokeWith(ExpressionContext* ctx,
                             VPackFunctionParametersView parameters,
                             meta::TypeList<Args...>,
                             std::index_sequence<Is...>) {
    TRI_ASSERT(parameters.size() <= sizeof...(Args));
    try {
      if constexpr (Parameters::TakesContext) {
        return typed::toAqlValue(F::execute(
            ctx, parseArgument<std::remove_cvref_t<Args>>(parameters, Is)...));
      } else {
        return typed::toAqlValue(F::execute(
            parseArgument<std::remove_cvref_t<Args>>(parameters, Is)...));
      }
    } catch (typed::InvalidArgument const&) {
      registerInvalidArgumentWarning(ctx, F::Name);
      return AqlValue(AqlValueHintNull());
    }
  }

  template<typename T>
  static T parseArgument(VPackFunctionParametersView parameters,
                         std::size_t position) {
    return typed::ArgumentParser<T>::parse(argumentAt<T>(parameters, position));
  }

  // A missing optional argument is passed on as null.
  template<typename T>
  static AqlValue const& argumentAt(VPackFunctionParametersView parameters,
                                    std::size_t position) {
    if (position < parameters.size()) {
      return parameters[position];
    }
    if constexpr (typed::IsOptional<T>) {
      return typed::NullArgument;
    } else {
      // The AQL parser checks the number of arguments, so this means that the
      // registered argument string does not match the signature of execute.
      TRI_ASSERT(false) << "missing required argument " << position
                        << " for function " << F::Name;
      throw typed::InvalidArgument{};
    }
  }
};

}  // namespace arangodb::aql::functions

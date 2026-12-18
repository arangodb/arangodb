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
#include "Aql/Functions.h"
#include "Basics/Meta/FunctionTraits.h"
#include "Basics/Meta/TypeList.h"

#include <cmath>
#include <concepts>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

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

// Converts a velocypack value into a C++ value of type T, or throws
// InvalidArgument.
template<typename T>
struct SliceParser;

template<>
struct SliceParser<bool> {
  static bool parse(velocypack::Slice slice) {
    expect(slice.isBool());
    return slice.getBool();
  }
};

template<>
struct SliceParser<double> {
  static double parse(velocypack::Slice slice) {
    expect(slice.isNumber());
    return slice.getNumber<double>();
  }
};

// Accepts only numbers with an integral value that fit into T. AQL does not
// distinguish between integers and doubles, so 3.0 is a valid integer.
template<std::integral T>
  requires(!std::same_as<T, bool>)
struct SliceParser<T> {
  static T parse(velocypack::Slice slice) {
    expect(slice.isNumber<T>());
    if (slice.isDouble()) {
      double const d = slice.getDouble();
      expect(std::trunc(d) == d);
    }
    return slice.getNumber<T>();
  }
};

// The view points into the function argument, which outlives the call.
template<>
struct SliceParser<std::string_view> {
  static std::string_view parse(velocypack::Slice slice) {
    expect(slice.isString());
    return slice.stringView();
  }
};

template<>
struct SliceParser<std::string> {
  static std::string parse(velocypack::Slice slice) {
    expect(slice.isString());
    return slice.copyString();
  }
};

template<typename T>
struct SliceParser<std::optional<T>> {
  static std::optional<T> parse(velocypack::Slice slice) {
    if (slice.isNull()) {
      return std::nullopt;
    }
    return SliceParser<T>::parse(slice);
  }
};

template<>
struct SliceParser<Object> {
  static Object parse(velocypack::Slice slice) {
    expect(slice.isObject());
    return Object{slice};
  }
};

template<typename T>
constexpr bool IsOptional = false;
template<typename T>
constexpr bool IsOptional<std::optional<T>> = true;

// Converts one AQL function argument into a C++ value of type T, or throws
// InvalidArgument.
template<typename T>
struct ArgumentParser {
  static T parse(AqlValue const& value) {
    // A range has no slice, and no supported type accepts one.
    expect(value.type() != AqlValue::RANGE);
    return SliceParser<T>::parse(value.slice());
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
// std::string_view, Object, std::optional<T> (optional arguments or null),
// AqlValue (any value), and Coerced<double> (any value, cast to a number).
// Views and slices are only valid during the call.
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

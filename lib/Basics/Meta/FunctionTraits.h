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

#include "Basics/Meta/TypeList.h"

#include <type_traits>

namespace arangodb::meta {

// Extracts the return type and the argument types (as a TypeList) of
//  - function types, function pointers and function references,
//  - pointers to member functions (without the implicit object parameter),
//  - callable objects with a single non-template operator() (e.g. lambdas).
// Volatile and ref-qualified member functions, C-style variadic functions,
// as well as overloaded or templated call operators are not supported.
template<typename F>
struct FunctionTraits
    : FunctionTraits<decltype(&std::remove_cvref_t<F>::operator())> {};

template<typename R, typename... Args, bool NoExcept>
struct FunctionTraits<R(Args...) noexcept(NoExcept)> {
  using ReturnType = R;
  using Arguments = TypeList<Args...>;
  static constexpr bool IsNoExcept = NoExcept;
};

// Abominable function types, only reachable via member function pointers.
template<typename R, typename... Args, bool NoExcept>
struct FunctionTraits<R(Args...) const noexcept(NoExcept)>
    : FunctionTraits<R(Args...) noexcept(NoExcept)> {};

template<typename F>
  requires std::is_function_v<F>
struct FunctionTraits<F*> : FunctionTraits<F> {};

template<typename F>
  requires std::is_function_v<F>
struct FunctionTraits<F* const> : FunctionTraits<F> {};

template<typename F>
  requires std::is_function_v<F>
struct FunctionTraits<F&> : FunctionTraits<F> {};

template<typename F, typename C>
  requires std::is_function_v<F>
struct FunctionTraits<F C::*> : FunctionTraits<F> {};

}  // namespace arangodb::meta

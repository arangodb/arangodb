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

#include "Basics/Meta/FunctionTraits.h"

#include <string>
#include <type_traits>

using arangodb::meta::FunctionTraits;
using arangodb::meta::TypeList;

namespace {

template<typename F, typename R, typename... Args>
constexpr bool hasSignature =
    std::is_same_v<typename FunctionTraits<F>::ReturnType, R> &&
    std::is_same_v<typename FunctionTraits<F>::Arguments, TypeList<Args...>>;

using FreeFunction = int(double, std::string const&);
using NoexceptFunction = void(int&&) noexcept;
using NoArguments = void();

struct Functor {
  bool operator()(int, char*);
};

struct Object {
  int memberFunction(double);
  int constMemberFunction(double) const;
  int noexceptMemberFunction(double) noexcept;
  int constNoexceptMemberFunction(double) const noexcept;
};

using Lambda = decltype([](int, std::string&) -> double { return 0; });
using MutableLambda = decltype([](int) mutable noexcept { return 'a'; });

}  // namespace

// function types
static_assert(hasSignature<FreeFunction, int, double, std::string const&>);
static_assert(hasSignature<NoexceptFunction, void, int&&>);
static_assert(hasSignature<NoArguments, void>);

// function pointers and references
static_assert(hasSignature<FreeFunction*, int, double, std::string const&>);
static_assert(hasSignature<NoexceptFunction*, void, int&&>);
static_assert(hasSignature<FreeFunction&, int, double, std::string const&>);
static_assert(
    hasSignature<int (*const)(double), int, double>);  // cv-qualified pointer

// member function pointers (the implicit object parameter is not included)
static_assert(hasSignature<decltype(&Object::memberFunction), int, double>);
static_assert(
    hasSignature<decltype(&Object::constMemberFunction), int, double>);
static_assert(
    hasSignature<decltype(&Object::noexceptMemberFunction), int, double>);
static_assert(
    hasSignature<decltype(&Object::constNoexceptMemberFunction), int, double>);

// callable objects with a single non-template operator()
static_assert(hasSignature<Functor, bool, int, char*>);
static_assert(hasSignature<Functor const&, bool, int, char*>);
static_assert(hasSignature<Lambda, double, int, std::string&>);
static_assert(hasSignature<Lambda&&, double, int, std::string&>);
static_assert(hasSignature<MutableLambda, char, int>);

// noexcept specification
static_assert(!FunctionTraits<FreeFunction>::IsNoExcept);
static_assert(FunctionTraits<NoexceptFunction>::IsNoExcept);
static_assert(FunctionTraits<NoexceptFunction*>::IsNoExcept);
static_assert(
    !FunctionTraits<decltype(&Object::constMemberFunction)>::IsNoExcept);
static_assert(
    FunctionTraits<decltype(&Object::noexceptMemberFunction)>::IsNoExcept);
static_assert(
    FunctionTraits<decltype(&Object::constNoexceptMemberFunction)>::IsNoExcept);
static_assert(!FunctionTraits<Lambda>::IsNoExcept);
static_assert(FunctionTraits<MutableLambda>::IsNoExcept);

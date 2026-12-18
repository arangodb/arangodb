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

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "Aql/AqlValue.h"
#include "Aql/AstNode.h"
#include "Aql/ExpressionContext.h"
#include "Aql/TypedFunction.h"
#include "Basics/voc-errors.h"
#include "Mocks/ExpressionContextMock.h"

#include <velocypack/Parser.h>
#include <velocypack/Slice.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace arangodb;
using namespace arangodb::aql;
namespace typed = arangodb::aql::functions::typed;

namespace {

template<typename T>
struct Echo {
  static constexpr std::string_view Name = "ECHO";
  static T execute(T value) { return value; }
};

template<typename T>
struct Return {
  static constexpr std::string_view Name = "RETURN";
  static inline T value{};
  static T execute() { return value; }
};

struct ToNumber {
  static constexpr std::string_view Name = "TO_NUMBER";
  static double execute(typed::Coerced<double> input) { return input.value; }
};

// Not commutative, so that swapped arguments give a different result.
struct Subtract {
  static constexpr std::string_view Name = "SUBTRACT";
  static inline int calls = 0;
  static int64_t execute(int64_t a, int64_t b) {
    ++calls;
    return a - b;
  }
};

struct ObjectSize {
  static constexpr std::string_view Name = "OBJECT_SIZE";
  static uint64_t execute(typed::Object object) {
    return object.slice().length();
  }
};

struct WithContext {
  static constexpr std::string_view Name = "WITH_CONTEXT";
  static inline ExpressionContext* received = nullptr;
  static int64_t execute(ExpressionContext* ctx, int64_t value) {
    received = ctx;
    return value;
  }
};

struct RejectsNegative {
  static constexpr std::string_view Name = "REJECTS_NEGATIVE";
  static int64_t execute(int64_t value) {
    typed::expect(value >= 0);
    return value;
  }
};

struct Throws {
  static constexpr std::string_view Name = "THROWS";
  static int64_t execute(int64_t) { throw std::runtime_error("failure"); }
};

class TypedFunctionTest : public ::testing::Test {
 protected:
  ~TypedFunctionTest() override {
    for (auto& value : _owned) {
      value.destroy();
    }
  }

  AqlValue json(std::string_view text) {
    auto builder = velocypack::Parser::fromJson(std::string{text});
    return own(AqlValue(builder->slice()));
  }

  AqlValue range(int64_t low, int64_t high) { return own(AqlValue(low, high)); }

  template<typename F>
  AqlValue call(std::vector<AqlValue> const& arguments) {
    return own(callUnowned<F>(arguments));
  }

  // For results that share memory with an argument.
  template<typename F>
  AqlValue callUnowned(std::vector<AqlValue> const& arguments) {
    return functions::TypedFunction<F>::invoke(&context, _node, arguments);
  }

  // Expects a null result and exactly one "invalid argument" warning that
  // names the function.
  template<typename F>
  void expectInvalidArgument(std::vector<AqlValue> const& arguments) {
    EXPECT_CALL(context,
                registerWarning(TRI_ERROR_QUERY_FUNCTION_ARGUMENT_TYPE_MISMATCH,
                                ::testing::HasSubstr(std::string{F::Name})));
    EXPECT_TRUE(call<F>(arguments).isNull(false));
    ::testing::Mock::VerifyAndClearExpectations(&context);
  }

  // Strict, so that any unexpected warning fails the test.
  ::testing::StrictMock<tests::mocks::ExpressionContextMock> context;

 private:
  AqlValue own(AqlValue value) {
    _owned.push_back(value);
    return value;
  }

  AstNode _node{NODE_TYPE_FCALL};
  std::vector<AqlValue> _owned;
};

}  // namespace

TEST_F(TypedFunctionTest, bool_accepts_booleans) {
  EXPECT_TRUE(call<Echo<bool>>({json("true")}).toBoolean());
  EXPECT_FALSE(call<Echo<bool>>({json("false")}).toBoolean());
}

TEST_F(TypedFunctionTest, bool_rejects_other_types) {
  expectInvalidArgument<Echo<bool>>({json("1")});
  expectInvalidArgument<Echo<bool>>({json("null")});
  expectInvalidArgument<Echo<bool>>({json(R"("true")")});
}

TEST_F(TypedFunctionTest, double_accepts_integers_and_doubles) {
  EXPECT_EQ(2.5, call<Echo<double>>({json("2.5")}).slice().getDouble());
  EXPECT_EQ(3.0, call<Echo<double>>({json("3")}).slice().getNumber<double>());
}

TEST_F(TypedFunctionTest, double_rejects_other_types) {
  expectInvalidArgument<Echo<double>>({json(R"("2.5")")});
  expectInvalidArgument<Echo<double>>({json("true")});
  expectInvalidArgument<Echo<double>>({json("null")});
  expectInvalidArgument<Echo<double>>({json("[]")});
}

TEST_F(TypedFunctionTest, integer_accepts_double_with_integral_value) {
  auto result = call<Echo<int64_t>>({json("3.0")});
  ASSERT_TRUE(result.slice().isInteger());
  EXPECT_EQ(3, result.slice().getInt());
}

TEST_F(TypedFunctionTest, integer_rejects_fractional_numbers) {
  expectInvalidArgument<Echo<int64_t>>({json("1.5")});
  expectInvalidArgument<Echo<int64_t>>({json("-0.5")});
}

TEST_F(TypedFunctionTest, integer_rejects_other_types) {
  expectInvalidArgument<Echo<int64_t>>({json(R"("1")")});
  expectInvalidArgument<Echo<int64_t>>({json("true")});
  expectInvalidArgument<Echo<int64_t>>({json("null")});
}

TEST_F(TypedFunctionTest, integer_accepts_bounds_of_type) {
  EXPECT_EQ(127, call<Echo<int8_t>>({json("127")}).slice().getInt());
  EXPECT_EQ(-128, call<Echo<int8_t>>({json("-128")}).slice().getInt());
  EXPECT_EQ(255u, call<Echo<uint8_t>>({json("255")}).slice().getUInt());
  EXPECT_EQ(0u, call<Echo<uint8_t>>({json("0")}).slice().getUInt());
}

TEST_F(TypedFunctionTest, integer_rejects_values_outside_of_type) {
  expectInvalidArgument<Echo<int8_t>>({json("128")});
  expectInvalidArgument<Echo<int8_t>>({json("-129")});
  expectInvalidArgument<Echo<uint8_t>>({json("256")});
  expectInvalidArgument<Echo<uint8_t>>({json("-1")});
}

TEST_F(TypedFunctionTest, integer_keeps_full_precision) {
  // 2^53 + 1 cannot be represented as a double
  EXPECT_EQ(9007199254740993,
            call<Echo<int64_t>>({json("9007199254740993")}).slice().getInt());
  EXPECT_EQ(
      std::numeric_limits<uint64_t>::max(),
      call<Echo<uint64_t>>({json("18446744073709551615")}).slice().getUInt());
}

TEST_F(TypedFunctionTest, strings_accept_strings) {
  // longer than the inline storage of an AqlValue
  std::string_view const text = "a string that is not stored inline";
  auto quoted = std::string{"\""} + std::string{text} + "\"";
  EXPECT_EQ(text,
            call<Echo<std::string_view>>({json(quoted)}).slice().stringView());
  EXPECT_EQ(text, call<Echo<std::string>>({json(quoted)}).slice().stringView());
  EXPECT_EQ("",
            call<Echo<std::string_view>>({json(R"("")")}).slice().stringView());
}

TEST_F(TypedFunctionTest, strings_reject_other_types) {
  expectInvalidArgument<Echo<std::string_view>>({json("1")});
  expectInvalidArgument<Echo<std::string_view>>({json("null")});
  expectInvalidArgument<Echo<std::string>>({json("[]")});
}

TEST_F(TypedFunctionTest, object_accepts_objects) {
  EXPECT_EQ(
      2u, call<ObjectSize>({json(R"({"a": 1, "b": [2]})")}).slice().getUInt());
  EXPECT_EQ(0u, call<ObjectSize>({json("{}")}).slice().getUInt());
}

TEST_F(TypedFunctionTest, object_rejects_other_types) {
  expectInvalidArgument<ObjectSize>({json("[]")});
  expectInvalidArgument<ObjectSize>({json(R"("{}")")});
  expectInvalidArgument<ObjectSize>({json("null")});
}

TEST_F(TypedFunctionTest, optional_is_empty_for_missing_argument) {
  EXPECT_TRUE(call<Echo<std::optional<int64_t>>>({}).isNull(false));
}

TEST_F(TypedFunctionTest, optional_is_empty_for_null) {
  EXPECT_TRUE(call<Echo<std::optional<int64_t>>>({json("null")}).isNull(false));
}

TEST_F(TypedFunctionTest, optional_holds_valid_value) {
  EXPECT_EQ(5,
            call<Echo<std::optional<int64_t>>>({json("5")}).slice().getInt());
}

TEST_F(TypedFunctionTest, optional_rejects_invalid_value) {
  expectInvalidArgument<Echo<std::optional<int64_t>>>({json(R"("5")")});
}

TEST_F(TypedFunctionTest, aql_value_accepts_any_value) {
  for (auto input : {"null", "true", "1.5", R"("abc")", "[1, 2]", "{}"}) {
    // inline values only, so the result does not share memory with the
    // argument
    auto argument = json(input);
    auto result = call<Echo<AqlValue>>({argument});
    EXPECT_TRUE(result.slice().binaryEquals(argument.slice())) << input;
  }
}

TEST_F(TypedFunctionTest, aql_value_accepts_range) {
  // the result is the range itself, which the argument already owns
  EXPECT_TRUE(callUnowned<Echo<AqlValue>>({range(1, 3)}).isRange());
}

TEST_F(TypedFunctionTest, coerced_double_casts_any_value) {
  auto cast = [&](std::string_view input) {
    // A slice of a number points into the AqlValue itself, so read it while
    // the returned AqlValue is still alive.
    return call<ToNumber>({json(input)}).slice().getNumber<double>();
  };
  EXPECT_EQ(4.0, cast(R"("4")"));
  EXPECT_EQ(0.0, cast(R"("foo")"));
  EXPECT_EQ(0.0, cast("null"));
  EXPECT_EQ(1.0, cast("true"));
  EXPECT_EQ(7.0, cast("[7]"));
  EXPECT_EQ(0.0, cast("[1, 2]"));
}

TEST_F(TypedFunctionTest, coerced_double_casts_range) {
  EXPECT_EQ(5.0, call<ToNumber>({range(5, 5)}).slice().getNumber<double>());
  EXPECT_EQ(0.0, call<ToNumber>({range(1, 3)}).slice().getNumber<double>());
}

TEST_F(TypedFunctionTest, range_is_invalid_for_parsed_types) {
  expectInvalidArgument<Echo<int64_t>>({range(1, 3)});
  expectInvalidArgument<Echo<std::optional<int64_t>>>({range(1, 3)});
  expectInvalidArgument<ObjectSize>({range(1, 3)});
}

TEST_F(TypedFunctionTest, invalid_argument_skips_execute) {
  Subtract::calls = 0;
  expectInvalidArgument<Subtract>({json("1"), json(R"("2")")});
  EXPECT_EQ(0, Subtract::calls);
}

TEST_F(TypedFunctionTest, several_invalid_arguments_give_one_warning) {
  expectInvalidArgument<Subtract>({json(R"("1")"), json(R"("2")")});
}

TEST_F(TypedFunctionTest, passes_arguments_in_order) {
  Subtract::calls = 0;
  EXPECT_EQ(3, call<Subtract>({json("5"), json("2")}).slice().getInt());
  EXPECT_EQ(1, Subtract::calls);
}

TEST_F(TypedFunctionTest, execute_receives_expression_context) {
  WithContext::received = nullptr;
  EXPECT_EQ(7, call<WithContext>({json("7")}).slice().getInt());
  EXPECT_EQ(&context, WithContext::received);
  static_assert(
      functions::TypedFunction<WithContext>::Parameters::TakesContext);
  static_assert(
      functions::TypedFunction<WithContext>::Parameters::Arguments::size() ==
      1);
  static_assert(!functions::TypedFunction<Subtract>::Parameters::TakesContext);
}

TEST_F(TypedFunctionTest, invalid_argument_thrown_by_execute_gives_warning) {
  expectInvalidArgument<RejectsNegative>({json("-1")});
  EXPECT_EQ(1, call<RejectsNegative>({json("1")}).slice().getInt());
}

TEST_F(TypedFunctionTest, other_exceptions_from_execute_propagate) {
  EXPECT_THROW(call<Throws>({json("1")}), std::runtime_error);
}

TEST_F(TypedFunctionTest, result_bool) {
  Return<bool>::value = true;
  EXPECT_TRUE(call<Return<bool>>({}).slice().isTrue());
}

TEST_F(TypedFunctionTest, result_signed_integer) {
  Return<int32_t>::value = -42;
  auto result = call<Return<int32_t>>({});
  ASSERT_TRUE(result.slice().isInteger());
  EXPECT_EQ(-42, result.slice().getInt());
}

TEST_F(TypedFunctionTest, result_unsigned_integer) {
  Return<uint64_t>::value = std::numeric_limits<uint64_t>::max();
  EXPECT_EQ(std::numeric_limits<uint64_t>::max(),
            call<Return<uint64_t>>({}).slice().getUInt());
}

TEST_F(TypedFunctionTest, result_double) {
  Return<double>::value = 2.5;
  EXPECT_EQ(2.5, call<Return<double>>({}).slice().getDouble());
}

TEST_F(TypedFunctionTest, result_nan_and_infinity_are_null) {
  Return<double>::value = std::nan("");
  EXPECT_TRUE(call<Return<double>>({}).isNull(false));
  Return<double>::value = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(call<Return<double>>({}).isNull(false));
  Return<double>::value = -std::numeric_limits<double>::infinity();
  EXPECT_TRUE(call<Return<double>>({}).isNull(false));
}

TEST_F(TypedFunctionTest, result_string) {
  Return<std::string>::value = "a string that is not stored inline";
  EXPECT_EQ("a string that is not stored inline",
            call<Return<std::string>>({}).slice().stringView());
}

TEST_F(TypedFunctionTest, result_empty_optional_is_null) {
  Return<std::optional<int64_t>>::value = std::nullopt;
  EXPECT_TRUE(call<Return<std::optional<int64_t>>>({}).isNull(false));
  Return<std::optional<int64_t>>::value = 3;
  EXPECT_EQ(3, call<Return<std::optional<int64_t>>>({}).slice().getInt());
}

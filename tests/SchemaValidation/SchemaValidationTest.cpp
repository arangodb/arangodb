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

#include "SchemaValidation/Schema.h"
#include "SchemaValidation/Validation.h"

#include <velocypack/Builder.h>
#include <velocypack/Value.h>

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <tuple>

namespace arangodb::validation {
namespace {

bool isValid(tao::json::schema const& schema, velocypack::Slice doc) {
  return validate(schema, SpecialProperties::None, doc,
                  &velocypack::Options::Defaults, nullptr);
}

velocypack::Builder stringRule(std::string const& pattern) {
  velocypack::Builder rule;
  rule.openObject();
  rule.add("type", velocypack::Value("string"));
  rule.add("pattern", velocypack::Value(pattern));
  rule.close();
  return rule;
}

// Only keys matching the pattern are allowed.
velocypack::Builder keyRule(std::string const& pattern) {
  velocypack::Builder rule;
  rule.openObject();
  rule.add("type", velocypack::Value("object"));
  rule.add(velocypack::Value("patternProperties"));
  rule.openObject();
  rule.add(velocypack::Value(pattern));
  rule.openObject();
  rule.close();
  rule.close();
  rule.add("additionalProperties", velocypack::Value(false));
  rule.close();
  return rule;
}

bool matches(std::string const& pattern, std::string const& value) {
  tao::json::schema schema(slice_to_value(stringRule(pattern).slice()));
  velocypack::Builder doc;
  doc.add(velocypack::Value(value));
  return isValid(schema, doc.slice());
}

bool keyMatches(std::string const& pattern, std::string const& key) {
  tao::json::schema schema(slice_to_value(keyRule(pattern).slice()));
  velocypack::Builder doc;
  doc.openObject();
  doc.add(key, velocypack::Value(1));
  doc.close();
  return isValid(schema, doc.slice());
}

bool isDateTime(std::string const& value) {
  velocypack::Builder rule;
  rule.openObject();
  rule.add("type", velocypack::Value("string"));
  rule.add("format", velocypack::Value("date-time"));
  rule.close();
  tao::json::schema schema(slice_to_value(rule.slice()));
  velocypack::Builder doc;
  doc.add(velocypack::Value(value));
  return isValid(schema, doc.slice());
}

bool isAccepted(std::string const& pattern) {
  try {
    std::ignore =
        tao::json::schema(slice_to_value(stringRule(pattern).slice()));
    return true;
  } catch (std::runtime_error const&) {
    return false;
  }
}

}  // namespace

TEST(SchemaValidationPatternTest, pattern_matches_anywhere_in_the_value) {
  EXPECT_TRUE(matches("b", "abc"));
  EXPECT_FALSE(matches("^b", "abc"));
  EXPECT_TRUE(matches("c$", "abc"));
  EXPECT_TRUE(matches("^abc$", "abc"));
  EXPECT_TRUE(matches("", ""));
  EXPECT_TRUE(matches("", "abc"));
}

TEST(SchemaValidationPatternTest, anchors_match_at_every_line_break) {
  EXPECT_TRUE(matches("^a$", "a\n"));
  EXPECT_TRUE(matches("^a$", "a\nb"));
  EXPECT_TRUE(matches("^b$", "a\nb"));
  EXPECT_FALSE(matches("\\Aa\\z", "a\n"));
  EXPECT_TRUE(matches("\\Aa\\Z", "a\n"));
  EXPECT_TRUE(matches("^a$", "a\r\nb"));
  // U+2028 LINE SEPARATOR is not a line break.
  EXPECT_FALSE(matches("^a$", "a b"));
}

TEST(SchemaValidationPatternTest, dot_matches_line_breaks) {
  EXPECT_TRUE(matches("^a.b$", "axb"));
  EXPECT_TRUE(matches("^a.b$", "a\nb"));
  EXPECT_TRUE(matches("^a.b$", "a\rb"));
}

TEST(SchemaValidationPatternTest, values_are_matched_byte_by_byte) {
  EXPECT_FALSE(matches("^.$", "é"));
  EXPECT_TRUE(matches("^..$", "é"));
  EXPECT_FALSE(matches("^.$", "😀"));
  EXPECT_FALSE(matches("^é{2}$", "éé"));
  EXPECT_FALSE(matches("^[é]$", "é"));
  EXPECT_FALSE(matches("(?i)é", "É"));
  EXPECT_TRUE(matches("^a...b$", "a b"));
  EXPECT_TRUE(matches("b", std::string("a\0b", 3)));
}

TEST(SchemaValidationPatternTest, character_classes_only_cover_ascii) {
  EXPECT_TRUE(matches("^\\d$", "3"));
  EXPECT_FALSE(matches("^\\d$", "٣"));
  EXPECT_TRUE(matches("^\\w$", "a"));
  EXPECT_FALSE(matches("^\\w+$", "é"));
  EXPECT_TRUE(matches("^\\s$", " "));
  EXPECT_FALSE(matches("^\\s$", " "));
  EXPECT_TRUE(matches("^[[:alpha:]]+$", "abc"));
  EXPECT_FALSE(matches("^[[:alpha:]]+$", "é"));
  EXPECT_TRUE(matches("\\bfoo\\b", "a foo b"));
  EXPECT_TRUE(matches("\\bfoo\\b", "éfoo"));
  EXPECT_TRUE(matches("^\\p{L}$", "a"));
  EXPECT_TRUE(matches("^\\h$", " "));
}

TEST(SchemaValidationPatternTest, perl_syntax_is_supported) {
  EXPECT_TRUE(matches("(?i)abc", "ABC"));
  EXPECT_TRUE(matches("(?s)^a.b$", "a\nb"));
  EXPECT_TRUE(matches("(?m)^b$", "a\nb"));
  EXPECT_TRUE(matches("(?x)a b", "ab"));
  EXPECT_TRUE(matches("a(?=b)", "ab"));
  EXPECT_FALSE(matches("a(?=b)", "ac"));
  EXPECT_FALSE(matches("a(?!b)", "ab"));
  EXPECT_TRUE(matches("(?<=a)b", "ab"));
  EXPECT_FALSE(matches("(?<!a)b", "ab"));
  EXPECT_TRUE(matches("^(a)\\1$", "aa"));
  EXPECT_FALSE(matches("^(a)\\1$", "ab"));
  EXPECT_TRUE(matches("^(?<n>a)\\k<n>$", "aa"));
  EXPECT_TRUE(matches("^\\Qa.b\\E$", "a.b"));
  EXPECT_FALSE(matches("^\\Qa.b\\E$", "axb"));
  EXPECT_TRUE(matches("^a++$", "aaa"));
  EXPECT_TRUE(matches("^(?>a+)b$", "aab"));
  EXPECT_FALSE(matches("^[a-z&&[^b]]$", "b"));
}

TEST(SchemaValidationPatternTest, some_escapes_differ_from_ecmascript) {
  // \u is the "uppercase letter" class, not a code point escape.
  EXPECT_FALSE(matches("^\\u00e9$", "é"));
  // {,n} is a literal, not a quantifier.
  EXPECT_FALSE(matches("^a{,2}$", "aa"));
  EXPECT_TRUE(matches("^a{,2}$", "a{,2}"));
}

TEST(SchemaValidationPatternTest, invalid_patterns_are_rejected_by_the_schema) {
  EXPECT_FALSE(isAccepted("("));
  EXPECT_FALSE(isAccepted("a)"));
  EXPECT_FALSE(isAccepted("[a-"));
  EXPECT_FALSE(isAccepted("a{2,1}"));
  EXPECT_FALSE(isAccepted("*a"));
  EXPECT_FALSE(isAccepted("\\"));
  EXPECT_FALSE(isAccepted("^\\x{100}$"));
  EXPECT_FALSE(isAccepted("(?<=a+)b"));
  EXPECT_FALSE(isAccepted("^(?P<n>a)(?P=n)$"));
}

TEST(SchemaValidationPatternTest, pattern_properties_follow_the_same_rules) {
  EXPECT_TRUE(keyMatches("^a", "abc"));
  EXPECT_FALSE(keyMatches("^a", "bac"));
  EXPECT_TRUE(keyMatches("b", "abc"));
  EXPECT_FALSE(keyMatches("^.$", "é"));
  EXPECT_FALSE(keyMatches("^\\w+$", "é"));
  EXPECT_TRUE(keyMatches("(?i)^A$", "a"));
  EXPECT_THROW(tao::json::schema(slice_to_value(keyRule("(").slice())),
               std::runtime_error);
}

TEST(SchemaValidationPatternTest, date_time_format_is_checked_with_a_regex) {
  EXPECT_TRUE(isDateTime("2020-01-01T00:00:00Z"));
  EXPECT_TRUE(isDateTime("2020-01-01T00:00:00.123+01:00"));
  EXPECT_FALSE(isDateTime("2020-13-01T00:00:00Z"));
  EXPECT_FALSE(isDateTime("2020-01-01T00:00:00Z\nxx"));
  EXPECT_FALSE(isDateTime("xx\n2020-01-01T00:00:00Z"));
  EXPECT_FALSE(isDateTime("٢٠٢٠-01-01T00:00:00Z"));
}

TEST(SchemaValidationPatternTest, pathological_pattern_fails_validation) {
  tao::json::schema schema(slice_to_value(stringRule("^(a+)+$").slice()));
  velocypack::Builder doc;
  doc.add(velocypack::Value(std::string(30, 'a') + "!"));
  EXPECT_THROW(std::ignore = isValid(schema, doc.slice()), std::runtime_error);
}

}  // namespace arangodb::validation

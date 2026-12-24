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

#include "Basics/Exceptions.h"
#include "Basics/ICancellationToken.h"
#include "Basics/voc-errors.h"
#include "SchemaValidation/Schema.h"
#include "SchemaValidation/Validation.h"

#include <velocypack/Builder.h>
#include <velocypack/Parser.h>
#include <velocypack/Value.h>

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <tuple>

namespace arangodb::validation {
namespace {

struct AlwaysKilled final : ICancellationToken {
  bool killed() const override { return true; }
};

bool isValid(tao::json::schema const& schema, velocypack::Slice doc,
             ICancellationToken const* token = nullptr) {
  return validate(schema, SpecialProperties::None, doc,
                  &velocypack::Options::Defaults, token);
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

bool isValidJson(std::string const& ruleJson, std::string const& docJson) {
  tao::json::schema schema(
      slice_to_value(velocypack::Parser::fromJson(ruleJson)->slice()));
  return isValid(schema, velocypack::Parser::fromJson(docJson)->slice());
}

bool isStoppedByKill(std::string const& ruleJson, std::string const& docJson) {
  tao::json::schema schema(
      slice_to_value(velocypack::Parser::fromJson(ruleJson)->slice()));
  AlwaysKilled killed;
  try {
    std::ignore = isValid(
        schema, velocypack::Parser::fromJson(docJson)->slice(), &killed);
  } catch (basics::Exception const& e) {
    return e.code() == TRI_ERROR_QUERY_KILLED;
  }
  return false;
}

}  // namespace

// Cases follow the regex subset json-schema.org recommends for portable
// schemas; expected values match ECMA-262.

TEST(SchemaValidationPatternTest, pattern_matches_anywhere_in_the_value) {
  EXPECT_TRUE(matches("b", "abc"));
  EXPECT_TRUE(matches("^a", "abc"));
  EXPECT_TRUE(matches("", "abc"));
  EXPECT_TRUE(matches("^abc$", "abc"));
  EXPECT_FALSE(matches("^abc$", "abcd"));
  EXPECT_TRUE(matches("^$", ""));
  EXPECT_FALSE(matches("^$", "a"));
}

TEST(SchemaValidationPatternTest, unicode_character_matches_itself) {
  EXPECT_TRUE(matches("é", "café"));
  EXPECT_TRUE(matches("^é$", "é"));
  EXPECT_TRUE(matches("^😀$", "😀"));
  EXPECT_TRUE(matches("^日本$", "日本"));
  EXPECT_TRUE(matches("^(é|a)$", "é"));
  EXPECT_TRUE(matches("^(é)+$", "éé"));
  EXPECT_TRUE(matches("^é{2}$", "éé"));
  EXPECT_TRUE(matches("^[é]$", "é"));
  EXPECT_TRUE(matches("^[^a]$", "é"));
}

TEST(SchemaValidationPatternTest,
     dot_matches_any_character_except_line_breaks) {
  EXPECT_TRUE(matches("^a.b$", "axb"));
  // the guide's way to allow line breaks
  EXPECT_TRUE(matches("^\\{\\{(.|[\\r\\n])*\\}\\}$", "{{ foo\nbar }}"));
  EXPECT_FALSE(matches("^\\{\\{(.|[\\r\\n])*\\}\\}$", "{ foo }"));
  EXPECT_TRUE(matches("^...$", "abc"));
  EXPECT_FALSE(matches("a.c", "ac"));
  EXPECT_TRUE(matches("^.$", "é"));
  EXPECT_TRUE(matches("^a.c$", "aéc"));
  EXPECT_FALSE(matches("^a.b$", "a\nb"));
  EXPECT_FALSE(matches("^a.b$", "a\rb"));
}

TEST(SchemaValidationPatternTest, caret_matches_only_at_the_start) {
  EXPECT_FALSE(matches("^b", "abc"));
  EXPECT_FALSE(matches("^b", "a\nb"));
}

TEST(SchemaValidationPatternTest, dollar_matches_only_at_the_end) {
  EXPECT_TRUE(matches("c$", "abc"));
  // an escaped $ or a $ inside [...] is a literal character
  EXPECT_TRUE(matches("^\\$$", "$"));
  EXPECT_TRUE(matches("^a\\$b$", "a$b"));
  EXPECT_TRUE(matches("^[$]$", "$"));
  EXPECT_TRUE(matches("^[\\]$]$", "$"));
  EXPECT_TRUE(matches("a$|b", "xb"));
  EXPECT_FALSE(matches("a$", "a\nb"));
  EXPECT_FALSE(matches("^a$", "a\n"));
  EXPECT_FALSE(matches("^a$", "a\r\n"));
  EXPECT_FALSE(matches("^[a-z]+$", "bob\n"));
  EXPECT_FALSE(matches("a$|b", "a\n"));
}

TEST(SchemaValidationPatternTest, groups_and_alternation) {
  EXPECT_TRUE(matches("^(ab)+$", "abab"));
  EXPECT_TRUE(matches("^(a|b)$", "b"));
  EXPECT_FALSE(matches("^(a|b)$", "c"));
  EXPECT_TRUE(matches("^((a)(b))+$", "abab"));
  EXPECT_TRUE(matches("^ab|cd$", "abx"));
  EXPECT_TRUE(matches("^ab|cd$", "xcd"));
  EXPECT_FALSE(matches("^ab|cd$", "xabx"));
  EXPECT_TRUE(matches("^(a|)$", ""));
}

TEST(SchemaValidationPatternTest, character_sets_and_ranges) {
  EXPECT_TRUE(matches("^[abc]$", "b"));
  EXPECT_TRUE(matches("^[a-z]$", "m"));
  EXPECT_FALSE(matches("^[^abc]$", "b"));
  EXPECT_TRUE(matches("^[^a-z]$", "1"));
  EXPECT_TRUE(matches("^[a-zA-Z0-9]+$", "Az9"));
  EXPECT_FALSE(matches("^[a-zA-Z0-9]+$", "a-b"));
  EXPECT_TRUE(matches("^[-a]$", "-"));
  EXPECT_TRUE(matches("^[a-]$", "-"));
  EXPECT_TRUE(matches("^[.]$", "."));
  EXPECT_FALSE(matches("^[.]$", "x"));
}

TEST(SchemaValidationPatternTest, repetition) {
  EXPECT_FALSE(matches("^a+$", ""));
  EXPECT_TRUE(matches("^a*$", ""));
  EXPECT_TRUE(matches("^a?b$", "b"));
  EXPECT_FALSE(matches("^a{2}$", "aaa"));
  EXPECT_TRUE(matches("^a{2,3}$", "aaa"));
  EXPECT_TRUE(matches("^a{2,}$", "aaaa"));
  EXPECT_FALSE(matches("^a{2,}$", "a"));
  // non-greedy forms: validity only depends on whether a match exists
  EXPECT_TRUE(matches("^a+?$", "aaa"));
  EXPECT_TRUE(matches("^a*?b$", "aab"));
  EXPECT_TRUE(matches("^a??b$", "ab"));
  EXPECT_TRUE(matches("^a{2,3}?$", "aaa"));
  EXPECT_TRUE(matches("^a{2,}?$", "aaaa"));
  EXPECT_TRUE(matches("^(ab){2}$", "abab"));
  EXPECT_FALSE(matches("^(ab){2}$", "ab"));
  EXPECT_TRUE(matches("^a{0}$", ""));
}

TEST(SchemaValidationPatternTest, lookahead) {
  EXPECT_TRUE(matches("a(?=b)", "ab"));
  EXPECT_FALSE(matches("a(?=b)", "ac"));
  EXPECT_FALSE(matches("a(?!b)", "ab"));
  EXPECT_TRUE(matches("a(?!b)", "ac"));
  EXPECT_TRUE(matches("^(?=.*[0-9])[a-z0-9]+$", "abc1"));
  EXPECT_FALSE(matches("^(?=.*[0-9])[a-z0-9]+$", "abc"));
  EXPECT_FALSE(matches("^(?!admin$)[a-z]+$", "admin"));
  EXPECT_TRUE(matches("^(?!admin$)[a-z]+$", "admins"));
}

TEST(SchemaValidationPatternTest, standard_escapes) {
  EXPECT_TRUE(matches("^a\\nb$", "a\nb"));
  EXPECT_TRUE(matches("^a\\tb$", "a\tb"));
  EXPECT_TRUE(matches("^a\\rb$", "a\rb"));
  EXPECT_TRUE(matches("^\\(\\)$", "()"));
  EXPECT_TRUE(matches("^a\\.b$", "a.b"));
  EXPECT_FALSE(matches("^a\\.b$", "axb"));
  EXPECT_TRUE(matches("^\\*\\+\\?$", "*+?"));
  EXPECT_TRUE(matches("^\\[\\]$", "[]"));
  EXPECT_TRUE(matches("^\\{\\}$", "{}"));
  EXPECT_TRUE(matches("^a\\|b$", "a|b"));
  EXPECT_TRUE(matches("^\\\\$", "\\"));
  EXPECT_TRUE(matches("^\\^$", "^"));
  EXPECT_TRUE(matches("^\\/$", "/"));
}

TEST(SchemaValidationPatternTest, phone_number_example_from_the_guide) {
  std::string const phone = "^(\\([0-9]{3}\\))?[0-9]{3}-[0-9]{4}$";
  EXPECT_TRUE(matches(phone, "555-1212"));
  EXPECT_TRUE(matches(phone, "(888)555-1212"));
  EXPECT_FALSE(matches(phone, "(888)555-1212 ext. 532"));
  EXPECT_FALSE(matches(phone, "(800)FLOWERS"));
}

TEST(SchemaValidationPatternTest, invalid_patterns_are_rejected_by_the_schema) {
  EXPECT_FALSE(isAccepted("("));
  EXPECT_FALSE(isAccepted("a)"));
  EXPECT_FALSE(isAccepted("[a-"));
  EXPECT_FALSE(isAccepted("a{2,1}"));
  EXPECT_FALSE(isAccepted("*a"));
  EXPECT_FALSE(isAccepted("\\"));
  EXPECT_FALSE(isAccepted("["));
  EXPECT_FALSE(isAccepted("(?"));
  EXPECT_FALSE(isAccepted("(a"));
  EXPECT_FALSE(isAccepted("a**"));
  EXPECT_FALSE(isAccepted("?a"));
}

TEST(SchemaValidationPatternTest, pattern_properties_follow_the_same_rules) {
  EXPECT_TRUE(keyMatches("^a", "abc"));
  EXPECT_FALSE(keyMatches("^a", "bac"));
  EXPECT_TRUE(keyMatches("b", "abc"));
  EXPECT_THROW(tao::json::schema(slice_to_value(keyRule("(").slice())),
               std::runtime_error);
  EXPECT_TRUE(keyMatches("^é$", "é"));
  EXPECT_FALSE(keyMatches("^a.b$", "a\nb"));
  EXPECT_FALSE(keyMatches("^a$", "a\n"));
}

TEST(SchemaValidationPatternTest, date_time_format_is_checked_with_a_regex) {
  EXPECT_TRUE(isDateTime("2020-01-01T00:00:00Z"));
  EXPECT_TRUE(isDateTime("2020-01-01T00:00:00.123+01:00"));
  EXPECT_FALSE(isDateTime("2020-13-01T00:00:00Z"));
  EXPECT_FALSE(isDateTime("2020-01-01T00:00:00Z\nxx"));
  EXPECT_FALSE(isDateTime("xx\n2020-01-01T00:00:00Z"));
  EXPECT_FALSE(isDateTime("٢٠٢٠-01-01T00:00:00Z"));
  EXPECT_FALSE(isDateTime("2020-01-01T00:00:00Z\n"));
}

TEST(SchemaValidationPatternTest, pattern_only_applies_to_strings) {
  EXPECT_TRUE(isValidJson(R"({"pattern": "^a$"})", "5"));
  EXPECT_TRUE(isValidJson(R"({"pattern": "^a$"})", "true"));
  EXPECT_TRUE(isValidJson(R"({"pattern": "^a$"})", "null"));
  EXPECT_TRUE(isValidJson(R"({"pattern": "^a$"})", R"(["b"])"));
  EXPECT_FALSE(isValidJson(R"({"pattern": "^a$"})", R"("b")"));
}

TEST(SchemaValidationPatternTest, nested_patterns_are_checked) {
  EXPECT_FALSE(isValidJson(R"({"properties": {"x": {"pattern": "^a$"}}})",
                           R"({"x": "b"})"));
  EXPECT_TRUE(isValidJson(R"({"properties": {"x": {"pattern": "^a$"}}})",
                          R"({"x": "a", "y": "b"})"));
  EXPECT_FALSE(
      isValidJson(R"({"items": {"pattern": "^a$"}})", R"(["a", "b"])"));
  EXPECT_TRUE(isValidJson(R"({"items": {"pattern": "^a$"}})", R"(["a", "a"])"));
  EXPECT_TRUE(isValidJson(
      R"({"anyOf": [{"pattern": "^a$"}, {"pattern": "^b$"}]})", R"("b")"));
  EXPECT_FALSE(isValidJson(
      R"({"anyOf": [{"pattern": "^a$"}, {"pattern": "^b$"}]})", R"("c")"));
  EXPECT_FALSE(isValidJson(R"({"not": {"pattern": "^a$"}})", R"("a")"));
  EXPECT_TRUE(isValidJson(R"({"not": {"pattern": "^a$"}})", R"("b")"));
}

TEST(SchemaValidationPatternTest, every_matching_pattern_property_applies) {
  std::string const rule =
      R"({"patternProperties": {"^s_": {"type": "string"}, "^n_": {"type": "number"}}})";
  EXPECT_TRUE(isValidJson(rule, R"({"s_x": "a", "n_y": 1})"));
  EXPECT_FALSE(isValidJson(rule, R"({"s_x": 1})"));
  EXPECT_TRUE(isValidJson(rule, R"({"other": 1})"));
  EXPECT_FALSE(isValidJson(
      R"({"patternProperties": {"^a": {"type": "string"}, "b$": {"maxLength": 2}}})",
      R"({"ab": "xyz"})"));
}

TEST(SchemaValidationPatternTest,
     killed_validation_stops_pathological_matches) {
  std::string const value = "\"" + std::string(30, 'a') + "!\"";
  EXPECT_TRUE(isStoppedByKill(R"({"pattern": "^(a+)+$"})", value));
  // the padded pattern from the bug report
  EXPECT_TRUE(isStoppedByKill(
      R"({"pattern": "^(a+)+$|)" + std::string(992, 'x') + R"("})",
      "\"" + std::string(10000, 'a') + "!\""));
  // the token must reach nested schemas too
  EXPECT_TRUE(isStoppedByKill(R"({"anyOf": [{"pattern": "^(a+)+$"}]})", value));
  EXPECT_TRUE(isStoppedByKill(R"({"items": {"pattern": "^(a+)+$"}})",
                              "[" + value + "]"));
  EXPECT_TRUE(
      isStoppedByKill(R"({"properties": {"x": {"pattern": "^(a+)+$"}}})",
                      R"({"x": )" + value + "}"));
  EXPECT_TRUE(isStoppedByKill(R"({"patternProperties": {"^(a+)+$": {}}})",
                              "{" + value + ": 1}"));
}

}  // namespace arangodb::validation

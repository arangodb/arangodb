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

#include "Aql/AqlItemBlockHelper.h"
#include "Aql/Executor/AqlExecutorTestCase.h"
#include "Aql/RowFetcherHelper.h"
#include "Mocks/Servers.h"
#include "gtest/gtest.h"

#include "Aql/AqlCall.h"
#include "Aql/AqlItemBlock.h"
#include "Aql/ExecutionBlockImpl.h"
#include "Aql/ExecutionEngine.h"
#include "Aql/Executor/EnumerateListExecutor.h"
#include "Aql/OutputAqlItemRow.h"
#include "Aql/Stats.h"
#include "Basics/GlobalResourceMonitor.h"
#include "Basics/ResourceUsage.h"
#include "Transaction/Context.h"
#include "Transaction/Methods.h"

#include <velocypack/Builder.h>

using namespace arangodb;
using namespace arangodb::aql;

namespace arangodb {
namespace tests {
namespace aql {

// test inner executor behaviour
class EnumerateListExecutorTest : public AqlExecutorTestCase<false> {
 protected:
  ExecutionState state;
  NoStats stats;
  AqlCall call;

  arangodb::GlobalResourceMonitor global{};
  arangodb::ResourceMonitor monitor{global};
  AqlItemBlockManager itemBlockManager{monitor};

  EnumerateListExecutorTest()
      : AqlExecutorTestCase(), itemBlockManager(monitor) {}
};

TEST_F(EnumerateListExecutorTest, test_check_state_first_row_border) {
  // old styled test, to test the inner step-states of our executor

  // This fetcher will not be called!
  // After Execute is done this fetcher shall be removed, the Executor does not
  // need it anymore!
  auto fakeUnusedBlock = VPackParser::fromJson("[  ]");
  SingleRowFetcherHelper<::arangodb::aql::BlockPassthrough::Disable> fetcher(
      itemBlockManager, fakeUnusedBlock->steal(), false);

  // This is the relevant part of the test
  auto block = itemBlockManager.requestBlock(1000, 5);
  RegisterInfos registerInfos(RegIdSet{3}, RegIdSet{4}, 4, 5, {},
                              {RegIdSet{0, 1, 2, 3}});
  Variable var("test", std::numeric_limits<VariableId>::max(), false, monitor);
  std::vector<const Variable*> variableId{&var};
  EnumerateListExecutorInfos executorInfos(3, {4}, *fakedQuery, nullptr,
                                           std::move(variableId), {});
  EnumerateListExecutor testee(fetcher, executorInfos);
  SharedAqlItemBlockPtr inBlock =
      buildBlock<4>(itemBlockManager, {{{{1}, {2}, {3}, {R"([true, 1,
      2])"}}},
                                       {{{1}, {2}, {3}, {R"([true, 1,
                                       2])"}}}});

  AqlItemBlockInputRange input{MainQueryState::DONE, 0, inBlock, 0};
  OutputAqlItemRow output(std::move(block), registerInfos.getOutputRegisters(),
                          registerInfos.registersToKeep(),
                          registerInfos.registersToClear());

  // receive first 3 of 6 results in total
  AqlCall myCall{0u, AqlCall::Infinity{}, 3u, false};

  output.setCall(std::move(myCall));
  EXPECT_EQ(output.numRowsWritten(), 0);
  {
    // reach the end (edge) of our first row, check that we do not return DONE
    // here!
    auto const [state, stats, call] = testee.produceRows(input, output);
    EXPECT_EQ(state, ExecutorState::HASMORE);
    EXPECT_EQ(output.numRowsWritten(), 3);
  }
}

TEST_F(EnumerateListExecutorTest, test_check_state_second_row_border) {
  // old styled test, to test the inner step-states of our executor

  // This fetcher will not be called!
  // After Execute is done this fetcher shall be removed, the Executor does not
  // need it anymore!
  auto fakeUnusedBlock = VPackParser::fromJson("[  ]");
  SingleRowFetcherHelper<::arangodb::aql::BlockPassthrough::Disable> fetcher(
      itemBlockManager, fakeUnusedBlock->steal(), false);

  // This is the relevant part of the test
  auto block = itemBlockManager.requestBlock(1000, 5);
  RegisterInfos registerInfos(RegIdSet{3}, RegIdSet{4}, 4, 5, {},
                              {RegIdSet{0, 1, 2, 3}});
  Variable var("test", std::numeric_limits<VariableId>::max(), false, monitor);
  std::vector<const Variable*> variableId{&var};
  EnumerateListExecutorInfos executorInfos(3, {4}, *fakedQuery, nullptr,
                                           std::move(variableId), {});
  EnumerateListExecutor testee(fetcher, executorInfos);
  SharedAqlItemBlockPtr inBlock =
      buildBlock<4>(itemBlockManager, {{{{1}, {2}, {3}, {R"([true, 1,
      2])"}}},
                                       {{{1}, {2}, {3}, {R"([true, 1,
                                       2])"}}}});

  AqlItemBlockInputRange input{MainQueryState::DONE, 0, inBlock, 0};
  OutputAqlItemRow output(std::move(block), registerInfos.getOutputRegisters(),
                          registerInfos.registersToKeep(),
                          registerInfos.registersToClear());

  // receive 6 of 6 results in total
  AqlCall myCall{0u, AqlCall::Infinity{}, 6u, false};

  output.setCall(myCall);
  EXPECT_EQ(output.numRowsWritten(), 0);
  {
    // reach the end (edge) of our second row, check that we do not return DONE
    // here!
    auto const [state, stats, call] = testee.produceRows(input, output);
    EXPECT_EQ(state, ExecutorState::DONE);
    EXPECT_EQ(output.numRowsWritten(), 6);
  }
}

TEST_F(EnumerateListExecutorTest, skips_and_produces_from_compact_arrays) {
  auto fakeUnusedBlock = VPackParser::fromJson("[  ]");
  SingleRowFetcherHelper<::arangodb::aql::BlockPassthrough::Disable> fetcher(
      itemBlockManager, fakeUnusedBlock->steal(), false);

  RegisterInfos registerInfos(RegIdSet{0}, RegIdSet{1}, 1, 2, {},
                              {RegIdSet{0}});
  Variable var("test", std::numeric_limits<VariableId>::max(), false, monitor);
  std::vector<const Variable*> variableId{&var};
  EnumerateListExecutorInfos executorInfos(0, {1}, *fakedQuery, nullptr,
                                           std::move(variableId), {});
  EnumerateListExecutor testee(fetcher, executorInfos);

  auto const elements = std::vector<std::string>{
      "a", "a string that is not stored inline", "", "ccc", "dd", "eeeee"};
  velocypack::Builder compact;
  compact.openArray(/*unindexed*/ true);
  for (auto const& element : elements) {
    compact.add(velocypack::Value(element));
  }
  compact.close();
  ASSERT_EQ(compact.slice().head(), 0x13);

  auto inBlock = itemBlockManager.requestBlock(2, 1);
  inBlock->emplaceValue(0, 0, compact.slice());
  inBlock->emplaceValue(1, 0, compact.slice());
  AqlItemBlockInputRange input{MainQueryState::DONE, 0, inBlock, 0};

  AqlCall skipCall{2u, AqlCall::Infinity{}, AqlCall::Infinity{}, false};
  auto const [skipState, skipStats, skipped, skipUpstreamCall] =
      testee.skipRowsRange(input, skipCall);
  EXPECT_EQ(skipState, ExecutorState::HASMORE);
  EXPECT_EQ(skipped, 2);

  OutputAqlItemRow output(itemBlockManager.requestBlock(1000, 2),
                          registerInfos.getOutputRegisters(),
                          registerInfos.registersToKeep(),
                          registerInfos.registersToClear());
  output.setCall(AqlCall{});
  auto const [state, stats, call] = testee.produceRows(input, output);
  EXPECT_EQ(state, ExecutorState::DONE);

  auto result = output.stealBlock();
  ASSERT_NE(result, nullptr);
  ASSERT_EQ(result->numRows(), 2 * elements.size() - 2);
  for (size_t row = 0; row < result->numRows(); ++row) {
    EXPECT_EQ(result->getValueReference(row, 1).slice().stringView(),
              elements[(row + 2) % elements.size()]);
  }
}

// new framework tests
using EnumerateListTestHelper = ExecutorTestHelper<1, 1>;
using EnumerateListParamType = std::tuple<SplitType>;

class EnumerateListExecutorTestProduce
    : public AqlExecutorTestCaseWithParam<EnumerateListParamType, false> {
 protected:
  SharedAqlItemBlockPtr block;
  NoStats stats;
  Variable var;
  std::vector<const Variable*> variableId;
  EnumerateListExecutorInfos executorInfos;

  EnumerateListExecutorTestProduce()
      : var("test", std::numeric_limits<VariableId>::max(), false, monitor),
        variableId{&var},
        executorInfos(0, {1}, *fakedQuery, nullptr, std::move(variableId), {}) {
  }

  auto makeRegisterInfos(RegisterId inputRegister = 0,
                         RegisterId outputRegister = 1,
                         RegisterCount nrInputRegister = 1,
                         RegisterCount nrOutputRegister = 2,
                         RegIdSet regToClear = {},
                         RegIdSetStack regToKeep = {RegIdSet{0}})
      -> RegisterInfos {
    auto infos =
        RegisterInfos{RegIdSet{inputRegister}, RegIdSet{outputRegister},
                      nrInputRegister,         nrOutputRegister,
                      std::move(regToClear),   std::move(regToKeep)};
    block = itemBlockManager.requestBlock(1000, nrOutputRegister);
    return infos;
  }

  auto makeExecutorInfos(RegisterId inputRegister = 0,
                         RegisterId outputRegister = 1)
      -> EnumerateListExecutorInfos {
    Variable var("test", std::numeric_limits<VariableId>::max(), false,
                 monitor);
    std::vector<const Variable*> variableId{&var};
    EnumerateListExecutorInfos infos{inputRegister,         {outputRegister},
                                     *fakedQuery,           nullptr,
                                     std::move(variableId), {}};
    return infos;
  }
};

TEST_P(EnumerateListExecutorTestProduce, empty_array_1) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([])"}}})
      .setInputSplitType(split)
      .expectOutput({}, {})
      .setCall(AqlCall{0, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
      .expectSkipped(0)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, invalid_value_1) {
  auto [split] = GetParam();

  try {
    makeExecutorTestHelper<1, 1>()
        .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                            makeExecutorInfos())
        .setInputValue({{1}})
        .setInputSplitType(split)
        .setCall(AqlCall{0, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
        .expectOutput({}, {})
        .expectSkipped(0)
        .expectedState(ExecutionState::DONE)
        .run();
    FAIL();
  } catch (arangodb::basics::Exception const& e) {
    ASSERT_EQ(e.code(), TRI_ERROR_QUERY_ARRAY_EXPECTED);
  }
}

TEST_P(EnumerateListExecutorTestProduce, default_1) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 1, 2])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
      .expectOutput({1}, {{1}, {1}, {2}})
      .expectSkipped(0)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, offset_1) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 2, 3, 4, 5, 6, 7, 8, 9, 10])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{5, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
      .expectOutput({1}, {{6}, {7}, {8}, {9}, {10}})
      .expectSkipped(5)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, offset_2) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 2, 3, 4, 5, 6, 7, 8, 9, 10])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{3, AqlCall::Infinity{}, 2u, false})
      .expectOutput({1}, {{4}, {5}})
      .expectSkipped(3)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, offset_3) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 2, 3, 4, 5, 6, 7, 8, 9, 10])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{7, AqlCall::Infinity{}, 3u, false})
      .expectOutput({1}, {{8}, {9}, {10}})
      .expectSkipped(7)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, offset_4) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 2, 3, 4, 5, 6, 7, 8, 9, 10])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{5, AqlCall::Infinity{}, 2u, true})
      .expectOutput({1}, {{6}, {7}})
      .expectSkipped(8)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, offset_5) {
  auto [split] = GetParam();

  makeExecutorTestHelper<1, 1>()
      .addConsumer<EnumerateListExecutor>(makeRegisterInfos(),
                                          makeExecutorInfos())
      .setInputValue({{{R"([1, 2, 3, 4, 5, 6, 7, 8, 9, 10])"}}})
      .setInputSplitType(split)
      .setCall(AqlCall{7, AqlCall::Infinity{}, 3u, true})
      .expectOutput({1}, {{8}, {9}, {10}})
      .expectSkipped(7)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, default_multiple_1) {
  auto [split] = GetParam();

  makeExecutorTestHelper<4, 5>()
      .addConsumer<EnumerateListExecutor>(
          makeRegisterInfos(3, 4, 4, 5, {}, {RegIdSet{0, 1, 2, 3}}),
          makeExecutorInfos(3, 4))
      .setInputValue({{1, 2, 3, R"([1, 2, 3])"}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
      .expectOutput({0, 1, 2, 3, 4},
                    {{RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 1},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 2},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 3}}})
      .expectSkipped(0)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, default_multiple_2) {
  auto [split] = GetParam();

  makeExecutorTestHelper<4, 5>()
      .addConsumer<EnumerateListExecutor>(
          makeRegisterInfos(3, 4, 4, 5, {}, {RegIdSet{0, 1, 2, 3}}),
          makeExecutorInfos(3, 4))
      .setInputValue({RowBuilder<4>{1, 2, 3, R"([1, 2, 3])"},
                      RowBuilder<4>{1, 2, 3, R"([4, 5, 6])"}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, AqlCall::Infinity{}, AqlCall::Infinity{}, false})
      .expectOutput({0, 1, 2, 3, 4},
                    {{RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 1},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 2},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 3},
                      RowBuilder<5>{1, 2, 3, R"([4, 5, 6])", 4},
                      RowBuilder<5>{1, 2, 3, R"([4, 5, 6])", 5},
                      RowBuilder<5>{1, 2, 3, R"([4, 5, 6])", 6}}})
      .expectSkipped(0)
      .expectedState(ExecutionState::DONE)
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, default_border_first_array_soft) {
  auto [split] = GetParam();

  makeExecutorTestHelper<4, 5>()
      .addConsumer<EnumerateListExecutor>(
          makeRegisterInfos(3, 4, 4, 5, {}, {RegIdSet{0, 1, 2, 3}}),
          makeExecutorInfos(3, 4))
      .setInputValue({RowBuilder<4>{1, 2, 3, R"([1, 2, 3])"},
                      RowBuilder<4>{1, 2, 3, R"([4, 5, 6])"}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, 3u, AqlCall::Infinity{}, false})
      .expectOutput({0, 1, 2, 3, 4},
                    {{RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 1},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 2},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 3}}})
      .expectSkipped(0)
      .expectedState(ExecutionState::HASMORE)  // hasmore because ofsoftLimit
      .run();
}

TEST_P(EnumerateListExecutorTestProduce, default_border_first_array_hard) {
  auto [split] = GetParam();

  makeExecutorTestHelper<4, 5>()
      .addConsumer<EnumerateListExecutor>(
          makeRegisterInfos(3, 4, 4, 5, {}, {RegIdSet{0, 1, 2, 3}}),
          makeExecutorInfos(3, 4))
      .setInputValue({RowBuilder<4>{1, 2, 3, R"([1, 2, 3])"},
                      RowBuilder<4>{1, 2, 3, R"([4, 5, 6])"}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, AqlCall::Infinity{}, 3u, false})
      .expectOutput({0, 1, 2, 3, 4},
                    {{RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 1},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 2},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 3}}})
      .expectSkipped(0)
      .expectedState(ExecutionState::DONE)  // done because of hardLimit
      .run();
}

TEST_P(EnumerateListExecutorTestProduce,
       default_border_first_array_hard_fullcount) {
  auto [split] = GetParam();

  makeExecutorTestHelper<4, 5>()
      .addConsumer<EnumerateListExecutor>(
          makeRegisterInfos(3, 4, 4, 5, {}, {RegIdSet{0, 1, 2, 3}}),
          makeExecutorInfos(3, 4))
      .setInputValue({RowBuilder<4>{1, 2, 3, R"([1, 2, 3])"},
                      RowBuilder<4>{1, 2, 3, R"([4, 5, 6])"}})
      .setInputSplitType(split)
      .setCall(AqlCall{0, AqlCall::Infinity{}, 3u, true})
      .expectOutput({0, 1, 2, 3, 4},
                    {{RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 1},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 2},
                      RowBuilder<5>{1, 2, 3, R"([1, 2, 3])", 3}}})
      .expectSkipped(3)  // skipped amount of 3 in the fullCount phase
      .expectedState(ExecutionState::DONE)
      .run();
}

INSTANTIATE_TEST_CASE_P(EnumerateListExecutor, EnumerateListExecutorTestProduce,
                        ::testing::Values(splitIntoBlocks<2, 3>,
                                          splitIntoBlocks<3, 4>, splitStep<2>));

// namespace aql

}  // namespace aql
}  // namespace tests
}  // namespace arangodb

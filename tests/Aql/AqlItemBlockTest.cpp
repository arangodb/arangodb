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

#include "AqlItemBlockHelper.h"
#include "gtest/gtest.h"

#include "Aql/InputAqlItemRow.h"
#include "Aql/OutputAqlItemRow.h"
#include "Aql/ShadowAqlItemRow.h"
#include "Basics/GlobalResourceMonitor.h"
#include "Basics/ResourceUsage.h"
#include "Basics/VelocyPackHelper.h"

#include <velocypack/Builder.h>
#include <velocypack/Slice.h>
#include <boost/container/flat_set.hpp>

#include <cstring>
#include <memory>
#include <vector>

using namespace arangodb;
using namespace arangodb::aql;
using namespace arangodb::basics;

namespace arangodb {
namespace tests {
namespace aql {

class AqlItemBlockTest : public ::testing::Test {
 protected:
  arangodb::GlobalResourceMonitor global{};
  arangodb::ResourceMonitor monitor{global};
  AqlItemBlockManager itemBlockManager{monitor};
  std::shared_ptr<VPackBuilder> _dummyData{VPackParser::fromJson(R"(
          [
              "a",
              "b",
              "c",
              "d",
              {
                  "a": "b",
                  "this": "is too large to be inlined"
              },
              {
                  "c": "d",
                  "this": "is too large to be inlined"
              }
          ]
      )")};

  VPackSlice dummyData(size_t index) {
    TRI_ASSERT(index < _dummyData->slice().length());
    return _dummyData->slice().at(index);
  }

  void compareWithDummy(SharedAqlItemBlockPtr const& testee, size_t row,
                        RegisterId column, size_t dummyIndex) {
    EXPECT_EQ(VelocyPackHelper::compare(
                  testee->getValueReference(row, column).slice(),
                  dummyData(dummyIndex), false),
              0)
        << testee->getValueReference(row, column).slice().toJson() << " vs "
        << dummyData(dummyIndex).toJson();
  }

  void assertShadowRowIndexes(SharedAqlItemBlockPtr const& testee,
                              std::vector<size_t> indexes) {
    if (indexes.empty()) {
      EXPECT_FALSE(testee->hasShadowRows());
      EXPECT_EQ(testee->numShadowRows(), 0);
    } else {
      EXPECT_TRUE(testee->hasShadowRows());
      EXPECT_GT(testee->numShadowRows(), 0);
    }

    auto [sb, se] = testee->getShadowRowIndexesFrom(0);
    EXPECT_EQ(std::distance(sb, se), indexes.size());
    for (auto const& it : indexes) {
      EXPECT_NE(std::find(sb, se, it), se);
    }
    size_t old = 0;
    // Set is ordered increasingly
    auto it = sb;
    while (it != se) {
      ASSERT_LE(old, *it);
      old = *it;
      ++it;
    }
  }
};

TEST_F(AqlItemBlockTest, test_get_block_id) {
  EXPECT_EQ(itemBlockManager.getBucketId(0), 0);
  EXPECT_EQ(itemBlockManager.getBucketId(1), 0);
  EXPECT_EQ(itemBlockManager.getBucketId(2), 1);
  EXPECT_EQ(itemBlockManager.getBucketId(3), 1);
  EXPECT_EQ(itemBlockManager.getBucketId(4), 2);
  EXPECT_EQ(itemBlockManager.getBucketId(5), 2);
  EXPECT_EQ(itemBlockManager.getBucketId(6), 2);
  EXPECT_EQ(itemBlockManager.getBucketId(7), 2);
  EXPECT_EQ(itemBlockManager.getBucketId(8), 3);
  EXPECT_EQ(itemBlockManager.getBucketId(9), 3);
  EXPECT_EQ(itemBlockManager.getBucketId(10), 3);
  EXPECT_EQ(itemBlockManager.getBucketId(15), 3);
  EXPECT_EQ(itemBlockManager.getBucketId(16), 4);
  EXPECT_EQ(itemBlockManager.getBucketId(31), 4);
  EXPECT_EQ(itemBlockManager.getBucketId(32), 5);
  EXPECT_EQ(itemBlockManager.getBucketId(63), 5);
  EXPECT_EQ(itemBlockManager.getBucketId(64), 6);
  EXPECT_EQ(itemBlockManager.getBucketId(100), 6);
  EXPECT_EQ(itemBlockManager.getBucketId(127), 6);
  EXPECT_EQ(itemBlockManager.getBucketId(128), 7);
  EXPECT_EQ(itemBlockManager.getBucketId(255), 7);
  EXPECT_EQ(itemBlockManager.getBucketId(256), 8);
  EXPECT_EQ(itemBlockManager.getBucketId(511), 8);
  EXPECT_EQ(itemBlockManager.getBucketId(512), 9);
  EXPECT_EQ(itemBlockManager.getBucketId(1000), 9);
  EXPECT_EQ(itemBlockManager.getBucketId(1023), 9);
  EXPECT_EQ(itemBlockManager.getBucketId(1024), 10);
  EXPECT_EQ(itemBlockManager.getBucketId(2048), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(4095), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(4096), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(4097), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(5000), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(8192), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(10000), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(100000), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(1000000), 11);
  EXPECT_EQ(itemBlockManager.getBucketId(10000000), 11);
}

TEST_F(AqlItemBlockTest, test_read_values_reference) {
  auto block = buildBlock<2>(itemBlockManager, {{{{1}, {2}}}, {{{3}, {4}}}});
  EXPECT_EQ(block->getValueReference(0, 0).toInt64(), 1);
  EXPECT_EQ(block->getValueReference(0, 1).toInt64(), 2);
  EXPECT_EQ(block->getValueReference(1, 0).toInt64(), 3);
  EXPECT_EQ(block->getValueReference(1, 1).toInt64(), 4);
}

TEST_F(AqlItemBlockTest, test_read_values_copy) {
  auto block = buildBlock<2>(itemBlockManager, {{{{5}, {6}}}, {{{7}, {8}}}});
  EXPECT_EQ(block->getValue(0, 0).toInt64(), 5);
  EXPECT_EQ(block->getValue(0, 1).toInt64(), 6);
  EXPECT_EQ(block->getValue(1, 0).toInt64(), 7);
  EXPECT_EQ(block->getValue(1, 1).toInt64(), 8);
}

TEST_F(AqlItemBlockTest, test_write_values) {
  auto block = itemBlockManager.requestBlock(2, 2);
  AqlValue a(AqlValueHintInt(1));
  AqlValue b(AqlValueHintInt(2));
  AqlValue c(AqlValueHintInt(3));
  AqlValue d(AqlValueHintInt(4));

  block->setValue(0, 0, a);
  block->setValue(0, 1, b);
  block->setValue(1, 0, c);
  block->setValue(1, 1, d);

  EXPECT_EQ(block->getValueReference(0, 0).toInt64(), 1);
  EXPECT_EQ(block->getValueReference(0, 1).toInt64(), 2);
  EXPECT_EQ(block->getValueReference(1, 0).toInt64(), 3);
  EXPECT_EQ(block->getValueReference(1, 1).toInt64(), 4);
}

TEST_F(AqlItemBlockTest, test_emplace_values) {
  auto block = itemBlockManager.requestBlock(2, 2);
  block->emplaceValue(0, 0, AqlValueHintInt(1));
  block->emplaceValue(0, 1, AqlValueHintInt(2));
  block->emplaceValue(1, 0, AqlValueHintInt(3));
  block->emplaceValue(1, 1, AqlValueHintInt(4));

  EXPECT_EQ(block->getValueReference(0, 0).toInt64(), 1);
  EXPECT_EQ(block->getValueReference(0, 1).toInt64(), 2);
  EXPECT_EQ(block->getValueReference(1, 0).toInt64(), 3);
  EXPECT_EQ(block->getValueReference(1, 1).toInt64(), 4);
}

TEST_F(AqlItemBlockTest, test_block_contains_shadow_rows) {
  auto block = buildBlock<1>(itemBlockManager, {{{5}}, {{6}}, {{7}}, {{8}}});

  // No shadow Rows included
  assertShadowRowIndexes(block, {});

  // add a shadow row
  block->makeShadowRow(1, 0);
  assertShadowRowIndexes(block, {1});

  // add another shadow row
  block->makeShadowRow(2, 0);
  assertShadowRowIndexes(block, {1, 2});
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_1) {
  auto block = itemBlockManager.requestBlock(2, 2);

  block->emplaceValue(0, 0, dummyData(0));
  block->emplaceValue(0, 1, dummyData(1));
  block->emplaceValue(1, 0, dummyData(2));
  block->emplaceValue(1, 1, dummyData(4));
  VPackBuilder result;
  result.openObject();
  block->toVelocyPack(nullptr, result);
  ASSERT_TRUE(result.isOpenObject());
  result.close();

  SharedAqlItemBlockPtr testee =
      itemBlockManager.requestAndInitBlock(result.slice());

  // Check exposed attributes
  EXPECT_EQ(testee->numRows(), block->numRows());
  EXPECT_EQ(testee->numRegisters(), block->numRegisters());
  EXPECT_EQ(testee->numEntries(), block->numEntries());
  EXPECT_EQ(testee->capacity(), block->capacity());
  // check data
  compareWithDummy(testee, 0, 0, 0);
  compareWithDummy(testee, 0, 1, 1);
  compareWithDummy(testee, 1, 0, 2);
  compareWithDummy(testee, 1, 1, 4);
  assertShadowRowIndexes(testee, {});
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_2) {
  // Only write a single value in a single line with 3 registers.
  // Use first, second and third position independently.
  // All other positions remain empty
  for (RegisterId::value_t dataPosition = 0; dataPosition < 3; ++dataPosition) {
    auto block = itemBlockManager.requestBlock(1, 3);

    block->emplaceValue(0, dataPosition, dummyData(4));
    VPackBuilder result;
    result.openObject();
    block->toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), block->numRows());
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    EXPECT_EQ(testee->numEntries(), block->numEntries());
    EXPECT_EQ(testee->capacity(), block->capacity());
    // check data
    for (RegisterId::value_t i = 0; i < 3; ++i) {
      if (i == dataPosition) {
        compareWithDummy(testee, 0, i, 4);
      } else {
        EXPECT_TRUE(testee->getValueReference(0, i).isEmpty());
      }
    }
    assertShadowRowIndexes(testee, {});
  }
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_3) {
  // Only write a single value twice in a single line with 3 registers.
  // Use first, second and third position as empty independently.
  // All other positions use the value
  for (RegisterId::value_t dataPosition = 0; dataPosition < 3; ++dataPosition) {
    auto block = itemBlockManager.requestBlock(1, 3);
    for (RegisterId::value_t i = 0; i < 3; ++i) {
      if (i != dataPosition) {
        block->emplaceValue(0, i, dummyData(4));
      }
    }
    VPackBuilder result;
    result.openObject();
    block->toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), block->numRows());
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    EXPECT_EQ(testee->numEntries(), block->numEntries());
    EXPECT_EQ(testee->capacity(), block->capacity());
    // check data
    for (RegisterId::value_t i = 0; i < 3; ++i) {
      if (i != dataPosition) {
        compareWithDummy(testee, 0, i, 4);
      } else {
        EXPECT_TRUE(testee->getValueReference(0, i).isEmpty());
      }
    }
    assertShadowRowIndexes(testee, {});
  }
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_shadowrows) {
  auto block = itemBlockManager.requestBlock(4, 2);

  block->emplaceValue(0, 0, dummyData(0));
  block->emplaceValue(0, 1, dummyData(1));

  block->emplaceValue(1, 0, dummyData(0));
  block->emplaceValue(1, 1, dummyData(1));
  block->makeShadowRow(1, 0);

  block->emplaceValue(2, 0, dummyData(2));
  block->emplaceValue(2, 1, dummyData(4));

  block->emplaceValue(3, 0, dummyData(2));
  block->emplaceValue(3, 1, dummyData(4));
  block->makeShadowRow(3, 0);

  assertShadowRowIndexes(block, {1, 3});

  VPackBuilder result;
  result.openObject();
  block->toVelocyPack(nullptr, result);
  ASSERT_TRUE(result.isOpenObject());
  result.close();

  SharedAqlItemBlockPtr testee =
      itemBlockManager.requestAndInitBlock(result.slice());

  // Check exposed attributes
  EXPECT_EQ(testee->numRows(), block->numRows());
  EXPECT_EQ(testee->numRegisters(), block->numRegisters());
  EXPECT_EQ(testee->numEntries(), block->numEntries());
  EXPECT_EQ(testee->capacity(), block->capacity());
  // check data
  EXPECT_FALSE(testee->isShadowRow(0));
  compareWithDummy(testee, 0, 0, 0);
  compareWithDummy(testee, 0, 1, 1);

  EXPECT_TRUE(testee->isShadowRow(1));
  compareWithDummy(testee, 1, 0, 0);
  compareWithDummy(testee, 1, 1, 1);

  EXPECT_FALSE(testee->isShadowRow(2));
  compareWithDummy(testee, 2, 0, 2);
  compareWithDummy(testee, 2, 1, 4);

  EXPECT_TRUE(testee->isShadowRow(3));
  compareWithDummy(testee, 3, 0, 2);
  compareWithDummy(testee, 3, 1, 4);

  assertShadowRowIndexes(testee, {1, 3});
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_slices) {
  auto block = itemBlockManager.requestBlock(2, 2);
  block->emplaceValue(0, 0, dummyData(4));
  block->emplaceValue(0, 1, dummyData(5));
  block->emplaceValue(1, 0, dummyData(0));
  block->emplaceValue(1, 1, dummyData(1));
  {
    auto slice = block->slice(0, 1);
    VPackBuilder result;
    result.openObject();
    slice->toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 4);
    compareWithDummy(testee, 0, 1, 5);
  }

  {
    auto slice = block->slice(1, 2);
    VPackBuilder result;
    result.openObject();
    slice->toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 0);
    compareWithDummy(testee, 0, 1, 1);

    assertShadowRowIndexes(testee, {});
  }
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_with_ranges) {
  auto block = itemBlockManager.requestBlock(3, 2);
  block->emplaceValue(0, 0, dummyData(4));
  block->emplaceValue(0, 1, dummyData(5));
  block->emplaceValue(1, 0, dummyData(0));
  block->emplaceValue(1, 1, dummyData(1));
  block->emplaceValue(2, 0, dummyData(2));
  block->emplaceValue(2, 1, dummyData(3));
  {
    // test range 0->1
    VPackBuilder result;
    result.openObject();
    block->toVelocyPack(0, 1, nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 4);
    compareWithDummy(testee, 0, 1, 5);

    assertShadowRowIndexes(testee, {});
  }

  {
    // Test range 1->2
    VPackBuilder result;
    result.openObject();
    block->toVelocyPack(1, 2, nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 0);
    compareWithDummy(testee, 0, 1, 1);

    assertShadowRowIndexes(testee, {});
  }

  {
    // Test range 0->2
    VPackBuilder result;
    result.openObject();
    block->toVelocyPack(0, 2, nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 2);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 4);
    compareWithDummy(testee, 0, 1, 5);
    compareWithDummy(testee, 1, 0, 0);
    compareWithDummy(testee, 1, 1, 1);

    assertShadowRowIndexes(testee, {});
  }
}

TEST_F(AqlItemBlockTest, test_serialization_deserialization_input_row) {
  auto block = itemBlockManager.requestBlock(2, 2);
  block->emplaceValue(0, 0, dummyData(4));
  block->emplaceValue(0, 1, dummyData(5));
  block->emplaceValue(1, 0, dummyData(0));
  block->emplaceValue(1, 1, dummyData(1));
  {
    InputAqlItemRow input{block, 0};
    VPackBuilder result;
    result.openObject();
    input.toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 4);
    compareWithDummy(testee, 0, 1, 5);
  }

  {
    InputAqlItemRow input{block, 1};
    VPackBuilder result;
    result.openObject();
    input.toVelocyPack(nullptr, result);
    ASSERT_TRUE(result.isOpenObject());
    result.close();

    SharedAqlItemBlockPtr testee =
        itemBlockManager.requestAndInitBlock(result.slice());

    // Check exposed attributes
    EXPECT_EQ(testee->numRows(), 1);
    EXPECT_EQ(testee->numRegisters(), block->numRegisters());
    // check data
    compareWithDummy(testee, 0, 0, 0);
    compareWithDummy(testee, 0, 1, 1);
    assertShadowRowIndexes(testee, {});
  }
}

TEST_F(AqlItemBlockTest, test_steal_value_shared_pointer_keeps_refcount) {
  auto const expected = VPackParser::fromJson(
      R"({"thisField": "is too large to be inlined, deliberately so"})");

  auto block = itemBlockManager.requestBlock(2, 1);
  AqlValue shared{AqlValueHintSliceCopy{expected->slice()}};
  block->setValue(0, 0, shared);
  block->setValue(1, 0, shared);

  InputAqlItemRow row{block, 0};
  AqlValue stolen = row.stealValue(RegisterId{0});
  AqlValueGuard guard{stolen, true};
  EXPECT_NE(stolen.data(), shared.data());

  block->destroyValue(0, 0);

  EXPECT_EQ(VelocyPackHelper::compare(block->getValueReference(1, 0).slice(),
                                      expected->slice(), false),
            0);
}

// A constant that is not folded into a const register (e.g. `NOOPT("...")`)
// evaluates to a slice pointer into the AST, and SubqueryStart copies that
// pointer into every shadow row. The sender dedups slice pointers by address,
// so the receiver shares one managed value across all shadow rows. See
// tests/js/client/aql/aql-subquery-shared-shadow-row-value-cluster.js for a
// query that produces this layout.
class ReceivedShadowRowsSharingValueTest : public AqlItemBlockTest {
 protected:
  std::shared_ptr<VPackBuilder> const constant{
      VPackParser::fromJson(R"("a constant string, too large to be inlined")")};
  size_t const size = constant->slice().byteSize();

  SharedAqlItemBlockPtr receiveTwoShadowRowsSharingValue() {
    auto sent = itemBlockManager.requestBlock(2, 1);
    for (size_t row : {0, 1}) {
      sent->setValue(row, 0,
                     AqlValue{AqlValueHintSliceNoCopy{constant->slice()}});
      sent->makeShadowRow(row, 0);
    }
    VPackBuilder serialized;
    serialized.openObject();
    sent->toVelocyPack(nullptr, serialized);
    serialized.close();
    return itemBlockManager.requestAndInitBlock(serialized.slice());
  }

  // If a value points to freed memory, reallocating that size class makes
  // the checks read garbage instead of stale bytes (ASan reports it anyway).
  std::vector<std::unique_ptr<uint8_t[]>> reuseFreedMemory() const {
    std::vector<std::unique_ptr<uint8_t[]>> reused;
    for (int i = 0; i < 16; ++i) {
      reused.emplace_back(new uint8_t[size]);
      std::memset(reused.back().get(), 0xff, size);
    }
    return reused;
  }

  void expectConstant(AqlValue const& value) const {
    ASSERT_FALSE(value.isEmpty());
    EXPECT_EQ(
        std::memcmp(value.slice().start(), constant->slice().start(), size), 0);
  }
};

TEST_F(ReceivedShadowRowsSharingValueTest, receiver_shares_one_allocation) {
  auto received = receiveTwoShadowRowsSharingValue();
  EXPECT_EQ(received->getValueReference(0, 0).data(),
            received->getValueReference(1, 0).data());
}

TEST_F(ReceivedShadowRowsSharingValueTest, clone_for_scatter) {
  auto received = receiveTwoShadowRowsSharingValue();

  SharedAqlItemBlockPtr copy = received->cloneDataAndMoveShadow();
  received.reset(nullptr);
  auto reused = reuseFreedMemory();

  for (size_t row : {0, 1}) {
    expectConstant(copy->getValueReference(row, 0));
  }
}

TEST_F(ReceivedShadowRowsSharingValueTest, move_into_separate_output_blocks) {
  auto received = receiveTwoShadowRowsSharingValue();
  // OutputAqlItemRow holds references to the register sets, so they must
  // outlive it
  RegIdSet const outputRegisters{};
  RegIdFlatSetStack const registersToKeep{RegIdFlatSet{0}, RegIdFlatSet{0}};
  RegIdFlatSet const registersToClear{};

  auto moveShadowRow = [&](size_t row) {
    OutputAqlItemRow output{itemBlockManager.requestBlock(1, 1),
                            outputRegisters, registersToKeep, registersToClear};
    ShadowAqlItemRow source{received, row};
    output.moveRow(source);
    output.advanceRow();
    return output.stealBlock();
  };

  // the first output block is shipped and released before the second row
  // moves
  moveShadowRow(0).reset(nullptr);
  auto reused = reuseFreedMemory();
  SharedAqlItemBlockPtr second = moveShadowRow(1);

  expectConstant(second->getValueReference(0, 0));
}

}  // namespace aql
}  // namespace tests
}  // namespace arangodb

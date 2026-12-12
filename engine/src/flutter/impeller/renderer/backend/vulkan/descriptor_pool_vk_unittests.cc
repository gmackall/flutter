// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <chrono>
#include <thread>

#include "flutter/testing/testing.h"  // IWYU pragma: keep.
#include "impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/descriptor_pool_vk.h"
#include "impeller/renderer/backend/vulkan/test/mock_vulkan.h"

namespace impeller {
namespace testing {

TEST(DescriptorPoolRecyclerVKTest, GetDescriptorPoolRecyclerCreatesNewPools) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();

  vk::UniqueDescriptorPool pool1 = context->GetDescriptorPoolRecycler()->Get();
  vk::UniqueDescriptorPool pool2 = context->GetDescriptorPoolRecycler()->Get();

  // The two descriptor pools should be different.
  EXPECT_NE(pool1.get(), pool2.get());

  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest, ReclaimMakesDescriptorPoolAvailable) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();

  {
    // Fetch a pool (which will be created).
    DescriptorPoolVK pool = DescriptorPoolVK(context);
    EXPECT_TRUE(
        pool.AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  }

  std::shared_ptr<DescriptorPoolVK> pool =
      context->GetDescriptorPoolRecycler()->GetDescriptorPool();

  // Now check that we only ever created one pool.
  std::shared_ptr<std::vector<std::string>> called =
      GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkCreateDescriptorPool"), 1u);

  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest, ReclaimDropsDescriptorPoolIfSizeIsExceeded) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();

  // Create 33 pools
  {
    std::vector<std::unique_ptr<DescriptorPoolVK>> pools;
    for (size_t i = 0u; i < 33; i++) {
      std::unique_ptr<DescriptorPoolVK> pool =
          std::make_unique<DescriptorPoolVK>(context);
      EXPECT_TRUE(
          pool->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
      pools.push_back(std::move(pool));
    }
  }

  std::shared_ptr<std::vector<std::string>> called =
      GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkCreateDescriptorPool"),
      33u);

  // Now create 33 more descriptor pools and observe that only one more is
  // allocated.
  {
    std::vector<std::shared_ptr<DescriptorPoolVK>> pools;
    for (size_t i = 0u; i < 33; i++) {
      std::shared_ptr<DescriptorPoolVK> pool =
          context->GetDescriptorPoolRecycler()->GetDescriptorPool();
      EXPECT_TRUE(
          pool->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
      pools.push_back(std::move(pool));
    }
  }

  std::shared_ptr<std::vector<std::string>> called_twice =
      GetMockVulkanFunctions(context->GetDevice());
  // 32 of the descriptor pools were recycled, so only one more is created.
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkCreateDescriptorPool"),
      34u);

  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest, MultipleCommandBuffersShareDescriptorPool) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();

  std::shared_ptr<CommandBuffer> cmd_buffer_1 = context->CreateCommandBuffer();
  std::shared_ptr<CommandBuffer> cmd_buffer_2 = context->CreateCommandBuffer();

  CommandBufferVK& vk_1 = CommandBufferVK::Cast(*cmd_buffer_1);
  CommandBufferVK& vk_2 = CommandBufferVK::Cast(*cmd_buffer_2);

  EXPECT_EQ(&vk_1.GetDescriptorPool(), &vk_2.GetDescriptorPool());

  // Resetting resources creates a new pool.
  context->DisposeThreadLocalCachedResources();

  std::shared_ptr<CommandBuffer> cmd_buffer_3 = context->CreateCommandBuffer();
  CommandBufferVK& vk_3 = CommandBufferVK::Cast(*cmd_buffer_3);

  EXPECT_NE(&vk_1.GetDescriptorPool(), &vk_3.GetDescriptorPool());

  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest, DescriptorsAreRecycled) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();

  {
    DescriptorPoolVK pool = DescriptorPoolVK(context);
    EXPECT_TRUE(
        pool.AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  }

  // Should reuse the batch of descriptor sets allocated above.
  std::shared_ptr<DescriptorPoolVK> pool =
      context->GetDescriptorPoolRecycler()->GetDescriptorPool();
  for (size_t i = 0u; i < DescriptorPoolVK::kDescriptorSetBatchSize; ++i) {
    EXPECT_TRUE(
        pool->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  }

  std::shared_ptr<std::vector<std::string>> called =
      GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkAllocateDescriptorSets"),
      1);

  // Exhausting the first batch allocates a second batch.
  EXPECT_TRUE(
      pool->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkAllocateDescriptorSets"),
      2);
  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest, PrewarmAsyncPopulatesRecycledPools) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();
  context->GetDescriptorPoolRecycler()->PrewarmAsync(/*count=*/2u);
  // Drain the concurrent worker loop by shutting down, or wait until two pools
  // are created. Poll briefly since PrewarmAsync runs on the worker loop.
  std::shared_ptr<DescriptorPoolVK> pool1;
  std::shared_ptr<DescriptorPoolVK> pool2;
  for (int attempt = 0; attempt < 200; ++attempt) {
    auto called = GetMockVulkanFunctions(context->GetDevice());
    if (std::count(called->begin(), called->end(), "vkCreateDescriptorPool") >=
        2) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  pool1 = context->GetDescriptorPoolRecycler()->GetDescriptorPool();
  pool2 = context->GetDescriptorPoolRecycler()->GetDescriptorPool();
  EXPECT_TRUE(
      pool1->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  EXPECT_TRUE(
      pool2->AllocateDescriptorSets({}, /*pipeline_key=*/0, *context).ok());
  auto called = GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(
      std::count(called->begin(), called->end(), "vkCreateDescriptorPool"), 2u);
  pool1.reset();
  pool2.reset();
  context->Shutdown();
}

TEST(DescriptorPoolRecyclerVKTest,
     PrewarmAsyncDoesNotSelfJoinOnImmediateContextDestruction) {
  for (int iter = 0; iter < 8; ++iter) {
    auto context = MockVulkanContextBuilder().Build();
    context->GetDescriptorPoolRecycler()->PrewarmAsync(/*count=*/2u);
    // Drop the last ContextVK reference immediately without Shutdown(): the
    // worker task must hold only DeviceHolderVK, never a strong ContextVK.
    context.reset();
  }
}

}  // namespace testing
}  // namespace impeller

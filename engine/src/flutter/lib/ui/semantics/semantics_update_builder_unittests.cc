// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/semantics/semantics_update_builder.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "flutter/fml/closure.h"
#include "flutter/shell/common/shell_test.h"

#include "gtest/gtest.h"

namespace flutter {
namespace testing {

using SemanticsUpdateBuilderTest = ShellTest;

TEST_F(SemanticsUpdateBuilderTest, CanHandleAttributedStrings) {
  auto message_latch = std::make_shared<fml::AutoResetWaitableEvent>();

  auto nativeSemanticsUpdate = [message_latch](Dart_NativeArguments args) {
    auto handle = Dart_GetNativeArgument(args, 0);
    intptr_t peer = 0;
    Dart_Handle result = Dart_GetNativeInstanceField(
        handle, tonic::DartWrappable::kPeerIndex, &peer);
    ASSERT_FALSE(Dart_IsError(result));
    SemanticsUpdate* update = reinterpret_cast<SemanticsUpdate*>(peer);
    SemanticsNodeUpdates nodes = update->takeNodes();
    ASSERT_EQ(nodes.size(), static_cast<size_t>(1));
    auto found = nodes.find(0);
    ASSERT_NE(found, nodes.end());
    SemanticsNode node = found->second;
    // Should match the updateNode in ui_test.dart.
    ASSERT_EQ(node.label, "label");
    ASSERT_EQ(node.labelAttributes.size(), static_cast<size_t>(1));
    ASSERT_EQ(node.labelAttributes[0]->start, 1);
    ASSERT_EQ(node.labelAttributes[0]->end, 2);
    ASSERT_EQ(node.labelAttributes[0]->type, StringAttributeType::kSpellOut);

    ASSERT_EQ(node.value, "value");
    ASSERT_EQ(node.valueAttributes.size(), static_cast<size_t>(1));
    ASSERT_EQ(node.valueAttributes[0]->start, 2);
    ASSERT_EQ(node.valueAttributes[0]->end, 3);
    ASSERT_EQ(node.valueAttributes[0]->type, StringAttributeType::kSpellOut);

    ASSERT_EQ(node.hint, "hint");
    ASSERT_EQ(node.hintAttributes.size(), static_cast<size_t>(1));
    ASSERT_EQ(node.hintAttributes[0]->start, 0);
    ASSERT_EQ(node.hintAttributes[0]->end, 1);
    ASSERT_EQ(node.hintAttributes[0]->type, StringAttributeType::kLocale);
    auto local_attribute =
        std::static_pointer_cast<LocaleStringAttribute>(node.hintAttributes[0]);
    ASSERT_EQ(local_attribute->locale, "en-MX");

    ASSERT_EQ(node.increasedValue, "increasedValue");
    ASSERT_EQ(node.increasedValueAttributes.size(), static_cast<size_t>(1));
    ASSERT_EQ(node.increasedValueAttributes[0]->start, 4);
    ASSERT_EQ(node.increasedValueAttributes[0]->end, 5);
    ASSERT_EQ(node.increasedValueAttributes[0]->type,
              StringAttributeType::kSpellOut);

    ASSERT_EQ(node.decreasedValue, "decreasedValue");
    ASSERT_EQ(node.decreasedValueAttributes.size(), static_cast<size_t>(1));
    ASSERT_EQ(node.decreasedValueAttributes[0]->start, 5);
    ASSERT_EQ(node.decreasedValueAttributes[0]->end, 6);
    ASSERT_EQ(node.decreasedValueAttributes[0]->type,
              StringAttributeType::kSpellOut);
    message_latch->Signal();
  };

  Settings settings = CreateSettingsForFixture();
  TaskRunners task_runners("test",                  // label
                           GetCurrentTaskRunner(),  // platform
                           CreateNewThread(),       // raster
                           CreateNewThread(),       // ui
                           CreateNewThread()        // io
  );

  AddNativeCallback("SemanticsUpdate",
                    CREATE_NATIVE_ENTRY(nativeSemanticsUpdate));

  std::unique_ptr<Shell> shell = CreateShell(settings, task_runners);

  ASSERT_TRUE(shell->IsSetup());
  auto configuration = RunConfiguration::InferFromSettings(settings);
  configuration.SetEntrypoint("sendSemanticsUpdate");

  shell->RunEngine(std::move(configuration), [](auto result) {
    ASSERT_EQ(result, Engine::RunStatus::Success);
  });

  message_latch->Wait();
  DestroyShell(std::move(shell), task_runners);
}

TEST_F(SemanticsUpdateBuilderTest, CanHandleSemanticsRole) {
  auto message_latch = std::make_shared<fml::AutoResetWaitableEvent>();

  auto nativeSemanticsUpdate = [message_latch](Dart_NativeArguments args) {
    auto handle = Dart_GetNativeArgument(args, 0);
    intptr_t peer = 0;
    Dart_Handle result = Dart_GetNativeInstanceField(
        handle, tonic::DartWrappable::kPeerIndex, &peer);
    ASSERT_FALSE(Dart_IsError(result));
    SemanticsUpdate* update = reinterpret_cast<SemanticsUpdate*>(peer);
    SemanticsNodeUpdates nodes = update->takeNodes();
    auto found = nodes.find(0);
    ASSERT_NE(found, nodes.end());
    SemanticsNode node = found->second;
    // Should match the updateNode in ui_test.dart.
    ASSERT_EQ(node.role, SemanticsRole::kTab);
    message_latch->Signal();
  };

  Settings settings = CreateSettingsForFixture();
  TaskRunners task_runners("test",                  // label
                           GetCurrentTaskRunner(),  // platform
                           CreateNewThread(),       // raster
                           CreateNewThread(),       // ui
                           CreateNewThread()        // io
  );

  AddNativeCallback("SemanticsUpdate",
                    CREATE_NATIVE_ENTRY(nativeSemanticsUpdate));

  std::unique_ptr<Shell> shell = CreateShell(settings, task_runners);

  ASSERT_TRUE(shell->IsSetup());
  auto configuration = RunConfiguration::InferFromSettings(settings);
  configuration.SetEntrypoint("sendSemanticsUpdateWithRole");

  shell->RunEngine(std::move(configuration), [](Engine::RunStatus result) {
    ASSERT_EQ(result, Engine::RunStatus::Success);
  });

  message_latch->Wait();
  DestroyShell(std::move(shell), task_runners);
}

TEST_F(SemanticsUpdateBuilderTest, CanHandleSemanticsLocale) {
  auto message_latch = std::make_shared<fml::AutoResetWaitableEvent>();

  auto nativeSemanticsUpdate = [message_latch](Dart_NativeArguments args) {
    auto handle = Dart_GetNativeArgument(args, 0);
    intptr_t peer = 0;
    Dart_Handle result = Dart_GetNativeInstanceField(
        handle, tonic::DartWrappable::kPeerIndex, &peer);
    ASSERT_FALSE(Dart_IsError(result));
    SemanticsUpdate* update = reinterpret_cast<SemanticsUpdate*>(peer);
    SemanticsNodeUpdates nodes = update->takeNodes();
    ASSERT_EQ(nodes.size(), static_cast<size_t>(1));
    auto found = nodes.find(0);
    ASSERT_NE(found, nodes.end());
    SemanticsNode node = found->second;
    // Should match the updateNode in ui_test.dart.
    ASSERT_EQ(node.locale, "es-MX");
    message_latch->Signal();
  };

  Settings settings = CreateSettingsForFixture();
  TaskRunners task_runners("test",                  // label
                           GetCurrentTaskRunner(),  // platform
                           CreateNewThread(),       // raster
                           CreateNewThread(),       // ui
                           CreateNewThread()        // io
  );

  AddNativeCallback("SemanticsUpdate",
                    CREATE_NATIVE_ENTRY(nativeSemanticsUpdate));

  std::unique_ptr<Shell> shell = CreateShell(settings, task_runners);

  ASSERT_TRUE(shell->IsSetup());
  auto configuration = RunConfiguration::InferFromSettings(settings);
  configuration.SetEntrypoint("sendSemanticsUpdateWithLocale");

  shell->RunEngine(std::move(configuration), [](Engine::RunStatus result) {
    ASSERT_EQ(result, Engine::RunStatus::Success);
  });

  message_latch->Wait();
  DestroyShell(std::move(shell), task_runners);
}

TEST_F(SemanticsUpdateBuilderTest, CanSetIsLink) {
  auto message_latch = std::make_shared<fml::AutoResetWaitableEvent>();

  auto nativeSemanticsUpdate = [message_latch](Dart_NativeArguments args) {
    auto handle = Dart_GetNativeArgument(args, 0);
    intptr_t peer = 0;
    Dart_Handle result = Dart_GetNativeInstanceField(
        handle, tonic::DartWrappable::kPeerIndex, &peer);
    ASSERT_FALSE(Dart_IsError(result));
    SemanticsUpdate* update = reinterpret_cast<SemanticsUpdate*>(peer);
    SemanticsNodeUpdates nodes = update->takeNodes();
    ASSERT_EQ(nodes.size(), static_cast<size_t>(1));
    auto found = nodes.find(0);
    ASSERT_NE(found, nodes.end());
    SemanticsNode node = found->second;
    // Should match the updateNode in ui_test.dart.
    ASSERT_TRUE(node.flags.isLink);
    message_latch->Signal();
  };

  Settings settings = CreateSettingsForFixture();
  TaskRunners task_runners("test",                  // label
                           GetCurrentTaskRunner(),  // platform
                           CreateNewThread(),       // raster
                           CreateNewThread(),       // ui
                           CreateNewThread()        // io
  );

  AddNativeCallback("SemanticsUpdate",
                    CREATE_NATIVE_ENTRY(nativeSemanticsUpdate));

  std::unique_ptr<Shell> shell = CreateShell(settings, task_runners);

  ASSERT_TRUE(shell->IsSetup());
  auto configuration = RunConfiguration::InferFromSettings(settings);
  configuration.SetEntrypoint("sendSemanticsUpdateWithIsLink");

  shell->RunEngine(std::move(configuration), [](Engine::RunStatus result) {
    ASSERT_EQ(result, Engine::RunStatus::Success);
  });

  message_latch->Wait();
  DestroyShell(std::move(shell), task_runners);
}

TEST_F(SemanticsUpdateBuilderTest, CanHandleSemanticsIndexInParent) {
  struct ObservedUpdate {
    std::mutex mutex;
    bool callback_invoked = false;
    bool run_failed = false;
    std::string dart_error;
    size_t node_count = 0;
    std::optional<int32_t> index0;
    std::optional<int32_t> row_count0;
    std::optional<int32_t> col_count0;
    std::optional<int32_t> index1;
    std::optional<int32_t> row_count1;
    std::optional<int32_t> col_count1;
  };

  auto message_latch = std::make_shared<fml::AutoResetWaitableEvent>();
  auto observed = std::make_shared<ObservedUpdate>();

  auto nativeSemanticsUpdate = [message_latch,
                                observed](Dart_NativeArguments args) {
    fml::ScopedCleanupClosure signal(
        [message_latch]() { message_latch->Signal(); });
    auto handle = Dart_GetNativeArgument(args, 0);
    intptr_t peer = 0;
    Dart_Handle result = Dart_GetNativeInstanceField(
        handle, tonic::DartWrappable::kPeerIndex, &peer);
    std::scoped_lock lock(observed->mutex);
    observed->callback_invoked = true;
    if (Dart_IsError(result)) {
      observed->dart_error = Dart_GetError(result);
      return;
    }
    SemanticsUpdate* update = reinterpret_cast<SemanticsUpdate*>(peer);
    SemanticsNodeUpdates nodes = update->takeNodes();
    observed->node_count = nodes.size();
    if (auto found0 = nodes.find(0); found0 != nodes.end()) {
      observed->index0 = found0->second.indexInParent;
      observed->row_count0 = found0->second.tableRowCount;
      observed->col_count0 = found0->second.tableColumnCount;
    }
    if (auto found1 = nodes.find(1); found1 != nodes.end()) {
      observed->index1 = found1->second.indexInParent;
      observed->row_count1 = found1->second.tableRowCount;
      observed->col_count1 = found1->second.tableColumnCount;
    }
  };

  Settings settings = CreateSettingsForFixture();
  TaskRunners task_runners("test",                  // label
                           GetCurrentTaskRunner(),  // platform
                           CreateNewThread(),       // raster
                           CreateNewThread(),       // ui
                           CreateNewThread()        // io
  );

  AddNativeCallback("SemanticsUpdate",
                    CREATE_NATIVE_ENTRY(nativeSemanticsUpdate));

  std::unique_ptr<Shell> shell = CreateShell(settings, task_runners);

  ASSERT_TRUE(shell->IsSetup());
  auto configuration = RunConfiguration::InferFromSettings(settings);
  configuration.SetEntrypoint("sendSemanticsUpdateWithIndexInParent");

  shell->RunEngine(std::move(configuration),
                   [message_latch, observed](Engine::RunStatus status) {
                     if (status != Engine::RunStatus::Success) {
                       std::scoped_lock lock(observed->mutex);
                       observed->run_failed = true;
                       message_latch->Signal();
                     }
                   });

  const bool timed_out =
      message_latch->WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
  DestroyShell(std::move(shell), task_runners);

  std::scoped_lock lock(observed->mutex);
  EXPECT_FALSE(timed_out);
  EXPECT_FALSE(observed->run_failed);
  ASSERT_TRUE(observed->callback_invoked);
  EXPECT_TRUE(observed->dart_error.empty()) << observed->dart_error;
  EXPECT_EQ(observed->node_count, static_cast<size_t>(2));
  EXPECT_EQ(observed->index0, -1);
  EXPECT_EQ(observed->row_count0, -1);
  EXPECT_EQ(observed->col_count0, -1);
  EXPECT_EQ(observed->index1, 4);
  EXPECT_EQ(observed->row_count1, 3);
  EXPECT_EQ(observed->col_count1, 2);
}

}  // namespace testing
}  // namespace flutter

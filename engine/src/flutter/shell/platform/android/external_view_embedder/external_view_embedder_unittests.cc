// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder.h"
#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"

#include "flutter/flow/embedded_views.h"
#include "flutter/flow/surface.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/raster_thread_merger.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/thread.h"
#include "flutter/shell/common/thread_host.h"
#include "flutter/shell/platform/android/jni/jni_mock.h"
#include "flutter/shell/platform/android/surface/android_surface.h"
#include "flutter/shell/platform/android/surface/android_surface_mock.h"
#include "flutter/testing/post_task_sync.h"
#include "flutter/testing/testing.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/gpu/ganesh/GrDirectContext.h"

namespace flutter {
namespace testing {

using ::testing::_;
using ::testing::ByMove;
using ::testing::InSequence;
using ::testing::Return;

constexpr int64_t kImplicitViewId = 0;

class TestAndroidSurfaceFactory : public AndroidSurfaceFactory {
 public:
  using TestSurfaceProducer =
      std::function<std::unique_ptr<AndroidSurface>(void)>;
  explicit TestAndroidSurfaceFactory(TestSurfaceProducer&& surface_producer) {
    surface_producer_ = surface_producer;
  }

  ~TestAndroidSurfaceFactory() override = default;

  std::unique_ptr<AndroidSurface> CreateSurface() override {
    return surface_producer_();
  }

 private:
  TestSurfaceProducer surface_producer_;
};

class SurfaceMock : public Surface {
 public:
  MOCK_METHOD(bool, IsValid, (), (override));

  MOCK_METHOD(std::unique_ptr<SurfaceFrame>,
              AcquireFrame,
              (const DlISize& size),
              (override));

  MOCK_METHOD(DlMatrix, GetRootTransformation, (), (const, override));

  MOCK_METHOD(GrDirectContext*, GetContext, (), (override));

  MOCK_METHOD(std::unique_ptr<GLContextResult>,
              MakeRenderContextCurrent,
              (),
              (override));
};

fml::RefPtr<fml::RasterThreadMerger> GetThreadMergerFromPlatformThread(
    fml::Thread* rasterizer_thread = nullptr) {
  // Assume the current thread is the platform thread.
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto platform_queue_id = fml::MessageLoop::GetCurrentTaskQueueId();

  if (!rasterizer_thread) {
    return fml::MakeRefCounted<fml::RasterThreadMerger>(platform_queue_id,
                                                        platform_queue_id);
  }
  auto rasterizer_queue_id =
      rasterizer_thread->GetTaskRunner()->GetTaskQueueId();
  return fml::MakeRefCounted<fml::RasterThreadMerger>(platform_queue_id,
                                                      rasterizer_queue_id);
}

fml::RefPtr<fml::RasterThreadMerger> GetThreadMergerFromRasterThread(
    fml::Thread* platform_thread) {
  auto platform_queue_id = platform_thread->GetTaskRunner()->GetTaskQueueId();

  // Assume the current thread is the raster thread.
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto rasterizer_queue_id = fml::MessageLoop::GetCurrentTaskQueueId();

  return fml::MakeRefCounted<fml::RasterThreadMerger>(platform_queue_id,
                                                      rasterizer_queue_id);
}

TaskRunners GetTaskRunnersForFixture() {
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto& loop = fml::MessageLoop::GetCurrent();
  return {
      "test",
      loop.GetTaskRunner(),  // platform
      loop.GetTaskRunner(),  // raster
      loop.GetTaskRunner(),  // ui
      loop.GetTaskRunner()   // io
  };
}

// Drives the asynchronous classic HC entry transition (1st PV frame ->
// FlutterViewConvertToImageView on the platform loop) so subsequent frames in
// single-threaded tests enter steady-state HC composition.
void EnterHybridCompositionSingleThreaded(
    AndroidExternalViewEmbedder* embedder,
    const std::shared_ptr<JNIMock>& jni_mock,
    const DlISize& frame_size,
    double device_pixel_ratio = 1.0) {
  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView())
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(frame_size, device_pixel_ratio);
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>());
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto entry_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(frame_size.width, frame_size.height), framebuffer_info,
      [](const SurfaceFrame&, DlCanvas*) { return true; },
      [](const SurfaceFrame&) { return true; }, frame_size);
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              std::move(entry_frame));
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());
}

TEST(AndroidExternalViewEmbedder, CompositeEmbeddedView) {
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, nullptr, nullptr, GetTaskRunnersForFixture());

  ASSERT_EQ(nullptr, embedder->CompositeEmbeddedView(0));
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>());
  ASSERT_NE(nullptr, embedder->CompositeEmbeddedView(0));

  ASSERT_EQ(nullptr, embedder->CompositeEmbeddedView(1));
  embedder->PrerollCompositeEmbeddedView(
      1, std::make_unique<EmbeddedViewParams>());
  ASSERT_NE(nullptr, embedder->CompositeEmbeddedView(1));
}

TEST(AndroidExternalViewEmbedder, CancelFrame) {
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, nullptr, nullptr, GetTaskRunnersForFixture());

  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>());
  embedder->CancelFrame();

  ASSERT_EQ(embedder->CompositeEmbeddedView(0), nullptr);
}

TEST(AndroidExternalViewEmbedder, PostPrerollActionDoesNotMergeThreads) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  fml::Thread rasterizer_thread("rasterizer");
  auto raster_thread_merger =
      GetThreadMergerFromPlatformThread(&rasterizer_thread);
  ASSERT_FALSE(raster_thread_merger->IsMerged());

  embedder->BeginFrame(nullptr, raster_thread_merger);
  embedder->PrepareFlutterView(DlISize(10, 20), 1.0);

  // Push a platform view.
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>());

  EXPECT_EQ(PostPrerollResult::kSuccess,
            embedder->PostPrerollAction(raster_thread_merger));
  EXPECT_EQ(PostPrerollResult::kSuccess, embedder->PostPrerollAction(nullptr));
  embedder->EndFrame(/*should_resubmit_frame=*/false, raster_thread_merger);

  ASSERT_FALSE(raster_thread_merger->IsMerged());
}

TEST(AndroidExternalViewEmbedder, PlatformViewRect) {
  auto jni_mock = std::make_shared<JNIMock>();

  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(DlISize(100, 100), 1.5);

  MutatorsStack stack;
  DlMatrix matrix;
  // The framework always push a scale matrix based on the screen ratio.
  matrix = matrix * DlMatrix::MakeScale({1.5, 1.5, 1});
  matrix = matrix * DlMatrix::MakeTranslation({10, 20});
  auto view_params =
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(30, 40), stack);

  auto view_id = 0;
  embedder->PrerollCompositeEmbeddedView(view_id, std::move(view_params));
  ASSERT_EQ(DlRect::MakeXYWH(15, 30, 45, 60), embedder->GetViewRect(view_id));
}

TEST(AndroidExternalViewEmbedder, PlatformViewRectChangedParams) {
  auto jni_mock = std::make_shared<JNIMock>();

  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(DlISize(100, 100), 1.5);

  auto view_id = 0;

  MutatorsStack stack1;
  DlMatrix matrix1;
  // The framework always push a scale matrix based on the screen ratio.
  matrix1 =
      DlMatrix::MakeScale({1.5, 1.5, 1}) * DlMatrix::MakeTranslation({10, 20});
  auto view_params_1 =
      std::make_unique<EmbeddedViewParams>(matrix1, DlSize(30, 40), stack1);

  embedder->PrerollCompositeEmbeddedView(view_id, std::move(view_params_1));

  MutatorsStack stack2;
  DlMatrix matrix2;
  // The framework always push a scale matrix based on the screen ratio.
  matrix2 = matrix2 * DlMatrix::MakeScale({1.5, 1.5, 1});
  matrix2 = matrix2 * DlMatrix::MakeTranslation({50, 60});
  auto view_params_2 =
      std::make_unique<EmbeddedViewParams>(matrix2, DlSize(70, 80), stack2);

  embedder->PrerollCompositeEmbeddedView(view_id, std::move(view_params_2));

  ASSERT_EQ(DlRect::MakeXYWH(75, 90, 105, 120), embedder->GetViewRect(view_id));
}

// Regression test for https://github.com/flutter/flutter/issues/189834.
//
// A platform view that exactly covers the screen must be laid out at the full
// physical size of the screen. The logical size the framework computes is
// `physical / dpr` narrowed to a float, so multiplying it back out lands a hair
// *under* the physical size. Truncating that (rather than rounding) shaves a
// pixel off of the right and bottom edges, and the Flutter content behind the
// platform view shows through as a thin line.
TEST(AndroidExternalViewEmbedder, PlatformViewSizeIsRoundedNotTruncated) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  // A 1080x2400 screen at the device pixel ratio of, say, a Pixel 6.
  constexpr double kDevicePixelRatio = 2.625;
  const auto frame_size = DlISize(1080, 2400);

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       kDevicePixelRatio);

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(frame_size, kDevicePixelRatio);

  // The framework sizes the view in logical pixels, which is narrowed to a
  // float on the way in: 411.42856f * 2.625 == 1079.9999656677246, and
  // 914.28571f * 2.625 == 2399.9999771118164.
  const auto size_points =
      DlSize(static_cast<DlScalar>(frame_size.width / kDevicePixelRatio),
             static_cast<DlScalar>(frame_size.height / kDevicePixelRatio));
  MutatorsStack stack;
  const DlMatrix scale =
      DlMatrix::MakeScale({kDevicePixelRatio, kDevicePixelRatio, 1});
  stack.PushTransform(scale);
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>(scale, size_points, stack));

  // Both the bounding rect and the size of the view itself cover the whole
  // screen; neither is 1079x2399.
  {
    InSequence sequence;
    EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(0, 0, 0, 1080, 2400,
                                                            1080, 2400, stack));
    EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
  }

  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(1080, 2400), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/frame_size);
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              std::move(surface_frame));
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
}

TEST(AndroidExternalViewEmbedder, SubmitFlutterView) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);

  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size, framebuffer_info]() {
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));
        auto surface_frame_2 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .Times(2 /* frames */)
            .WillOnce(Return(ByMove(std::move(surface_frame_1))))
            .WillOnce(Return(ByMove(std::move(surface_frame_2))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));

        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        EXPECT_CALL(*android_surface_mock, SetNativeWindow(window, _));

        return android_surface_mock;
      });
  int scheduled_frames = 0;
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture(),
      [&scheduled_frames]() { ++scheduled_frames; });

  // ------------------ First frame (no platform views) ------------------ //
  {
    auto did_submit_frame = false;
    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [&did_submit_frame](const SurfaceFrame& surface_frame,
                            DlCanvas* canvas) mutable {
          if (canvas != nullptr) {
            did_submit_frame = true;
          }
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; },
        /*frame_size=*/DlISize(800, 600));

    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    // Submits frame if no Android view in the current frame.
    EXPECT_TRUE(did_submit_frame);
    ASSERT_EQ(PostPrerollResult::kSuccess,
              embedder->PostPrerollAction(nullptr));
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  }

  // ------------------ Second frame (HC entry transition) ------------------ //
  {
    EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(1000, 1000));
    EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView())
        .WillOnce(Return(true));
    embedder->BeginFrame(nullptr, nullptr);
    embedder->PrepareFlutterView(frame_size, 1.5);

    MutatorsStack stack1;
    DlMatrix scale = DlMatrix::MakeScale({1.5, 1.5, 1});
    DlMatrix trans = DlMatrix::MakeTranslation({100, 100});
    DlMatrix matrix1 = scale * trans;
    stack1.PushTransform(scale);
    stack1.PushTransform(trans);
    auto view_params_1 =
        std::make_unique<EmbeddedViewParams>(matrix1, DlSize(200, 200), stack1);
    embedder->PrerollCompositeEmbeddedView(0, std::move(view_params_1));

    auto did_submit_frame = false;
    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [&did_submit_frame](const SurfaceFrame& surface_frame,
                            DlCanvas* canvas) mutable {
          if (canvas != nullptr) {
            did_submit_frame = true;
          }
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; },
        /*frame_size=*/DlISize(800, 600));

    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    // Entry frame submits the acquired root SurfaceFrame (balancing Vulkan
    // swapchain acquisition) and triggers async HC conversion + follow-up frame
    // scheduling.
    EXPECT_TRUE(did_submit_frame);
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
    fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
    EXPECT_EQ(scheduled_frames, 1);
    ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());
  }

  // ------------------ Third frame (steady state, allocates overlay) ------- //
  {
    embedder->BeginFrame(nullptr, nullptr);
    embedder->PrepareFlutterView(frame_size, 1.5);

    // Add an Android view.
    MutatorsStack stack1;
    DlMatrix scale = DlMatrix::MakeScale({1.5, 1.5, 1});
    DlMatrix trans = DlMatrix::MakeTranslation({100, 100});
    DlMatrix matrix1 = scale * trans;
    stack1.PushTransform(scale);
    stack1.PushTransform(trans);
    // TODO(egarciad): Investigate why Flow applies the device pixel ratio to
    // the offsetPixels, but not the sizePoints.
    auto view_params_1 =
        std::make_unique<EmbeddedViewParams>(matrix1, DlSize(200, 200), stack1);

    embedder->PrerollCompositeEmbeddedView(0, std::move(view_params_1));
    // This is the recording canvas flow writes to.
    auto canvas_1 = embedder->CompositeEmbeddedView(0);

    DlPaint rect_paint;
    rect_paint.setColor(DlColor::kCyan());
    rect_paint.setDrawStyle(DlDrawStyle::kFill);

    // This simulates Flutter UI that doesn't intersect with the Android view.
    canvas_1->DrawRect(DlRect::MakeXYWH(0, 0, 50, 50), rect_paint);
    // This simulates Flutter UI that intersects with the Android view.
    canvas_1->DrawRect(DlRect::MakeXYWH(50, 50, 200, 200), rect_paint);
    canvas_1->DrawRect(DlRect::MakeXYWH(150, 150, 100, 100), rect_paint);

    // Create a new overlay surface during SubmitFlutterView, then batch all
    // display calls in EndFrame.
    EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
        .WillOnce(Return(
            ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
                0, window))));
    {
      InSequence sequence;
      EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
      EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(
                                 0, 150, 150, 300, 300, 300, 300, stack1));
      EXPECT_CALL(*jni_mock,
                  FlutterViewDisplayOverlaySurface(0, 150, 150, 100, 100));
      EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
    }

    auto did_submit_frame = false;
    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [&did_submit_frame](const SurfaceFrame& surface_frame,
                            DlCanvas* canvas) mutable {
          if (canvas != nullptr) {
            did_submit_frame = true;
          }
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; },
        /*frame_size=*/DlISize(800, 600));

    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    EXPECT_TRUE(did_submit_frame);
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  }

  // ------------------ Fourth frame (steady state, recycles overlay) ------- //
  {
    embedder->BeginFrame(nullptr, nullptr);
    embedder->PrepareFlutterView(frame_size, 1.5);

    MutatorsStack stack1;
    DlMatrix scale = DlMatrix::MakeScale({1.5, 1.5, 1});
    DlMatrix trans = DlMatrix::MakeTranslation({100, 100});
    DlMatrix matrix1 = scale * trans;
    stack1.PushTransform(scale);
    stack1.PushTransform(trans);
    auto view_params_1 =
        std::make_unique<EmbeddedViewParams>(matrix1, DlSize(200, 200), stack1);

    embedder->PrerollCompositeEmbeddedView(0, std::move(view_params_1));
    auto canvas_1 = embedder->CompositeEmbeddedView(0);

    DlPaint rect_paint;
    rect_paint.setColor(DlColor::kCyan());
    rect_paint.setDrawStyle(DlDrawStyle::kFill);

    canvas_1->DrawRect(DlRect::MakeXYWH(0, 0, 50, 50), rect_paint);
    canvas_1->DrawRect(DlRect::MakeXYWH(50, 50, 200, 200), rect_paint);
    canvas_1->DrawRect(DlRect::MakeXYWH(150, 150, 100, 100), rect_paint);

    // Don't create a new overlay surface since it's recycled from the previous
    // frame.
    EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface()).Times(0);
    {
      InSequence sequence;
      EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
      EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(
                                 0, 150, 150, 300, 300, 300, 300, stack1));
      EXPECT_CALL(*jni_mock,
                  FlutterViewDisplayOverlaySurface(0, 150, 150, 100, 100));
      EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
    }

    auto did_submit_frame = false;
    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [&did_submit_frame](const SurfaceFrame& surface_frame,
                            DlCanvas* canvas) mutable {
          if (canvas != nullptr) {
            did_submit_frame = true;
          }
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; },
        /*frame_size=*/DlISize(800, 600));
    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    EXPECT_TRUE(did_submit_frame);
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  }

  // ------------------ Fifth frame (0 PVs -> async HC exit) ---------------- //
  {
    EXPECT_CALL(*jni_mock, FlutterViewRevertImageView()).Times(1);
    embedder->PrepareFlutterView(frame_size, 1.5);
    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [](const SurfaceFrame&, DlCanvas*) { return true; },
        [](const SurfaceFrame&) { return true; },
        /*frame_size=*/DlISize(800, 600));
    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
    fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
  }
}

TEST(AndroidExternalViewEmbedder, OverlayCoverTwoPlatformViews) {
  // In this test we will simulate two Android views appearing on the screen
  // with a rect intersecting both of them

  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);

  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size, framebuffer_info]() {
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .Times(1 /* frames */)
            .WillOnce(Return(ByMove(std::move(surface_frame_1))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));

        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        EXPECT_CALL(*android_surface_mock, SetNativeWindow(window, _));
        return android_surface_mock;
      });
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture());

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       1.5);

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(frame_size, 1.5);

  MutatorsStack stack0;
  MutatorsStack stack1;
  {
    // Add first Android view.
    DlMatrix matrix = DlMatrix::MakeTranslation({100, 100});
    embedder->PrerollCompositeEmbeddedView(
        0,
        std::make_unique<EmbeddedViewParams>(matrix, DlSize(100, 100), stack0));
  }

  {
    // Add second Android view.
    DlMatrix matrix = DlMatrix::MakeTranslation({300, 100});
    embedder->PrerollCompositeEmbeddedView(
        1,
        std::make_unique<EmbeddedViewParams>(matrix, DlSize(100, 100), stack1));
  }
  auto rect_paint = DlPaint();
  rect_paint.setColor(DlColor::kCyan());
  rect_paint.setDrawStyle(DlDrawStyle::kFill);

  // This simulates Flutter UI that intersects with the two Android views.
  // Since we will compute the intersection for each android view in turn, and
  // finally merge The final size of the overlay will be smaller than the
  // width and height of the rect.
  embedder->CompositeEmbeddedView(1)->DrawRect(
      DlRect::MakeXYWH(150, 50, 200, 200), rect_paint);

  EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
      .WillRepeatedly([&]() {
        return std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
            1, window);
      });

  {
    InSequence sequence;
    EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(
                               0, 100, 100, 100, 100, 150, 150, stack0));
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(
                               1, 300, 100, 100, 100, 150, 150, stack1));
    EXPECT_CALL(*jni_mock,
                FlutterViewDisplayOverlaySurface(1, 150, 100, 200, 100))
        .Times(1);
    EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
  }

  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(1000, 1000), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) mutable {
        return true;
      },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/DlISize(800, 600));

  embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                              std::move(surface_frame));
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
}

TEST(AndroidExternalViewEmbedder, SubmitFrameOverlayComposition) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);

  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size, framebuffer_info]() {
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .Times(1 /* frames */)
            .WillOnce(Return(ByMove(std::move(surface_frame_1))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));

        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        EXPECT_CALL(*android_surface_mock, SetNativeWindow(window, _));
        return android_surface_mock;
      });
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture());

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       1.5);

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(frame_size, 1.5);

  MutatorsStack stack0;
  stack0.PushTransform(DlMatrix::MakeTranslation({0, 0}));
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(200, 200),
                                              stack0));

  auto rect_paint = DlPaint();
  rect_paint.setColor(DlColor::kCyan());
  rect_paint.setDrawStyle(DlDrawStyle::kFill);

  // This simulates Flutter UI that intersects with the first Android view.
  embedder->CompositeEmbeddedView(0)->DrawRect(
      DlRect::MakeXYWH(25, 25, 80, 150), rect_paint);

  MutatorsStack stack1;
  stack1.PushTransform(DlMatrix::MakeTranslation({0, 100}));
  embedder->PrerollCompositeEmbeddedView(
      1, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(100, 100),
                                              stack1));

  // This simulates Flutter UI that intersects with the first and second Android
  // views.
  embedder->CompositeEmbeddedView(1)->DrawRect(DlRect::MakeXYWH(25, 25, 80, 50),
                                               rect_paint);

  embedder->CompositeEmbeddedView(1)->DrawRect(
      DlRect::MakeXYWH(75, 75, 30, 100), rect_paint);

  EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
      .WillRepeatedly([&]() {
        return std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
            1, window);
      });

  // Verify Z-order: PV0 -> Overlay0 -> PV1 -> Overlay1 inside the single
  // batched hybrid composition frame commit.
  {
    InSequence sequence;
    EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(0, 0, 0, 200, 200,
                                                            300, 300, stack0));
    EXPECT_CALL(*jni_mock, FlutterViewDisplayOverlaySurface(1, 25, 25, 80, 150))
        .Times(1);
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(1, 0, 0, 100, 100,
                                                            150, 150, stack1));
    EXPECT_CALL(*jni_mock, FlutterViewDisplayOverlaySurface(1, 25, 25, 80, 150))
        .Times(1);
    EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
  }

  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(1000, 1000), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) mutable {
        return true;
      },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/DlISize(800, 600));

  embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                              std::move(surface_frame));
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
}

TEST(AndroidExternalViewEmbedder, SubmitFramePlatformViewWithoutAnyOverlay) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);

  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size, framebuffer_info]() {
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .Times(1 /* frames */)
            .WillOnce(Return(ByMove(std::move(surface_frame_1))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));

        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        EXPECT_CALL(*android_surface_mock, SetNativeWindow(window, _));
        return android_surface_mock;
      });
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture());

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       1.5);

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(frame_size, 1.5);

  MutatorsStack stack;
  stack.PushTransform(DlMatrix::MakeTranslation({0, 0}));
  embedder->PrerollCompositeEmbeddedView(
      0, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(200, 200),
                                              stack));

  EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface()).Times(0);
  {
    InSequence sequence;
    EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(0, 0, 0, 200, 200,
                                                            300, 300, stack));
    EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());
  }

  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(1000, 1000), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) mutable {
        return true;
      },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/DlISize(800, 600));

  embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                              std::move(surface_frame));
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
}

TEST(AndroidExternalViewEmbedder, DoesNotCallLegacyBeginEndFrameJNI) {
  auto jni_mock = std::make_shared<JNIMock>();

  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(10, 20)).Times(1);
  EXPECT_CALL(*jni_mock, FlutterViewBeginFrame()).Times(0);
  EXPECT_CALL(*jni_mock, FlutterViewEndFrame()).Times(0);
  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(DlISize(10, 20), 1.0);
  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
}

TEST(AndroidExternalViewEmbedder, DestroyOverlayLayersOnSizeChange) {
  auto jni_mock = std::make_shared<JNIMock>();

  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size, framebuffer_info]() {
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .WillOnce(Return(ByMove(std::move(surface_frame_1))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));

        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        EXPECT_CALL(*android_surface_mock, SetNativeWindow(window, _));

        return android_surface_mock;
      });

  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture());

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       1.5);

  // ------------------ Steady-state frame ------------------ //
  {
    embedder->BeginFrame(nullptr, nullptr);
    embedder->PrepareFlutterView(frame_size, 1.5);

    MutatorsStack stack1;
    auto view_params_1 = std::make_unique<EmbeddedViewParams>(
        DlMatrix(), DlSize(200, 200), stack1);

    embedder->PrerollCompositeEmbeddedView(0, std::move(view_params_1));

    embedder->CompositeEmbeddedView(0)->DrawRect(
        DlRect::MakeXYWH(50, 50, 200, 200), DlPaint());

    EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
        .WillOnce(Return(
            ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
                0, window))));
    EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*jni_mock, FlutterViewOnDisplayPlatformView(0, 0, 0, 200, 200,
                                                            300, 300, stack1));
    EXPECT_CALL(*jni_mock,
                FlutterViewDisplayOverlaySurface(0, 50, 50, 150, 150));
    EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());

    auto surface_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(1000, 1000), framebuffer_info,
        [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; },
        /*frame_size=*/DlISize(800, 600));
    embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                                std::move(surface_frame));
    embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);
  }

  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(30, 40));
  EXPECT_CALL(*jni_mock, FlutterViewDestroyOverlaySurfaces());
  embedder->PrepareFlutterView(DlISize(30, 40), 1.0);
  fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());
}

TEST(AndroidExternalViewEmbedder, SupportsDynamicThreadMerging) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, GetTaskRunnersForFixture());
  ASSERT_FALSE(embedder->SupportsDynamicThreadMerging());
}

TEST(AndroidExternalViewEmbedder, Teardown) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  auto window = fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto gr_context = GrDirectContext::MakeMock(nullptr);
  auto frame_size = DlISize(1000, 1000);
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      [gr_context, window, frame_size]() {
        SurfaceFrame::FramebufferInfo framebuffer_info;
        auto surface_frame_1 = std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(1000, 1000), framebuffer_info,
            [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
              return true;
            },
            [](const SurfaceFrame& surface_frame) { return true; },
            /*frame_size=*/DlISize(800, 600));

        auto surface_mock = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
            .WillOnce(Return(ByMove(std::move(surface_frame_1))));

        auto android_surface_mock = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface_mock, IsValid()).WillOnce(Return(true));
        EXPECT_CALL(*android_surface_mock, CreateGPUSurface(gr_context.get()))
            .WillOnce(Return(ByMove(std::move(surface_mock))));

        return android_surface_mock;
      });

  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, GetTaskRunnersForFixture());

  EnterHybridCompositionSingleThreaded(embedder.get(), jni_mock, frame_size,
                                       1.5);

  embedder->BeginFrame(nullptr, nullptr);
  embedder->PrepareFlutterView(frame_size, 1.5);

  // Add an Android view.
  MutatorsStack stack;
  auto view_params =
      std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(200, 200), stack);

  embedder->PrerollCompositeEmbeddedView(0, std::move(view_params));

  // This simulates Flutter UI that intersects with the Android view.
  embedder->CompositeEmbeddedView(0)->DrawRect(
      DlRect::MakeXYWH(50, 50, 200, 200), DlPaint());

  // Create a new overlay surface.
  EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, window))));
  EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame());
  EXPECT_CALL(*jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _));
  EXPECT_CALL(*jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _));
  EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame());

  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(1000, 1000), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/DlISize(800, 600));
  embedder->SubmitFlutterView(kImplicitViewId, gr_context.get(), nullptr,
                              std::move(surface_frame));

  embedder->EndFrame(/*should_resubmit_frame=*/false, nullptr);

  EXPECT_CALL(*jni_mock, FlutterViewDestroyOverlaySurfaces());
  // Teardown.
  embedder->Teardown();
}

TEST(AndroidExternalViewEmbedder, MaybeResizeSurfaceView) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context = AndroidContext(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      android_context, jni_mock, nullptr, task_runners);

  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(100, 200));
  embedder->PrepareFlutterView(DlISize(100, 200), 1.0);

  fml::AutoResetWaitableEvent latch;
  fml::TaskRunner::RunNowOrPostTask(task_runners.GetPlatformTaskRunner(),
                                    [&latch]() { latch.Signal(); });
  latch.Wait();
}

TEST(AndroidExternalViewEmbedder, TeardownDoesNotCallJNIMethod) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, nullptr, GetTaskRunnersForFixture());

  EXPECT_CALL(*jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(0);
  embedder->Teardown();
}

namespace {

// Shared multi-thread harness for Hybrid Composition (HC) tests.
struct HcResizeTestFixture {
  // Initial and post-resize viewport dimensions in physical pixels.
  static constexpr int kInitialViewportPx = 1000;
  static constexpr int kResizedViewportPx = 800;
  // Logical platform view size and intersecting Flutter overlay rect.
  static constexpr DlScalar kPlatformViewLogicalSize = 200;
  static constexpr DlScalar kOverlayOriginLogical = 50;
  static constexpr DlScalar kOverlaySizeLogical = 200;
  // Physical view size (200 * 1.5 dpr) and clipped overlay size (200 - 50).
  static constexpr int kPhysicalViewSizePx = 300;
  static constexpr int kClippedOverlaySizePx = 150;
  static constexpr double kDevicePixelRatio = 1.5;
  static constexpr int64_t kTestPlatformViewId = 0;
  static constexpr int kFirstOverlayId = 0;
  static constexpr int kSecondOverlayId = 1;
  // Timeout used when checking that operations do not deadlock threads.
  static constexpr int64_t kDeadlockTimeoutSeconds = 10;

  const DlISize frame_size1{kInitialViewportPx, kInitialViewportPx};
  const DlISize frame_size2{kResizedViewportPx, kResizedViewportPx};
  SurfaceFrame::FramebufferInfo framebuffer_info;
  std::shared_ptr<JNIMock> jni_mock = std::make_shared<JNIMock>();
  std::shared_ptr<AndroidContext> android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host{"io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster};
  TaskRunners task_runners{"test", thread_host.platform_thread->GetTaskRunner(),
                           thread_host.raster_thread->GetTaskRunner(),
                           thread_host.ui_thread->GetTaskRunner(),
                           thread_host.io_thread->GetTaskRunner()};
  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  MutatorsStack stack;
  std::shared_ptr<TestAndroidSurfaceFactory> surface_factory;
  std::atomic<int> schedule_frame_count{0};
  std::unique_ptr<AndroidExternalViewEmbedder> embedder;

  HcResizeTestFixture() {
    auto info = framebuffer_info;
    surface_factory = std::make_shared<TestAndroidSurfaceFactory>([info]() {
      auto surface_mock = std::make_unique<SurfaceMock>();
      EXPECT_CALL(*surface_mock, AcquireFrame(_))
          .WillRepeatedly([info](const DlISize& size) {
            return std::make_unique<SurfaceFrame>(
                SkSurfaces::Null(size.width, size.height), info,
                [](const SurfaceFrame&, DlCanvas*) { return true; },
                [](const SurfaceFrame&) { return true; }, size);
          });
      auto android_surface = std::make_unique<AndroidSurfaceMock>();
      EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
      EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
          .WillRepeatedly(Return(true));
      EXPECT_CALL(*android_surface, CreateGPUSurface(_))
          .WillRepeatedly(Return(ByMove(std::move(surface_mock))));
      return android_surface;
    });
    embedder = std::make_unique<AndroidExternalViewEmbedder>(
        *android_context, jni_mock, surface_factory, task_runners,
        [this]() { schedule_frame_count.fetch_add(1); });
  }

  // Transitions the embedder into ready HC state by submitting one entry frame
  // on the raster thread and letting the platform thread run
  // FlutterViewConvertToImageView().
  void EnterHybridComposition(const DlISize& size) {
    EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(_, _))
        .Times(::testing::AnyNumber());
    EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView())
        .WillOnce(Return(true));
    PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
      embedder->PrepareFlutterView(size, kDevicePixelRatio);
      embedder->PrerollCompositeEmbeddedView(
          kTestPlatformViewId,
          std::make_unique<EmbeddedViewParams>(
              DlMatrix(),
              DlSize(kPlatformViewLogicalSize, kPlatformViewLogicalSize),
              stack));
      embedder->SubmitFlutterView(
          kImplicitViewId, nullptr, nullptr,
          std::make_unique<SurfaceFrame>(
              SkSurfaces::Null(size.width, size.height), framebuffer_info,
              [](const SurfaceFrame&, DlCanvas*) { return true; },
              [](const SurfaceFrame&) { return true; }, size));
      embedder->EndFrame(false, nullptr);
    });
    PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
    ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());
  }

  void DrawOverlayFrameOnRasterThread(const DlISize& size) {
    PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
      embedder->PrepareFlutterView(size, kDevicePixelRatio);
      embedder->PrerollCompositeEmbeddedView(
          kTestPlatformViewId,
          std::make_unique<EmbeddedViewParams>(
              DlMatrix(),
              DlSize(kPlatformViewLogicalSize, kPlatformViewLogicalSize),
              stack));
      embedder->CompositeEmbeddedView(kTestPlatformViewId)
          ->DrawRect(
              DlRect::MakeXYWH(kOverlayOriginLogical, kOverlayOriginLogical,
                               kOverlaySizeLogical, kOverlaySizeLogical),
              DlPaint());
      embedder->SubmitFlutterView(
          kImplicitViewId, nullptr, nullptr,
          std::make_unique<SurfaceFrame>(
              SkSurfaces::Null(size.width, size.height), framebuffer_info,
              [](const SurfaceFrame&, DlCanvas*) { return true; },
              [](const SurfaceFrame&) { return true; }, size));
      embedder->EndFrame(false, nullptr);
    });
    PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
  }
};

}  // namespace

// Regression test for a raster/platform thread deadlock with Hybrid
// Composition (HC).
//
// When the frame size changes (for example, on rotation) while the surface pool
// holds overlay layers, `PrepareFlutterView` runs on the raster thread and must
// release those layers without blocking on the platform thread, which may
// itself be waiting on the raster thread (e.g. `NotifySurfaceWindowChanged`).
TEST(AndroidExternalViewEmbedder, ResizeDoesNotBlockRasterOnPlatformThread) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);

  // The first active HC frame allocates overlay 0.
  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              HcResizeTestFixture::kFirstOverlayId, h.window))));
  {
    InSequence sequence;
    EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*h.jni_mock,
                FlutterViewOnDisplayPlatformView(
                    HcResizeTestFixture::kTestPlatformViewId, 0, 0,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPhysicalViewSizePx,
                    HcResizeTestFixture::kPhysicalViewSizePx, h.stack));
    EXPECT_CALL(*h.jni_mock, FlutterViewDisplayOverlaySurface(
                                 HcResizeTestFixture::kFirstOverlayId,
                                 HcResizeTestFixture::kOverlayOriginLogical,
                                 HcResizeTestFixture::kOverlayOriginLogical,
                                 HcResizeTestFixture::kClippedOverlaySizePx,
                                 HcResizeTestFixture::kClippedOverlaySizePx));
    EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame());
  }
  h.DrawOverlayFrameOnRasterThread(h.frame_size1);
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  // Occupy the platform thread, standing in for a platform thread that is
  // waiting for the raster thread.
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent release_platform;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_occupied.Signal();
    release_platform.Wait();
  });
  platform_occupied.Wait();

  // A frame-size change on the raster thread must not wait for the platform
  // thread.
  EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(0);
  fml::AutoResetWaitableEvent resize_done;
  h.task_runners.GetRasterTaskRunner()->PostTask([&]() {
    h.embedder->PrepareFlutterView(h.frame_size2,
                                   HcResizeTestFixture::kDevicePixelRatio);
    resize_done.Signal();
  });
  const bool timed_out =
      resize_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
          HcResizeTestFixture::kDeadlockTimeoutSeconds));
  if (timed_out) {
    release_platform.Signal();
    resize_done.Wait();
    PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
    ADD_FAILURE() << "PrepareFlutterView blocked the raster thread on the "
                     "platform thread";
  } else {
    ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

    // The overlay views of the old size are destroyed on the platform thread
    // once it is free.
    EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
        .Times(::testing::AnyNumber());
    EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);

    release_platform.Signal();
    PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  }
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  // The next frame with an overlay allocates a new overlay for the new size
  // without destroying again.
  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              HcResizeTestFixture::kSecondOverlayId, h.window))));
  {
    InSequence sequence;
    EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame());
    EXPECT_CALL(*h.jni_mock,
                FlutterViewOnDisplayPlatformView(
                    HcResizeTestFixture::kTestPlatformViewId, 0, 0,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPhysicalViewSizePx,
                    HcResizeTestFixture::kPhysicalViewSizePx, h.stack));
    EXPECT_CALL(*h.jni_mock, FlutterViewDisplayOverlaySurface(
                                 HcResizeTestFixture::kSecondOverlayId,
                                 HcResizeTestFixture::kOverlayOriginLogical,
                                 HcResizeTestFixture::kOverlayOriginLogical,
                                 HcResizeTestFixture::kClippedOverlaySizePx,
                                 HcResizeTestFixture::kClippedOverlaySizePx));
    EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame());
  }
  h.DrawOverlayFrameOnRasterThread(h.frame_size2);
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  // Teardown on the platform thread destroys the new overlay.
  EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(),
               [&]() { h.embedder->Teardown(); });
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     PendingResizeDestroyFlushedBeforeCreatingNewOverlay) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              HcResizeTestFixture::kFirstOverlayId, h.window))));
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewDisplayOverlaySurface(
                  HcResizeTestFixture::kFirstOverlayId, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);
  h.DrawOverlayFrameOnRasterThread(h.frame_size1);
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  {
    // When a resize queues an async destroy and the next frame creates a new
    // overlay while the platform thread is busy, the pending destroy must run
    // strictly before creating the replacement overlay and only once.
    InSequence sequence;
    EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);
    EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface())
        .WillOnce(Return(
            ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
                HcResizeTestFixture::kSecondOverlayId, h.window))));
    EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
    EXPECT_CALL(*h.jni_mock,
                FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
        .Times(1);
    EXPECT_CALL(*h.jni_mock,
                FlutterViewDisplayOverlaySurface(
                    HcResizeTestFixture::kSecondOverlayId, _, _, _, _))
        .Times(1);
    EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);
  }

  fml::AutoResetWaitableEvent platform_held;
  fml::ManualResetWaitableEvent release_platform;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_held.Signal();
    release_platform.WaitWithoutPreemption();
  });
  platform_held.Wait();

  // Run PrepareFlutterView(frame_size2) to queue the async destroy, then
  // immediately start submitting the resized overlay frame on the raster thread
  // while the platform thread is still occupied.
  fml::AutoResetWaitableEvent resize_prepared;
  fml::AutoResetWaitableEvent frame2_done;
  h.task_runners.GetRasterTaskRunner()->PostTask([&]() {
    h.embedder->PrepareFlutterView(h.frame_size2,
                                   HcResizeTestFixture::kDevicePixelRatio);
    resize_prepared.Signal();
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   DlPaint());
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size2.width, h.frame_size2.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size2));
    h.embedder->EndFrame(false, nullptr);
    frame2_done.Signal();
  });
  resize_prepared.Wait();
  release_platform.Signal();
  frame2_done.Wait();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(),
               [&]() { h.embedder->Teardown(); });
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder, TeardownDrainsPendingAsyncOverlayDestroy) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              HcResizeTestFixture::kFirstOverlayId, h.window))));
  EXPECT_CALL(*h.jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);
  h.DrawOverlayFrameOnRasterThread(h.frame_size1);
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  std::atomic<int> destroy_calls{0};
  ON_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces())
      .WillByDefault([&]() { destroy_calls.fetch_add(1); });
  EXPECT_CALL(*h.jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);

  int destroy_calls_upon_teardown_return = -1;
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), [&]() {
    // While the platform thread is in this Looper turn, 1.raster finishes
    // PrepareFlutterView(frame_size2) and queues its async destroy behind us.
    PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
      h.embedder->PrepareFlutterView(h.frame_size2,
                                     HcResizeTestFixture::kDevicePixelRatio);
    });
    h.embedder->Teardown();
    destroy_calls_upon_teardown_return = destroy_calls.load();
  });

  // Drain the queued platform task and verify no JNI call runs after Teardown.
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_EQ(1, destroy_calls_upon_teardown_return);
  EXPECT_EQ(1, destroy_calls.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     NullOverlaySurfaceFrameSkipsDisplayAndSubmit) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners("test", thread_host.platform_thread->GetTaskRunner(),
                           thread_host.raster_thread->GetTaskRunner(),
                           thread_host.ui_thread->GetTaskRunner(),
                           thread_host.io_thread->GetTaskRunner());
  const DlISize frame_size(HcResizeTestFixture::kInitialViewportPx,
                           HcResizeTestFixture::kInitialViewportPx);
  SurfaceFrame::FramebufferInfo framebuffer_info;
  MutatorsStack stack;

  auto surface_mock = std::make_unique<SurfaceMock>();
  // Frame 1 succeeds; Frame 2 returns nullptr from AcquireFrame.
  EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
      .WillOnce([framebuffer_info, frame_size](const DlISize&) {
        return std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(frame_size.width, frame_size.height),
            framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, frame_size);
      })
      .WillOnce(Return(ByMove(std::unique_ptr<SurfaceFrame>())));

  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      fml::MakeCopyable([surface_mock = std::move(surface_mock)]() mutable {
        auto android_surface = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
            .WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, CreateGPUSurface(_))
            .WillOnce(Return(ByMove(std::move(surface_mock))));
        return android_surface;
      }));

  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder>(
      *android_context, jni_mock, surface_factory, task_runners);

  // Entry frame transitions FlutterView to FlutterImageView.
  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView())
      .WillOnce(Return(true));
  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->PrepareFlutterView(frame_size,
                                 HcResizeTestFixture::kDevicePixelRatio);
    embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            stack));
    embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(frame_size.width, frame_size.height),
            framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, frame_size));
    embedder->EndFrame(false, nullptr);
  });
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());

  // Frame 1 allocates overlay 0 and commits both platform view and overlay.
  EXPECT_CALL(*jni_mock, FlutterViewCreateOverlaySurface())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              HcResizeTestFixture::kFirstOverlayId, window))));
  EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
  EXPECT_CALL(*jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->PrepareFlutterView(frame_size,
                                 HcResizeTestFixture::kDevicePixelRatio);
    embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            stack));
    embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   DlPaint());
    embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(frame_size.width, frame_size.height),
            framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, frame_size));
    embedder->EndFrame(false, nullptr);
  });
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());

  // Frame 2 gets a null overlay SurfaceFrame, so root_submitted becomes true
  // while FlutterViewDisplayOverlaySurface and overlay Submit() are skipped.
  bool root_submitted = false;
  EXPECT_CALL(*jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
  EXPECT_CALL(*jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(1);
  EXPECT_CALL(*jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->PrepareFlutterView(frame_size,
                                 HcResizeTestFixture::kDevicePixelRatio);
    embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            stack));
    embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   DlPaint());
    embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(frame_size.width, frame_size.height),
            framebuffer_info,
            [&](const SurfaceFrame&, DlCanvas*) {
              root_submitted = true;
              return true;
            },
            [](const SurfaceFrame&) { return true; }, frame_size));
    embedder->EndFrame(false, nullptr);
  });
  EXPECT_TRUE(root_submitted);
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());

  EXPECT_CALL(*jni_mock, FlutterViewDestroyOverlaySurfaces()).Times(1);
  PostTaskSync(task_runners.GetPlatformTaskRunner(),
               [&]() { embedder->Teardown(); });
  embedder.reset();
}

TEST(AndroidExternalViewEmbedder, UnmergedEntryPostsConvertAndSchedulesFrame) {
  HcResizeTestFixture h;
  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView())
      .WillOnce(Return(true));
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(0);

  bool entry_root_submitted = false;
  sk_sp<SkSurface> entry_surface = SkSurfaces::Raster(
      SkImageInfo::MakeN32Premul(h.frame_size1.width, h.frame_size1.height));
  entry_surface->getCanvas()->clear(SK_ColorTRANSPARENT);
  DlPaint slice_paint;
  slice_paint.setColor(DlColor::kCyan());
  slice_paint.setDrawStyle(DlDrawStyle::kFill);
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    // Draw post-platform-view Flutter content into the view's slice; the entry
    // frame must flatten slices into the root canvas before submitting.
    h.embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   slice_paint);
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            entry_surface, h.framebuffer_info,
            [&](const SurfaceFrame&, DlCanvas*) {
              entry_root_submitted = true;
              return true;
            },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_TRUE(entry_root_submitted);
  SkPixmap entry_pixmap;
  ASSERT_TRUE(entry_surface->peekPixels(&entry_pixmap));
  // Slice drew cyan rect at [50, 250) x [50, 250).
  EXPECT_EQ(entry_pixmap.getColor(90, 90), SK_ColorCYAN);
  EXPECT_EQ(entry_pixmap.getColor(20, 20), SK_ColorTRANSPARENT);
  EXPECT_EQ(1, h.schedule_frame_count.load());
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  // Subsequent frame submits root and commits platform views on the platform
  // thread.
  bool next_root_submitted = false;
  {
    InSequence sequence;
    EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
    EXPECT_CALL(*h.jni_mock,
                FlutterViewOnDisplayPlatformView(
                    HcResizeTestFixture::kTestPlatformViewId, 0, 0,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPhysicalViewSizePx,
                    HcResizeTestFixture::kPhysicalViewSizePx, h.stack))
        .Times(1);
    EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(1);
  }
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [&](const SurfaceFrame&, DlCanvas*) {
              next_root_submitted = true;
              return true;
            },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });
  EXPECT_TRUE(next_root_submitted);
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     UnmergedEntryRacedWithZeroPVFrameImmediatelyReverts) {
  HcResizeTestFixture h;
  fml::AutoResetWaitableEvent convert_entered;
  fml::AutoResetWaitableEvent release_convert;

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView()).WillOnce([&]() {
    convert_entered.Signal();
    release_convert.Wait();
    return true;
  });
  EXPECT_CALL(*h.jni_mock, FlutterViewRevertImageView()).Times(1);

  // Frame 1 with a platform view kicks off asynchronous conversion.
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });

  // Wait until FlutterViewConvertToImageView() is in flight on platform thread.
  convert_entered.Wait();

  // Frame 2 has zero platform views while conversion is still in flight.
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });

  // Completing conversion must detect the generation mismatch, immediately
  // revert FlutterView, and not schedule a follow-up HC frame.
  release_convert.Signal();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_EQ(0, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     UnmergedEntryReturningFalseDoesNotMarkSurfaceReady) {
  HcResizeTestFixture h;
  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView())
      .WillOnce(Return(false))
      .WillOnce(Return(true));
  EXPECT_CALL(*h.jni_mock, FlutterViewRevertImageView()).Times(0);

  auto submit_pv_frame = [&]() {
    PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
      h.embedder->PrepareFlutterView(h.frame_size1,
                                     HcResizeTestFixture::kDevicePixelRatio);
      h.embedder->PrerollCompositeEmbeddedView(
          HcResizeTestFixture::kTestPlatformViewId,
          std::make_unique<EmbeddedViewParams>(
              DlMatrix(),
              DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                     HcResizeTestFixture::kPlatformViewLogicalSize),
              h.stack));
      h.embedder->SubmitFlutterView(
          kImplicitViewId, nullptr, nullptr,
          std::make_unique<SurfaceFrame>(
              SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
              h.framebuffer_info,
              [](const SurfaceFrame&, DlCanvas*) { return true; },
              [](const SurfaceFrame&) { return true; }, h.frame_size1));
      h.embedder->EndFrame(false, nullptr);
    });
    PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  };

  // First attempt fails (e.g. detached FlutterView): must not mark ready or
  // schedule a frame.
  submit_pv_frame();
  EXPECT_EQ(0, h.schedule_frame_count.load());

  // Next frame retries conversion and succeeds.
  submit_pv_frame();
  EXPECT_EQ(1, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     EndFramePreemptedByPlatformWaitSkipsJniAndSchedulesFrame) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);
  const int initial_schedule_count = h.schedule_frame_count.load();

  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(0);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(0);

  fml::AutoResetWaitableEvent platform_in_task;
  fml::ManualResetWaitableEvent raster_about_to_end_frame;
  fml::AutoResetWaitableEvent platform_done;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_in_task.Signal();
    raster_about_to_end_frame.WaitWithoutPreemption();
    // Simulate a platform->raster blocking wait (e.g. surfaceDestroyed).
    fml::AutoResetWaitableEvent raster_ack;
    h.task_runners.GetRasterTaskRunner()->PostTask(
        [&]() { raster_ack.Signal(); });
    raster_ack.Wait();
    platform_done.Signal();
  });
  platform_in_task.Wait();

  fml::AutoResetWaitableEvent raster_done;
  h.task_runners.GetRasterTaskRunner()->PostTask([&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    raster_about_to_end_frame.Signal();
    h.embedder->EndFrame(false, nullptr);
    raster_done.Signal();
  });

  EXPECT_FALSE(platform_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  EXPECT_FALSE(raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_EQ(initial_schedule_count + 1, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     OverlayCreationPreemptedInSubmitSkipsEndFrameAndSchedulesFrame) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);
  const int initial_schedule_count = h.schedule_frame_count.load();

  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface()).Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(0);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(0);

  fml::AutoResetWaitableEvent platform_in_task;
  fml::ManualResetWaitableEvent raster_about_to_submit;
  fml::AutoResetWaitableEvent platform_done;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_in_task.Signal();
    raster_about_to_submit.WaitWithoutPreemption();
    fml::AutoResetWaitableEvent raster_ack;
    h.task_runners.GetRasterTaskRunner()->PostTask(
        [&]() { raster_ack.Signal(); });
    raster_ack.Wait();
    platform_done.Signal();
  });
  platform_in_task.Wait();

  fml::AutoResetWaitableEvent raster_done;
  h.task_runners.GetRasterTaskRunner()->PostTask([&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   DlPaint());
    raster_about_to_submit.Signal();
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
    raster_done.Signal();
  });

  EXPECT_FALSE(platform_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  EXPECT_FALSE(raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_EQ(initial_schedule_count + 1, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder, RapidExitThenReenterSkipsRevert) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);

  EXPECT_CALL(*h.jni_mock, FlutterViewRevertImageView()).Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView())
      .WillOnce(Return(true));

  fml::AutoResetWaitableEvent platform_held;
  fml::ManualResetWaitableEvent release_platform;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_held.Signal();
    release_platform.WaitWithoutPreemption();
  });
  platform_held.Wait();

  // Frame 1 has 0 platform views (posts stale exit); Frame 2 immediately has a
  // platform view (bumps generation and posts re-entry).
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);

    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });

  release_platform.Signal();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     AsyncEntryAndExitTasksDoNotUseEmbedderAfterDestruction) {
  auto run_case = [](bool test_exit_task) {
    auto jni_mock = std::make_shared<JNIMock>();
    auto android_context =
        std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
    ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                           ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                               ThreadHost::Type::kUi |
                               ThreadHost::Type::kRaster);
    TaskRunners task_runners("test",
                             thread_host.platform_thread->GetTaskRunner(),
                             thread_host.raster_thread->GetTaskRunner(),
                             thread_host.ui_thread->GetTaskRunner(),
                             thread_host.io_thread->GetTaskRunner());
    const DlISize frame_size(100, 100);
    SurfaceFrame::FramebufferInfo framebuffer_info;
    MutatorsStack stack;

    std::atomic<int> schedule_calls{0};
    alignas(AndroidExternalViewEmbedder)
        std::byte embedder_memory[sizeof(AndroidExternalViewEmbedder)];
    auto* embedder = new (embedder_memory) AndroidExternalViewEmbedder(
        *android_context, jni_mock, nullptr, task_runners,
        [&]() { schedule_calls.fetch_add(1); });

    auto make_frame = [&]() {
      return std::make_unique<SurfaceFrame>(
          SkSurfaces::Null(frame_size.width, frame_size.height),
          framebuffer_info, [](const SurfaceFrame&, DlCanvas*) { return true; },
          [](const SurfaceFrame&) { return true; }, frame_size);
    };

    EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(_, _))
        .Times(::testing::AnyNumber());

    if (test_exit_task) {
      EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView())
          .WillOnce(Return(true));
      PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
        embedder->PrepareFlutterView(frame_size, 1.0);
        embedder->PrerollCompositeEmbeddedView(
            0, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(50, 50),
                                                    stack));
        embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                    make_frame());
        embedder->EndFrame(false, nullptr);
      });
      PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
      ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());
      EXPECT_CALL(*jni_mock, FlutterViewRevertImageView()).Times(0);
    } else {
      EXPECT_CALL(*jni_mock, FlutterViewConvertToImageView()).Times(0);
    }

    fml::AutoResetWaitableEvent platform_held;
    fml::ManualResetWaitableEvent frame_submitted;
    task_runners.GetPlatformTaskRunner()->PostTask([&]() {
      platform_held.Signal();
      frame_submitted.WaitWithoutPreemption();
      embedder->Teardown();
      PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
        embedder->~AndroidExternalViewEmbedder();
        std::memset(embedder_memory, 0xFF, sizeof(embedder_memory));
      });
    });
    platform_held.Wait();

    PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
      embedder->PrepareFlutterView(frame_size, 1.0);
      if (!test_exit_task) {
        embedder->PrerollCompositeEmbeddedView(
            0, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(50, 50),
                                                    stack));
      }
      embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
      embedder->EndFrame(false, nullptr);
    });
    frame_submitted.Signal();

    // Drain the queued entry/exit task after embedder memory has been wiped.
    PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
    EXPECT_EQ(test_exit_task ? 1 : 0, schedule_calls.load());
  };

  run_case(/*test_exit_task=*/false);
  run_case(/*test_exit_task=*/true);
}

TEST(AndroidExternalViewEmbedder,
     ThreeFrameExitReenterExitStillRevertsJavaOnce) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewRevertImageView()).Times(1);
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView()).Times(0);

  fml::AutoResetWaitableEvent platform_held;
  fml::ManualResetWaitableEvent release_platform;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_held.Signal();
    release_platform.WaitWithoutPreemption();
  });
  platform_held.Wait();

  auto make_frame = [&]() {
    return std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
        h.framebuffer_info, [](const SurfaceFrame&, DlCanvas*) { return true; },
        [](const SurfaceFrame&) { return true; }, h.frame_size1);
  };

  // While platform is blocked, submit 0PV -> PV -> 0PV in rapid succession.
  // Reconciling against desired state must revert Java exactly once.
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    // Frame 1: 0 PV (posts exit).
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
    h.embedder->EndFrame(false, nullptr);

    // Frame 2: 1 PV (posts entry).
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
    h.embedder->EndFrame(false, nullptr);

    // Frame 3: 0 PV (desires non-HC again).
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
    h.embedder->EndFrame(false, nullptr);
  });

  release_platform.Signal();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  ::testing::Mock::VerifyAndClearExpectations(h.jni_mock.get());

  // Follow-up 0PV frame must make no further revert calls.
  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*h.jni_mock, FlutterViewRevertImageView()).Times(0);
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
    h.embedder->EndFrame(false, nullptr);
  });
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     MultipleFramesDuringEntryPendingAllSubmitRootFrame) {
  HcResizeTestFixture h;
  fml::AutoResetWaitableEvent convert_entered;
  fml::ManualResetWaitableEvent release_convert;

  EXPECT_CALL(*h.jni_mock, MaybeResizeSurfaceView(_, _))
      .Times(::testing::AnyNumber());
  // Even while multiple PV frames arrive during conversion, only one
  // FlutterViewConvertToImageView() call should be posted.
  EXPECT_CALL(*h.jni_mock, FlutterViewConvertToImageView())
      .Times(1)
      .WillOnce([&]() {
        convert_entered.Signal();
        release_convert.WaitWithoutPreemption();
        return true;
      });
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(0);

  std::atomic<int> submitted_count{0};
  auto submit_pv_frame = [&]() {
    PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
      h.embedder->PrepareFlutterView(h.frame_size1,
                                     HcResizeTestFixture::kDevicePixelRatio);
      h.embedder->PrerollCompositeEmbeddedView(
          HcResizeTestFixture::kTestPlatformViewId,
          std::make_unique<EmbeddedViewParams>(
              DlMatrix(),
              DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                     HcResizeTestFixture::kPlatformViewLogicalSize),
              h.stack));
      h.embedder->SubmitFlutterView(
          kImplicitViewId, nullptr, nullptr,
          std::make_unique<SurfaceFrame>(
              SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
              h.framebuffer_info,
              [&](const SurfaceFrame&, DlCanvas*) {
                submitted_count.fetch_add(1);
                return true;
              },
              [](const SurfaceFrame&) { return true; }, h.frame_size1));
      h.embedder->EndFrame(false, nullptr);
    });
  };

  submit_pv_frame();
  convert_entered.Wait();
  submit_pv_frame();
  submit_pv_frame();
  submit_pv_frame();

  EXPECT_EQ(4, submitted_count.load());

  release_convert.Signal();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  EXPECT_EQ(1, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     SteadyStatePreemptedSkipsOverlayAcquireAndCommit) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);
  const int initial_schedule_count = h.schedule_frame_count.load();

  EXPECT_CALL(*h.jni_mock, FlutterViewCreateOverlaySurface()).Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(0);
  EXPECT_CALL(*h.jni_mock,
              FlutterViewOnDisplayPlatformView(_, _, _, _, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewDisplayOverlaySurface(_, _, _, _, _))
      .Times(0);
  EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame()).Times(0);

  // Put platform thread into a blocking fml wait before SubmitFlutterView runs.
  fml::AutoResetWaitableEvent platform_in_wait;
  fml::AutoResetWaitableEvent release_platform;
  h.task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_in_wait.Signal();
    release_platform.Wait();
  });
  platform_in_wait.Wait();
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!h.task_runners.GetPlatformTaskRunner()->IsPreempted()) {
    ASSERT_LT(std::chrono::steady_clock::now(), deadline);
    std::this_thread::yield();
  }

  bool root_submitted = false;
  sk_sp<SkSurface> root_surface = SkSurfaces::Raster(
      SkImageInfo::MakeN32Premul(h.frame_size1.width, h.frame_size1.height));
  root_surface->getCanvas()->clear(SK_ColorTRANSPARENT);
  DlPaint slice_paint;
  slice_paint.setColor(DlColor::kCyan());
  slice_paint.setDrawStyle(DlDrawStyle::kFill);
  PostTaskSync(h.task_runners.GetRasterTaskRunner(), [&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->CompositeEmbeddedView(HcResizeTestFixture::kTestPlatformViewId)
        ->DrawRect(DlRect::MakeXYWH(HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlayOriginLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical,
                                    HcResizeTestFixture::kOverlaySizeLogical),
                   slice_paint);
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            root_surface, h.framebuffer_info,
            [&](const SurfaceFrame&, DlCanvas*) {
              root_submitted = true;
              return true;
            },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
  });

  EXPECT_TRUE(root_submitted);
  SkPixmap root_pixmap;
  ASSERT_TRUE(root_surface->peekPixels(&root_pixmap));
  // Slice drew cyan rect at [50, 250) x [50, 250).
  EXPECT_EQ(root_pixmap.getColor(90, 90), SK_ColorCYAN);
  EXPECT_EQ(root_pixmap.getColor(20, 20), SK_ColorTRANSPARENT);
  EXPECT_EQ(initial_schedule_count + 1, h.schedule_frame_count.load());

  release_platform.Signal();
  PostTaskSync(h.task_runners.GetPlatformTaskRunner(), []() {});
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder,
     EndFrameCommitAllowsBlockingWaitOnPlatformThreadWithoutCrashing) {
  HcResizeTestFixture h;
  h.EnterHybridComposition(h.frame_size1);
  const int initial_schedule_count = h.schedule_frame_count.load();

  fml::AutoResetWaitableEvent end_frame_finished;
  {
    InSequence sequence;
    EXPECT_CALL(*h.jni_mock, FlutterViewBeginHybridCompositionFrame()).Times(1);
    EXPECT_CALL(*h.jni_mock,
                FlutterViewOnDisplayPlatformView(
                    HcResizeTestFixture::kTestPlatformViewId, 0, 0,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPlatformViewLogicalSize,
                    HcResizeTestFixture::kPhysicalViewSizePx,
                    HcResizeTestFixture::kPhysicalViewSizePx, h.stack))
        .WillOnce([&]() {
          // Simulate PlatformView#addView or a re-entrant callback entering a
          // blocking platform->raster wait while the EndFrame commit is
          // running. With PreemptionAction::kCancelIfPending, raster must
          // detach cleanly so it can service the posted task without crashing
          // or deadlocking.
          fml::AutoResetWaitableEvent raster_ack;
          h.task_runners.GetRasterTaskRunner()->PostTask(
              [&]() { raster_ack.Signal(); });
          raster_ack.Wait();
        });
    EXPECT_CALL(*h.jni_mock, FlutterViewEndHybridCompositionFrame())
        .WillOnce([&]() { end_frame_finished.Signal(); });
  }

  fml::AutoResetWaitableEvent raster_done;
  h.task_runners.GetRasterTaskRunner()->PostTask([&]() {
    h.embedder->PrepareFlutterView(h.frame_size1,
                                   HcResizeTestFixture::kDevicePixelRatio);
    h.embedder->PrerollCompositeEmbeddedView(
        HcResizeTestFixture::kTestPlatformViewId,
        std::make_unique<EmbeddedViewParams>(
            DlMatrix(),
            DlSize(HcResizeTestFixture::kPlatformViewLogicalSize,
                   HcResizeTestFixture::kPlatformViewLogicalSize),
            h.stack));
    h.embedder->SubmitFlutterView(
        kImplicitViewId, nullptr, nullptr,
        std::make_unique<SurfaceFrame>(
            SkSurfaces::Null(h.frame_size1.width, h.frame_size1.height),
            h.framebuffer_info,
            [](const SurfaceFrame&, DlCanvas*) { return true; },
            [](const SurfaceFrame&) { return true; }, h.frame_size1));
    h.embedder->EndFrame(false, nullptr);
    raster_done.Signal();
  });

  EXPECT_FALSE(raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  EXPECT_FALSE(end_frame_finished.WaitWithTimeout(fml::TimeDelta::FromSeconds(
      HcResizeTestFixture::kDeadlockTimeoutSeconds)));
  EXPECT_EQ(initial_schedule_count + 1, h.schedule_frame_count.load());
  h.embedder.reset();
}

TEST(AndroidExternalViewEmbedder2,
     SwapsTransactionsAfterDisplayingPlatformViews) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>([]() {
    auto android_surface = std::make_unique<AndroidSurfaceMock>();
    EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, CreateGPUSurface(_))
        .WillRepeatedly(Return(ByMove(std::make_unique<SurfaceMock>())));
    return android_surface;
  });

  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  EXPECT_CALL(*jni_mock, createOverlaySurface2())
      .WillRepeatedly(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, window))));

  auto embedder = std::make_unique<AndroidExternalViewEmbedder2>(
      *android_context, jni_mock, surface_factory, task_runners);

  const DlISize frame_size(100, 100);
  const int64_t view_id = 42;
  MutatorsStack mutators;
  DlMatrix matrix = DlMatrix::MakeTranslation({0, 0});

  embedder->PrepareFlutterView(frame_size, 1.0);
  embedder->PrerollCompositeEmbeddedView(
      view_id,
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(50, 50), mutators));
  embedder->CompositeEmbeddedView(view_id);

  {
    ::testing::InSequence sequence;

    EXPECT_CALL(*jni_mock, sealFrameTransactions());
    EXPECT_CALL(*jni_mock, onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50,
                                                  mutators));
    EXPECT_CALL(*jni_mock, swapTransaction());
    EXPECT_CALL(*jni_mock, onEndFrame2());
  }

  SurfaceFrame::FramebufferInfo framebuffer_info;
  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(100, 100), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/frame_size);

  fml::AutoResetWaitableEvent latch;
  fml::TaskRunner::RunNowOrPostTask(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(surface_frame));
    fml::TaskRunner::RunNowOrPostTask(task_runners.GetPlatformTaskRunner(),
                                      [&latch]() { latch.Signal(); });
  });
  latch.Wait();

  embedder->Teardown();
  embedder.reset();
}

TEST(AndroidExternalViewEmbedder2, FrameSizeChangeDoesNotDestroySurfaces) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  const DlISize frame_size1(100, 100);
  const DlISize frame_size2(200, 200);
  SurfaceFrame::FramebufferInfo framebuffer_info;

  auto surface_mock = std::make_unique<SurfaceMock>();
  EXPECT_CALL(*surface_mock, AcquireFrame(frame_size1))
      .WillOnce(Return(ByMove(std::make_unique<SurfaceFrame>(
          SkSurfaces::Null(100, 100), framebuffer_info,
          [](const SurfaceFrame&, DlCanvas*) { return true; },
          [](const SurfaceFrame&) { return true; }, frame_size1))));
  EXPECT_CALL(*surface_mock, AcquireFrame(frame_size2))
      .WillOnce(Return(ByMove(std::make_unique<SurfaceFrame>(
          SkSurfaces::Null(200, 200), framebuffer_info,
          [](const SurfaceFrame&, DlCanvas*) { return true; },
          [](const SurfaceFrame&) { return true; }, frame_size2))));

  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      fml::MakeCopyable([frame_size2,
                         surface_mock = std::move(surface_mock)]() mutable {
        auto android_surface = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
            .WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, CreateGPUSurface(_))
            .WillOnce(Return(ByMove(std::move(surface_mock))));
        EXPECT_CALL(*android_surface, OnScreenSurfaceResize(frame_size2))
            .Times(1);
        return android_surface;
      }));

  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  EXPECT_CALL(*jni_mock, createOverlaySurface2())
      .Times(1)
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, window))));
  EXPECT_CALL(*jni_mock, destroyOverlaySurface2()).Times(0);

  auto embedder = std::make_unique<AndroidExternalViewEmbedder2>(
      *android_context, jni_mock, surface_factory, task_runners);

  const int64_t view_id = 42;
  MutatorsStack mutators;
  DlMatrix matrix = DlMatrix::MakeTranslation({0, 0});
  DlPaint rect_paint;
  rect_paint.setColor(DlColor::kCyan());
  rect_paint.setDrawStyle(DlDrawStyle::kFill);

  // First frame with size 100x100
  embedder->PrepareFlutterView(frame_size1, 1.0);
  embedder->PrerollCompositeEmbeddedView(
      view_id,
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(50, 50), mutators));
  auto canvas1 = embedder->CompositeEmbeddedView(view_id);
  canvas1->DrawRect(DlRect::MakeXYWH(0, 0, 50, 50), rect_paint);

  EXPECT_CALL(*jni_mock, sealFrameTransactions());
  EXPECT_CALL(*jni_mock,
              onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50, mutators));
  EXPECT_CALL(*jni_mock, swapTransaction());
  EXPECT_CALL(*jni_mock, onEndFrame2());

  auto surface_frame1 = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(100, 100), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/frame_size1);

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(surface_frame1));
  });
  // Drain the work that SubmitFlutterView posted to the platform thread.
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  // Second frame with size 200x200 (simulating rotation/resize).
  // PrepareFlutterView should NOT destroy overlay surfaces.
  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(200, 200));
  embedder->PrepareFlutterView(frame_size2, 1.0);
  embedder->PrerollCompositeEmbeddedView(
      view_id,
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(100, 100), mutators));
  auto canvas2 = embedder->CompositeEmbeddedView(view_id);
  canvas2->DrawRect(DlRect::MakeXYWH(0, 0, 100, 100), rect_paint);

  EXPECT_CALL(*jni_mock, sealFrameTransactions());
  EXPECT_CALL(*jni_mock, onDisplayPlatformView2(view_id, 0, 0, 100, 100, 100,
                                                100, mutators));
  EXPECT_CALL(*jni_mock, swapTransaction());
  EXPECT_CALL(*jni_mock, onEndFrame2());

  auto surface_frame2 = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(200, 200), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/frame_size2);

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(surface_frame2));
  });
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  EXPECT_CALL(*jni_mock, destroyOverlaySurface2()).Times(1);
  embedder->Teardown();
  embedder.reset();
}

// Regression test for the HCPP rotation ANR.
//
// The platform thread is unavailable while it is inside
// ViewRootImpl.performTraversals dispatching surfaceChanged, so a frame resize
// on the raster thread must not block waiting on it. Rather than reproduce both
// halves of the deadlock, this occupies the platform thread directly and
// asserts the raster thread still makes progress.
TEST(AndroidExternalViewEmbedder2, ResizeDoesNotBlockRasterOnPlatformThread) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  const DlISize frame_size1(100, 100);
  const DlISize frame_size2(200, 200);
  SurfaceFrame::FramebufferInfo framebuffer_info;

  auto surface_mock = std::make_unique<SurfaceMock>();
  EXPECT_CALL(*surface_mock, AcquireFrame(frame_size1))
      .WillOnce(Return(ByMove(std::make_unique<SurfaceFrame>(
          SkSurfaces::Null(100, 100), framebuffer_info,
          [](const SurfaceFrame&, DlCanvas*) { return true; },
          [](const SurfaceFrame&) { return true; }, frame_size1))));

  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      fml::MakeCopyable([surface_mock = std::move(surface_mock)]() mutable {
        auto android_surface = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
            .WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, CreateGPUSurface(_))
            .WillOnce(Return(ByMove(std::move(surface_mock))));
        return android_surface;
      }));

  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  EXPECT_CALL(*jni_mock, createOverlaySurface2())
      .Times(1)
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, window))));

  auto embedder = std::make_unique<AndroidExternalViewEmbedder2>(
      *android_context, jni_mock, surface_factory, task_runners);

  const int64_t view_id = 42;
  MutatorsStack mutators;
  DlMatrix matrix = DlMatrix::MakeTranslation({0, 0});
  DlPaint rect_paint;
  rect_paint.setColor(DlColor::kCyan());
  rect_paint.setDrawStyle(DlDrawStyle::kFill);

  // Run one frame so the overlay layer exists. Without a layer, DestroySurfaces
  // early-returns and there is nothing to deadlock on.
  embedder->PrepareFlutterView(frame_size1, 1.0);
  embedder->PrerollCompositeEmbeddedView(
      view_id,
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(50, 50), mutators));
  auto canvas = embedder->CompositeEmbeddedView(view_id);
  canvas->DrawRect(DlRect::MakeXYWH(0, 0, 50, 50), rect_paint);

  EXPECT_CALL(*jni_mock, sealFrameTransactions());
  EXPECT_CALL(*jni_mock,
              onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50, mutators));
  EXPECT_CALL(*jni_mock, swapTransaction());
  EXPECT_CALL(*jni_mock, onEndFrame2());

  auto surface_frame = std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(100, 100), framebuffer_info,
      [](const SurfaceFrame& surface_frame, DlCanvas* canvas) { return true; },
      [](const SurfaceFrame& surface_frame) { return true; },
      /*frame_size=*/frame_size1);

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(surface_frame));
  });
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  // Occupy the platform thread, standing in for a layout traversal.
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent release_platform;
  task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_occupied.Signal();
    release_platform.Wait();
  });
  platform_occupied.Wait();

  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(200, 200));

  // The resize must complete without the platform thread running anything.
  fml::AutoResetWaitableEvent resize_done;
  task_runners.GetRasterTaskRunner()->PostTask([&]() {
    embedder->PrepareFlutterView(frame_size2, 1.0);
    resize_done.Signal();
  });
  const bool timed_out =
      resize_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));

  // Release the platform thread before asserting so that a regression fails
  // this test instead of hanging the suite.
  release_platform.Signal();
  if (timed_out) {
    resize_done.Wait();
  }
  EXPECT_FALSE(timed_out)
      << "PrepareFlutterView blocked the raster thread on the platform thread";

  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  EXPECT_CALL(*jni_mock, destroyOverlaySurface2()).Times(1);
  embedder->Teardown();
  embedder.reset();
}

TEST(AndroidExternalViewEmbedder2,
     SealsFrameTransactionsOnRasterThreadBeforePlatformTaskRuns) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  const DlISize frame_size(100, 100);
  SurfaceFrame::FramebufferInfo framebuffer_info;

  std::vector<std::string> events;
  auto surface_mock = std::make_unique<SurfaceMock>();
  EXPECT_CALL(*surface_mock, AcquireFrame(frame_size))
      .WillOnce(Return(ByMove(std::make_unique<SurfaceFrame>(
          SkSurfaces::Null(100, 100), framebuffer_info,
          [&](const SurfaceFrame&, DlCanvas*) {
            events.push_back("submit_overlay_1");
            return true;
          },
          [](const SurfaceFrame&) { return true; }, frame_size))));

  auto surface_factory = std::make_shared<TestAndroidSurfaceFactory>(
      fml::MakeCopyable([surface_mock = std::move(surface_mock)]() mutable {
        auto android_surface = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
            .WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, CreateGPUSurface(_))
            .WillOnce(Return(ByMove(std::move(surface_mock))));
        return android_surface;
      }));

  fml::RefPtr<AndroidNativeWindow> window =
      fml::MakeRefCounted<AndroidNativeWindow>(nullptr);
  EXPECT_CALL(*jni_mock, createOverlaySurface2())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, window))));

  auto embedder = std::make_unique<AndroidExternalViewEmbedder2>(
      *android_context, jni_mock, surface_factory, task_runners);

  const int64_t view_id = 42;
  MutatorsStack mutators;
  DlMatrix matrix = DlMatrix::MakeTranslation({0, 0});
  DlPaint rect_paint;
  rect_paint.setColor(DlColor::kCyan());
  rect_paint.setDrawStyle(DlDrawStyle::kFill);

  // Create the overlay surface on a warm-up frame before occupying the platform
  // thread, since first-time overlay creation blocks on the platform thread.
  embedder->PrepareFlutterView(frame_size, 1.0);
  embedder->PrerollCompositeEmbeddedView(
      view_id,
      std::make_unique<EmbeddedViewParams>(matrix, DlSize(50, 50), mutators));
  embedder->CompositeEmbeddedView(view_id);
  EXPECT_CALL(*jni_mock, sealFrameTransactions());
  EXPECT_CALL(*jni_mock,
              onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50, mutators));
  EXPECT_CALL(*jni_mock, swapTransaction());
  EXPECT_CALL(*jni_mock, onEndFrame2());
  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    auto warmup_frame = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(100, 100), framebuffer_info,
        [](const SurfaceFrame&, DlCanvas*) { return true; },
        [](const SurfaceFrame&) { return true; }, frame_size);
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(warmup_frame));
  });
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  // Hold the platform thread so two raster frames complete before either
  // posted platform task can run.
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent release_platform;
  task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_occupied.Signal();
    release_platform.Wait();
  });
  platform_occupied.Wait();

  EXPECT_CALL(*jni_mock, sealFrameTransactions())
      .Times(2)
      .WillRepeatedly([&]() { events.push_back("seal"); });
  EXPECT_CALL(*jni_mock,
              onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50, mutators))
      .WillOnce([&](int32_t, int32_t, int32_t, int32_t, int32_t, int32_t,
                    int32_t,
                    const MutatorsStack&) { events.push_back("display_1"); });
  EXPECT_CALL(*jni_mock, hidePlatformView2(view_id)).WillOnce([&](int32_t) {
    events.push_back("hide_2");
  });
  EXPECT_CALL(*jni_mock, swapTransaction()).Times(2).WillRepeatedly([&]() {
    events.push_back("swap");
  });
  EXPECT_CALL(*jni_mock, onEndFrame2()).Times(2).WillRepeatedly([&]() {
    events.push_back("end");
  });

  PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
    // Frame 1: platform view + overlay layer.
    embedder->PrepareFlutterView(frame_size, 1.0);
    embedder->PrerollCompositeEmbeddedView(
        view_id,
        std::make_unique<EmbeddedViewParams>(matrix, DlSize(50, 50), mutators));
    auto canvas1 = embedder->CompositeEmbeddedView(view_id);
    canvas1->DrawRect(DlRect::MakeXYWH(0, 0, 50, 50), rect_paint);
    auto frame1 = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(100, 100), framebuffer_info,
        [&](const SurfaceFrame&, DlCanvas*) {
          events.push_back("submit_main_1");
          return true;
        },
        [](const SurfaceFrame&) { return true; }, frame_size);
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(frame1));

    // Frame 2: no platform views.
    embedder->PrepareFlutterView(frame_size, 1.0);
    auto frame2 = std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(100, 100), framebuffer_info,
        [&](const SurfaceFrame&, DlCanvas*) {
          events.push_back("submit_main_2");
          return true;
        },
        [](const SurfaceFrame&) { return true; }, frame_size);
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                std::move(frame2));
  });

  release_platform.Signal();
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});

  EXPECT_EQ(events, (std::vector<std::string>{
                        "submit_overlay_1",
                        "submit_main_1",
                        "seal",
                        "submit_main_2",
                        "seal",
                        "display_1",
                        "swap",
                        "end",
                        "hide_2",
                        "swap",
                        "end",
                    }));

  EXPECT_CALL(*jni_mock, destroyOverlaySurface2()).Times(1);
  embedder->Teardown();
  embedder.reset();
}

namespace {

// Draws a frame, and destroys the embedder before the platform thread runs the
// task that |SubmitFlutterView| posted for that frame.
//
// This is what happens when an activity is finished: the platform thread goes
// from surfaceDestroyed to destroying the shell without returning to its
// message loop, so it only gets to the task afterwards.
//
// The memory of the destroyed embedder is overwritten rather than freed, so
// that a task that still uses the embedder fails every time, and not only when
// the allocator has already reused the memory.
void DestroyEmbedderBeforePlatformTaskOfLastFrame(
    bool last_frame_has_platform_view,
    bool last_frame_has_overlay_content = false) {
  auto jni_mock = std::make_shared<JNIMock>();
  auto android_context =
      std::make_shared<AndroidContext>(AndroidRenderingAPI::kSoftware);
  ThreadHost thread_host("io.flutter.test." + GetCurrentTestName() + ".",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kIo |
                             ThreadHost::Type::kUi | ThreadHost::Type::kRaster);
  TaskRunners task_runners(
      "test",
      thread_host.platform_thread->GetTaskRunner(),  // platform
      thread_host.raster_thread->GetTaskRunner(),    // raster
      thread_host.ui_thread->GetTaskRunner(),        // ui
      thread_host.io_thread->GetTaskRunner()         // io
  );
  const DlISize frame_size(100, 100);
  auto make_frame = [frame_size]() {
    return std::make_unique<SurfaceFrame>(
        SkSurfaces::Null(frame_size.width, frame_size.height),
        SurfaceFrame::FramebufferInfo{},
        [](const SurfaceFrame&, DlCanvas*) { return true; },
        [](const SurfaceFrame&) { return true; }, frame_size);
  };
  auto surface_factory =
      std::make_shared<TestAndroidSurfaceFactory>([frame_size, make_frame]() {
        auto surface = std::make_unique<SurfaceMock>();
        EXPECT_CALL(*surface, AcquireFrame(frame_size))
            .WillRepeatedly(make_frame);
        auto android_surface = std::make_unique<AndroidSurfaceMock>();
        EXPECT_CALL(*android_surface, IsValid()).WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
            .WillRepeatedly(Return(true));
        EXPECT_CALL(*android_surface, CreateGPUSurface(_))
            .WillOnce(Return(ByMove(std::move(surface))));
        return android_surface;
      });

  alignas(AndroidExternalViewEmbedder2)
      std::byte embedder_memory[sizeof(AndroidExternalViewEmbedder2)];
  auto* embedder = new (embedder_memory) AndroidExternalViewEmbedder2(
      *android_context, jni_mock, surface_factory, task_runners);

  const int64_t view_id = 42;
  const MutatorsStack mutators;
  // Draws a frame on the raster thread. If `has_overlay_content` is set, the
  // frame has content above the platform view, which goes to the overlay layer.
  auto draw_frame = [&](bool has_platform_view, bool has_overlay_content) {
    PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
      embedder->PrepareFlutterView(frame_size, 1.0);
      if (has_platform_view) {
        embedder->PrerollCompositeEmbeddedView(
            view_id, std::make_unique<EmbeddedViewParams>(
                         DlMatrix(), DlSize(50, 50), mutators));
      }
      if (has_overlay_content) {
        embedder->CompositeEmbeddedView(view_id)->DrawRect(
            DlRect::MakeXYWH(0, 0, 50, 50), DlPaint());
      }
      embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                  make_frame());
    });
  };

  // The first frame with a platform view waits for the platform thread to
  // create the overlay layer, so draw it while the platform thread is free.
  // It shows the overlay layer unless the last frame will try to transition
  // from hidden to shown after teardown.
  const bool first_frame_has_overlay_content = !last_frame_has_overlay_content;
  EXPECT_CALL(*jni_mock, MaybeResizeSurfaceView(100, 100));
  EXPECT_CALL(*jni_mock, createOverlaySurface2())
      .WillOnce(Return(
          ByMove(std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
              0, fml::MakeRefCounted<AndroidNativeWindow>(nullptr)))));
  EXPECT_CALL(*jni_mock, sealFrameTransactions());
  if (first_frame_has_overlay_content) {
    EXPECT_CALL(*jni_mock, showOverlaySurface2());
  }
  EXPECT_CALL(*jni_mock,
              onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50, 50, mutators));
  EXPECT_CALL(*jni_mock, swapTransaction());
  EXPECT_CALL(*jni_mock, onEndFrame2());
  draw_frame(/*has_platform_view=*/true, first_frame_has_overlay_content);
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
  ::testing::Mock::VerifyAndClearExpectations(jni_mock.get());

  // Occupy the platform thread, and have it destroy the embedder like the
  // shell does once the last frame is drawn.
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent last_frame_drawn;
  task_runners.GetPlatformTaskRunner()->PostTask([&]() {
    platform_occupied.Signal();
    last_frame_drawn.Wait();
    // Shell::OnPlatformViewDestroyed tears down the embedder on the platform
    // thread, once the rasterizer has stopped drawing.
    embedder->Teardown();
    // Shell::~Shell destroys the rasterizer, which owns the embedder, on the
    // raster thread while the platform thread waits.
    PostTaskSync(task_runners.GetRasterTaskRunner(), [&]() {
      embedder->~AndroidExternalViewEmbedder2();
      std::memset(embedder_memory, 0xFF, sizeof(embedder_memory));
    });
  });
  platform_occupied.Wait();

  {
    ::testing::InSequence sequence;

    EXPECT_CALL(*jni_mock, sealFrameTransactions());
    // The embedder is torn down and destroyed.
    EXPECT_CALL(*jni_mock, destroyOverlaySurface2());
    // The platform task of the last frame runs. It must neither show nor hide
    // the overlay layer, since tearing down the embedder already destroyed it.
    EXPECT_CALL(*jni_mock, showOverlaySurface2()).Times(0);
    EXPECT_CALL(*jni_mock, hideOverlaySurface2()).Times(0);
    if (last_frame_has_platform_view) {
      EXPECT_CALL(*jni_mock, onDisplayPlatformView2(view_id, 0, 0, 50, 50, 50,
                                                    50, mutators));
    } else {
      EXPECT_CALL(*jni_mock, hidePlatformView2(view_id));
    }
    EXPECT_CALL(*jni_mock, swapTransaction());
    EXPECT_CALL(*jni_mock, onEndFrame2());
  }

  // This would block if drawing the frame had to wait for the platform thread.
  draw_frame(last_frame_has_platform_view, last_frame_has_overlay_content);
  last_frame_drawn.Signal();
  PostTaskSync(task_runners.GetPlatformTaskRunner(), []() {});
}

}  // namespace

// Regression test for a crash when an activity with a platform view is
// finished: the platform task of the last frame used the embedder after it had
// been destroyed.
TEST(AndroidExternalViewEmbedder2,
     PlatformTaskOfFrameWithPlatformViewsOutlivesEmbedder) {
  DestroyEmbedderBeforePlatformTaskOfLastFrame(
      /*last_frame_has_platform_view=*/true);
}

TEST(AndroidExternalViewEmbedder2,
     PlatformTaskOfFrameWithOverlayContentOutlivesEmbedder) {
  DestroyEmbedderBeforePlatformTaskOfLastFrame(
      /*last_frame_has_platform_view=*/true,
      /*last_frame_has_overlay_content=*/true);
}

TEST(AndroidExternalViewEmbedder2,
     PlatformTaskOfFrameWithoutPlatformViewsOutlivesEmbedder) {
  DestroyEmbedderBeforePlatformTaskOfLastFrame(
      /*last_frame_has_platform_view=*/false);
}

}  // namespace testing
}  // namespace flutter

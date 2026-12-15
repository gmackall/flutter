// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "flutter/display_list/effects/dl_color_filter.h"
#include "flutter/display_list/effects/image_filters/dl_blur_image_filter.h"
#include "flutter/display_list/effects/image_filters/dl_color_filter_image_filter.h"
#include "flutter/display_list/effects/image_filters/dl_compose_image_filter.h"
#include "flutter/display_list/geometry/dl_path_builder.h"
#include "flutter/display_list/utils/dl_receiver_utils.h"
#include "flutter/flow/embedded_views.h"
#include "flutter/flow/surface.h"
#include "flutter/fml/message_loop.h"
#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"
#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_wrapper.h"
#include "flutter/shell/platform/android/jni/jni_mock.h"
#include "flutter/shell/platform/android/surface/android_surface.h"
#include "flutter/shell/platform/android/surface/android_surface_mock.h"
#include "flutter/testing/testing.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/skia/include/core/SkSurface.h"

namespace flutter {
namespace testing {

namespace {

using ::testing::_;
using ::testing::ByMove;
using ::testing::NiceMock;
using ::testing::Return;

constexpr size_t kFields = AndroidExternalViewEmbedder2::kBackdropBlurFields;
constexpr double kDpr = 2.0;
const DlISize kFrameSize = DlISize(1000, 2000);
constexpr int64_t kImplicitViewId = 0;

class FakeSurfaceFactory : public AndroidSurfaceFactory {
 public:
  using Producer = std::function<std::unique_ptr<AndroidSurface>()>;
  explicit FakeSurfaceFactory(Producer producer)
      : producer_(std::move(producer)) {}
  std::unique_ptr<AndroidSurface> CreateSurface() override {
    return producer_();
  }

 private:
  Producer producer_;
};

class MockSurface : public Surface {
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

TaskRunners GetCurrentThreadTaskRunners() {
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto& loop = fml::MessageLoop::GetCurrent();
  return {
      "test",
      loop.GetTaskRunner(),
      loop.GetTaskRunner(),
      loop.GetTaskRunner(),
      loop.GetTaskRunner(),
  };
}

std::unique_ptr<AndroidExternalViewEmbedder2> MakeEmbedder(
    std::shared_ptr<PlatformViewAndroidJNI> jni = std::make_shared<JNIMock>(),
    std::shared_ptr<AndroidSurfaceFactory> surface_factory = nullptr) {
  static AndroidContext android_context(AndroidRenderingAPI::kSoftware);
  auto embedder = std::make_unique<AndroidExternalViewEmbedder2>(
      android_context, std::move(jni), std::move(surface_factory),
      GetCurrentThreadTaskRunners());
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  embedder->SetHasNativeBackdropBlurApiForTesting(true);
  embedder->SetNativeBackdropBlurSupportedForTesting(true);
  return embedder;
}

MutatorsStack DprStack() {
  MutatorsStack stack;
  stack.PushTransform(DlMatrix::MakeScale({kDpr, kDpr, 1.0f}));
  return stack;
}

void AddPlatformView(AndroidExternalViewEmbedder2& embedder,
                     int64_t view_id,
                     const DlRect& rect_points) {
  DlMatrix matrix =
      DlMatrix::MakeScale({kDpr, kDpr, 1.0f}) *
      DlMatrix::MakeTranslation({rect_points.GetX(), rect_points.GetY(), 0});
  embedder.PrerollCompositeEmbeddedView(
      view_id, std::make_unique<EmbeddedViewParams>(
                   matrix, rect_points.GetSize(), MutatorsStack()));
  embedder.PushVisitedPlatformView(view_id);
}

std::shared_ptr<DlImageFilter> Blur(DlScalar sigma_x, DlScalar sigma_y) {
  return DlBlurImageFilter::Make(sigma_x, sigma_y, DlTileMode::kClamp);
}

std::shared_ptr<DlImageFilter> Blur(DlScalar sigma) {
  return Blur(sigma, sigma);
}

// Constructs DlBlurImageFilter directly because DlBlurImageFilter::Make returns
// nullptr for zero, negative, and non-finite sigmas.
std::shared_ptr<DlImageFilter> RawBlur(DlScalar sigma_x, DlScalar sigma_y) {
  return std::make_shared<DlBlurImageFilter>(sigma_x, sigma_y,
                                             DlTileMode::kClamp);
}

std::shared_ptr<DlImageFilter> RawBlur(DlScalar sigma) {
  return RawBlur(sigma, sigma);
}

std::shared_ptr<DlImageFilter> Saturation() {
  const float matrix[20] = {
      0.5f, 0.5f, 0.0f, 0, 0,  //
      0.5f, 0.5f, 0.0f, 0, 0,  //
      0.0f, 0.5f, 0.5f, 0, 0,  //
      0.0f, 0.0f, 0.0f, 1, 0,
  };
  return DlColorFilterImageFilter::Make(DlColorFilter::MakeMatrix(matrix));
}

DlRect DeviceRect(const DlRect& rect_points) {
  return rect_points.Scale(kDpr);
}

std::unique_ptr<SurfaceFrame> MakeNullFrame(const DlISize& size = kFrameSize) {
  SurfaceFrame::FramebufferInfo info;
  return std::make_unique<SurfaceFrame>(
      SkSurfaces::Null(size.width, size.height), info,
      [](const SurfaceFrame&, DlCanvas*) { return true; },
      [](const SurfaceFrame&) { return true; }, size);
}

std::shared_ptr<AndroidSurfaceFactory> MakeOverlayFactory(
    std::shared_ptr<bool> succeed_acquire) {
  return std::make_shared<FakeSurfaceFactory>([succeed_acquire]() {
    auto surface_mock = std::make_unique<NiceMock<MockSurface>>();
    ON_CALL(*surface_mock, AcquireFrame(_))
        .WillByDefault([succeed_acquire](const DlISize& size)
                           -> std::unique_ptr<SurfaceFrame> {
          return *succeed_acquire ? MakeNullFrame(size) : nullptr;
        });
    auto android_surface = std::make_unique<AndroidSurfaceMock>();
    EXPECT_CALL(*android_surface, IsValid())
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, OnScreenSurfaceResize(_))
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, CreateGPUSurface(_))
        .WillOnce(Return(ByMove(std::move(surface_mock))));
    return android_surface;
  });
}

std::shared_ptr<AndroidSurfaceFactory> MakeOverlayFactory(
    bool succeed_acquire = true) {
  return MakeOverlayFactory(std::make_shared<bool>(succeed_acquire));
}

void ExpectCreateOverlay(JNIMock& jni) {
  EXPECT_CALL(jni, MaybeResizeSurfaceView(_, _)).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, sealFrameTransactions()).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, swapTransaction()).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, onEndFrame2()).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, showOverlaySurface2()).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, hideOverlaySurface2()).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, onDisplayPlatformView2(_, _, _, _, _, _, _, _))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(jni, hidePlatformView2(_)).Times(::testing::AnyNumber());
  EXPECT_CALL(jni, createOverlaySurface2(_, _))
      .Times(::testing::AnyNumber())
      .WillRepeatedly([]() {
        auto window = fml::MakeRefCounted<AndroidNativeWindow>(
            nullptr, /*is_fake_window=*/true);
        return std::make_unique<PlatformViewAndroidJNI::OverlayMetadata>(
            0, window);
      });
}

void DrainLoop() {
  fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
}

}  // namespace

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     RequestsMutatorsOnlyAfterPlatformViewVisited) {
  auto embedder = MakeEmbedder();
  EXPECT_FALSE(embedder->ShouldReceiveBackdropFilterMutators());

  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  EXPECT_TRUE(embedder->ShouldReceiveBackdropFilterMutators());

  embedder->CancelFrame();
  EXPECT_FALSE(embedder->ShouldReceiveBackdropFilterMutators());
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     LeavesFiltersToFlutterWithoutNativeBlur) {
  auto embedder = MakeEmbedder();
  embedder->SetNativeBackdropBlurSupportedForTesting(false);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));

  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(50, 50, 150, 150)), DprStack());

  EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());
  EXPECT_TRUE(embedder->GetBackdropOverlayRectsForTesting().empty());
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     IgnoresFiltersWithoutViewsOrOverlap) {
  auto embedder = MakeEmbedder();
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());

  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(200, 200, 300, 300)), DprStack());
  EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());
  EXPECT_TRUE(embedder->GetBackdropOverlayRectsForTesting().empty());
}

TEST(AndroidExternalViewEmbedder2BackdropBlur, CollectsBlurInDevicePixels) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));

  const DlRect filter = DeviceRect(DlRect::MakeLTRB(50, 50, 150, 150));
  embedder->PushBackdropFilterToVisitedPlatformViews(Blur(5), filter,
                                                     DprStack());

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[0], 100.0f);
  EXPECT_FLOAT_EQ(blurs[1], 100.0f);
  EXPECT_FLOAT_EQ(blurs[2], 300.0f);
  EXPECT_FLOAT_EQ(blurs[3], 300.0f);
  EXPECT_FLOAT_EQ(blurs[4], 10.0f);  // sigma * dpr
  EXPECT_FLOAT_EQ(blurs[5], 1.0f);   // alpha
  for (size_t i = 6; i < kFields; ++i) {
    EXPECT_FLOAT_EQ(blurs[i], 0.0f);
  }
  EXPECT_EQ(embedder->GetBackdropOverlayRectsForTesting().at(1), filter);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     LegacyTwoArgPushAppliesDevicePixelRatio) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));

  embedder->PushFilterToVisitedPlatformViews(
      Blur(6), DeviceRect(DlRect::MakeLTRB(0, 0, 50, 50)));
  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[4], 12.0f);
  EXPECT_FLOAT_EQ(blurs[5], 1.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SkipsZeroAndNonFiniteSigmaAndZeroOpacity) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  const DlRect filter = DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100));

  embedder->PushBackdropFilterToVisitedPlatformViews(RawBlur(0), filter,
                                                     DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(RawBlur(-1), filter,
                                                     DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      RawBlur(std::numeric_limits<float>::quiet_NaN()), filter, DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      RawBlur(std::numeric_limits<float>::infinity()), filter, DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(std::numeric_limits<float>::max()), filter, DprStack());

  MutatorsStack zero_scale = DprStack();
  zero_scale.PushTransform(DlMatrix::MakeScale({0.0f, 0.0f, 1.0f}));
  embedder->PushBackdropFilterToVisitedPlatformViews(Blur(5), filter,
                                                     zero_scale);

  MutatorsStack zero_alpha = DprStack();
  zero_alpha.PushOpacity(0);
  embedder->PushBackdropFilterToVisitedPlatformViews(Blur(5), filter,
                                                     zero_alpha);

  EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());
  EXPECT_TRUE(embedder->GetBackdropOverlayRectsForTesting().empty());
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     HugeFiniteRadiiClampProportionallyWithoutOverflow) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));

  // Large radii that remain finite inside DlRoundRect::MakeRectRadii (Impeller
  // itself clamps 2e38f + 2e38f in float to 0), then scale past 2e38 in device
  // space and intersect down to the 1000x2000 frame bounds.
  impeller::RoundingRadii radii;
  radii.top_left = DlSize(1e38f, 1e38f);
  const DlRoundRect huge_rrect =
      DlRoundRect::MakeRectRadii(DlRect::MakeLTRB(0, 0, 1e38f, 1e38f), radii);
  ASSERT_FLOAT_EQ(huge_rrect.GetRadii().top_left.width, 1e38f);

  MutatorsStack stack = DprStack();
  stack.PushClipRRect(huge_rrect);
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DlRect::MakeLTRB(0, 0, 1000, 2000), stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[6], 1000.0f);
  EXPECT_FLOAT_EQ(blurs[7], 1000.0f);
  for (size_t i = 8; i < kFields; ++i) {
    EXPECT_FLOAT_EQ(blurs[i], 0.0f);
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur, MultipliesNestedOpacity) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  MutatorsStack stack = DprStack();
  stack.PushOpacity(128);
  stack.PushOpacity(128);
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  const float expected = DlColor::toOpacity(128) * DlColor::toOpacity(128);
  EXPECT_NEAR(blurs[5], expected, 1e-4f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     PreservesAsymmetricCornerRadiiInAndroidOrderAndHandlesScale) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

  impeller::RoundingRadii radii;
  radii.top_left = DlSize(1, 2);
  radii.top_right = DlSize(3, 4);
  radii.bottom_left = DlSize(5, 6);
  radii.bottom_right = DlSize(7, 8);
  const DlRoundRect rrect =
      DlRoundRect::MakeRectRadii(DlRect::MakeLTRB(10, 20, 110, 120), radii);

  MutatorsStack stack = DprStack();
  stack.PushTransform(DlMatrix::MakeScale({1.5f, 2.0f, 1.0f}));
  stack.PushClipRRect(rrect);
  // Device bounds: [10*3, 20*4, 110*3, 120*4] = [30, 80, 330, 480].
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(4, 3), DlRect::MakeLTRB(30, 80, 330, 480), stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  // sigma = max(4 * 3.0, 3 * 4.0) = 12.0.
  EXPECT_FLOAT_EQ(blurs[4], 12.0f);
  // [tlX, tlY, trX, trY, blX, blY, brX, brY] scaled by (3.0, 4.0).
  EXPECT_FLOAT_EQ(blurs[6], 3.0f);
  EXPECT_FLOAT_EQ(blurs[7], 8.0f);
  EXPECT_FLOAT_EQ(blurs[8], 9.0f);
  EXPECT_FLOAT_EQ(blurs[9], 16.0f);
  EXPECT_FLOAT_EQ(blurs[10], 15.0f);
  EXPECT_FLOAT_EQ(blurs[11], 24.0f);
  EXPECT_FLOAT_EQ(blurs[12], 21.0f);
  EXPECT_FLOAT_EQ(blurs[13], 32.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     TransformAfterClipScalesSigmaWithoutRescalingClipRadii) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));

  MutatorsStack stack = DprStack();
  stack.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeLTRB(0, 0, 100, 100), 10, 10));
  stack.PushTransform(DlMatrix::MakeScale({2.0f, 2.0f, 1.0f}));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[4], 20.0f);  // 5 * dpr(2) * scale(2)
  EXPECT_FLOAT_EQ(blurs[6], 20.0f);  // 10 * dpr(2), not * scale(2)
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SupportsOvalAndRoundSuperellipseClips) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 300, 300));

  MutatorsStack oval_stack = DprStack();
  oval_stack.PushClipRRect(
      DlRoundRect::MakeOval(DlRect::MakeLTRB(0, 0, 100, 50)));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 50)), oval_stack);

  MutatorsStack rse_stack = DprStack();
  rse_stack.PushClipRSE(DlRoundSuperellipse::MakeRectXY(
      DlRect::MakeLTRB(0, 0, 100, 100), 15, 15));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), rse_stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), 2 * kFields);
  EXPECT_FLOAT_EQ(blurs[6], 100.0f);  // 50 * 2
  EXPECT_FLOAT_EQ(blurs[7], 50.0f);   // 25 * 2
  EXPECT_GT(blurs[kFields + 6], 0.0f);
  EXPECT_GT(blurs[kFields + 7], 0.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     FlattensClippedTopCornersWhileKeepingBottomCorners) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));

  // Partially scrolled off the top edge of the frame.
  const DlRect card = DlRect::MakeLTRB(50, -20, 150, 80);
  MutatorsStack stack = DprStack();
  stack.PushClipRRect(DlRoundRect::MakeRectXY(card, 12, 12));
  embedder->PushBackdropFilterToVisitedPlatformViews(Blur(5), DeviceRect(card),
                                                     stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[0], 100.0f);
  EXPECT_FLOAT_EQ(blurs[1], 0.0f);
  EXPECT_FLOAT_EQ(blurs[2], 300.0f);
  EXPECT_FLOAT_EQ(blurs[3], 160.0f);
  EXPECT_FLOAT_EQ(blurs[6], 0.0f);    // tlX flattened
  EXPECT_FLOAT_EQ(blurs[7], 0.0f);    // tlY flattened
  EXPECT_FLOAT_EQ(blurs[8], 0.0f);    // trX flattened
  EXPECT_FLOAT_EQ(blurs[9], 0.0f);    // trY flattened
  EXPECT_FLOAT_EQ(blurs[10], 24.0f);  // blX preserved
  EXPECT_FLOAT_EQ(blurs[11], 24.0f);  // blY preserved
  EXPECT_FLOAT_EQ(blurs[12], 24.0f);  // brX preserved
  EXPECT_FLOAT_EQ(blurs[13], 24.0f);  // brY preserved
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     NestedViewportClipFlattensClippedEdgeAndClampsRadii) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 300, 300));

  // Card is [0, 0, 100, 100] with r=40, clipped to bottom 10pt strip by
  // viewport.
  MutatorsStack stack = DprStack();
  stack.PushClipRect(DlRect::MakeLTRB(0, 90, 200, 200));
  stack.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeLTRB(0, 0, 100, 100), 40, 40));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 90, 100, 100)), stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), kFields);
  EXPECT_FLOAT_EQ(blurs[1], 180.0f);
  EXPECT_FLOAT_EQ(blurs[3], 200.0f);  // height = 20px
  EXPECT_FLOAT_EQ(blurs[6], 0.0f);
  EXPECT_FLOAT_EQ(blurs[8], 0.0f);
  // Bottom radii were 80px, clamped proportionally to height 20px.
  EXPECT_FLOAT_EQ(blurs[10], 20.0f);
  EXPECT_FLOAT_EQ(blurs[11], 20.0f);
  EXPECT_FLOAT_EQ(blurs[12], 20.0f);
  EXPECT_FLOAT_EQ(blurs[13], 20.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     RotatedTransformNegativeScaleAndClipPathDropCornerRadii) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 300, 300));

  MutatorsStack rotated = DprStack();
  rotated.PushTransform(DlMatrix::MakeTranslation({100, 100, 0}));
  rotated.PushTransform(DlMatrix::MakeRotationZ(impeller::Degrees(45)));
  rotated.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeLTRB(-20, -20, 20, 20), 10, 10));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 300, 300)), rotated);

  MutatorsStack flipped = DprStack();
  flipped.PushTransform(DlMatrix::MakeScale({-1.0f, 1.0f, 1.0f}));
  flipped.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeLTRB(-100, 0, 0, 100), 12, 12));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), flipped);

  DlPathBuilder path_builder;
  path_builder.MoveTo({0, 50});
  path_builder.LineTo({50, 0});
  path_builder.LineTo({100, 50});
  path_builder.Close();
  MutatorsStack path_stack = DprStack();
  path_stack.PushClipPath(path_builder.TakePath());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 50)), path_stack);

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), 3 * kFields);
  for (size_t entry = 0; entry < 3; ++entry) {
    for (size_t i = 6; i < kFields; ++i) {
      EXPECT_FLOAT_EQ(blurs[entry * kFields + i], 0.0f);
    }
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SiblingClipDoesNotLeakAcrossMutatorStacks) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));

  MutatorsStack rounded = DprStack();
  rounded.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeLTRB(0, 0, 100, 100), 12, 12));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), rounded);

  // Sibling filter has no enclosing ClipRRect in its own stack.
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), 2 * kFields);
  EXPECT_FLOAT_EQ(blurs[6], 24.0f);
  EXPECT_FLOAT_EQ(blurs[kFields + 6], 0.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     ExtractsComposedCupertinoBlurAndDropsNonBlurs) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  const DlRect filter = DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100));

  embedder->PushBackdropFilterToVisitedPlatformViews(
      DlComposeImageFilter::Make(Saturation(), Blur(7)), filter, DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      DlComposeImageFilter::Make(Blur(9), Saturation()), filter, DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(Saturation(), filter,
                                                     DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      DlComposeImageFilter::Make(Blur(3), Blur(4)), filter, DprStack());

  const auto& blurs = embedder->GetBackdropBlursForTesting();
  ASSERT_EQ(blurs.size(), 2 * kFields);
  EXPECT_FLOAT_EQ(blurs[4], 14.0f);
  EXPECT_FLOAT_EQ(blurs[kFields + 4], 18.0f);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     UnionsOverlayRectsAndAttributesToMostRecentPlatformView) {
  auto embedder = MakeEmbedder();
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  AddPlatformView(*embedder, 2, DlRect::MakeLTRB(0, 200, 100, 300));

  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 50, 50)), DprStack());
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(60, 60, 90, 90)), DprStack());

  const auto& overlay_rects = embedder->GetBackdropOverlayRectsForTesting();
  ASSERT_EQ(overlay_rects.size(), 1u);
  EXPECT_EQ(overlay_rects.at(2), DeviceRect(DlRect::MakeLTRB(0, 0, 90, 90)));
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SubmitSkipsJniWhenNoBlursAndClearsOnceWhenRemoved) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());

  std::vector<std::pair<size_t, bool>> blur_calls;
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _))
      .WillRepeatedly(
          [&](const std::vector<float>& blurs, bool expected_supported) {
            blur_calls.emplace_back(blurs.size(), expected_supported);
            return true;
          });

  // Frame 1: pure Flutter, no blurs -> 0 JNI calls.
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  EXPECT_TRUE(blur_calls.empty());

  // Frame 2: PV, no blurs -> 0 JNI calls.
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  EXPECT_TRUE(blur_calls.empty());

  // Frame 3: PV + blur -> 1 JNI call with kFields floats, expected=true.
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ASSERT_EQ(blur_calls.size(), 1u);
  EXPECT_EQ(blur_calls[0], std::make_pair(kFields, true));

  // Frame 4: pure Flutter -> clears once with empty vector, expected=true.
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ASSERT_EQ(blur_calls.size(), 2u);
  EXPECT_EQ(blur_calls[1], std::make_pair(size_t{0}, true));

  // Frame 5: pure Flutter again -> no redundant clear call.
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  EXPECT_EQ(blur_calls.size(), 2u);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     OverlayAcquireFailureSuppressesBlursAndClearsPriorBlurs) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto succeed_acquire = std::make_shared<bool>(false);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory(succeed_acquire));

  // Frame 1: acquire fails before any blur was emitted -> no JNI call.
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  // Frame 2: acquire succeeds -> emits blur.
  *succeed_acquire = true;
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  // Frame 3: acquire fails after emitting blurs -> sends clear (empty, true).
  *succeed_acquire = false;
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::IsEmpty(), true))
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     ProbesAndRecoversWhenCrossWindowBlurReEnables) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());
  embedder->SetHasNativeBackdropBlurApiForTesting(true);
  embedder->SetNativeBackdropBlurSupportedForTesting(false);

  // Frame 1: no blur over PV -> does not probe.
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  // Frame 2: visible blur over PV while disabled -> probes once with empty
  // vector and expected_supported = false; platform reports re-enabled (true).
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::IsEmpty(), false))
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  // Frame 3: now collects and emits the blur with expected_supported = true.
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     WithoutNativeBlurApiSkipsMutatorsAndNeverCallsJni) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());
  embedder->SetHasNativeBackdropBlurApiForTesting(false);
  embedder->SetNativeBackdropBlurSupportedForTesting(false);

  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);

  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  EXPECT_FALSE(embedder->ShouldReceiveBackdropFilterMutators());

  const DlRect filter = DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushFilterToVisitedPlatformViews(Blur(5), filter);
  embedder->PushBackdropFilterToVisitedPlatformViews(Blur(5), filter,
                                                     DprStack());
  EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());
  EXPECT_TRUE(embedder->GetBackdropOverlayRectsForTesting().empty());

  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     StalePlatformTaskAfterTeardownSkipsOnBackdropBlurs) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());

  EXPECT_CALL(*jni, destroyOverlaySurface2()).Times(1);
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);

  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  // Posts platform task without draining the loop yet.
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  // Teardown runs synchronously via RunNowOrPostTask on the same thread before
  // the queued SubmitFlutterView platform task executes.
  embedder->Teardown();
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     StalePureFlutterClearTaskAfterTeardownSkipsOnBackdropBlurs) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());

  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  EXPECT_CALL(*jni, destroyOverlaySurface2()).Times(1);
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);
  // Queue a pure-Flutter clear task (!FrameHasPlatformLayers()), then tear down
  // before draining the platform loop.
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  embedder->Teardown();
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     TeardownWithoutOverlayRetiresProbeTaskAndResetsSupportGeneration) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  auto embedder = MakeEmbedder(jni, MakeOverlayFactory());
  embedder->SetHasNativeBackdropBlurApiForTesting(true);
  embedder->SetNativeBackdropBlurSupportedForTesting(false);

  // Disabled blur over PV with no overlay content: no overlay is allocated, yet
  // SubmitFlutterView queues an empty probe task.
  EXPECT_CALL(*jni, createOverlaySurface2(_, _)).Times(0);
  EXPECT_CALL(*jni, destroyOverlaySurface2()).Times(0);
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());

  // Teardown hits the !HasLayers() && !HasJavaOverlay() path in
  // DestroySurfaces(), retiring the stale probe task and resetting support back
  // to has_native_blur_api_ (true).
  embedder->Teardown();
  DrainLoop();
  ::testing::Mock::VerifyAndClearExpectations(jni.get());
  ExpectCreateOverlay(*jni);

  // Next frame starts optimistic and emits the blur with expected=true.
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  embedder->PrepareFlutterView(kFrameSize, kDpr);
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeNullFrame());
  DrainLoop();
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     WrapperForwardsBackdropFilterHooksOnlyForHcpp) {
  static AndroidContext android_context(AndroidRenderingAPI::kSoftware);
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);

  // Non-HCPP wrapper never requests mutators and ignores both Push* hooks.
  AndroidExternalViewEmbedderWrapper non_hcpp(
      /*meets_hcpp_criteria=*/false, android_context, jni, MakeOverlayFactory(),
      GetCurrentThreadTaskRunners());
  EXPECT_FALSE(non_hcpp.ShouldReceiveBackdropFilterMutators());
  non_hcpp.PrepareFlutterView(kFrameSize, kDpr);
  non_hcpp.PrerollCompositeEmbeddedView(
      1, std::make_unique<EmbeddedViewParams>(DlMatrix(), DlSize(100, 100),
                                              MutatorsStack()));
  non_hcpp.PushVisitedPlatformView(1);
  EXPECT_FALSE(non_hcpp.ShouldReceiveBackdropFilterMutators());
  non_hcpp.PushFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)));
  non_hcpp.PushBackdropFilterToVisitedPlatformViews(
      Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
  non_hcpp.CancelFrame();

  // HCPP wrapper forwards all three hooks to its inner embedder.
  AndroidExternalViewEmbedderWrapper hcpp(
      /*meets_hcpp_criteria=*/true, android_context, jni, MakeOverlayFactory(),
      GetCurrentThreadTaskRunners());
  EXPECT_FALSE(hcpp.ShouldReceiveBackdropFilterMutators());
  auto inner = MakeEmbedder(jni, MakeOverlayFactory());
  AndroidExternalViewEmbedder2* inner_ptr = inner.get();
  hcpp.SetHcppViewEmbedderForTesting(std::move(inner));
  EXPECT_FALSE(hcpp.ShouldReceiveBackdropFilterMutators());

  AddPlatformView(*inner_ptr, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  EXPECT_TRUE(hcpp.ShouldReceiveBackdropFilterMutators());

  hcpp.PushFilterToVisitedPlatformViews(
      Blur(4), DeviceRect(DlRect::MakeLTRB(0, 0, 50, 50)));
  hcpp.PushBackdropFilterToVisitedPlatformViews(
      Blur(6), DeviceRect(DlRect::MakeLTRB(50, 50, 100, 100)), DprStack());
  EXPECT_EQ(inner_ptr->GetBackdropBlursForTesting().size(), 2 * kFields);
}

struct RecordedSaveLayer {
  bool has_backdrop = false;
  bool renders_with_attributes = false;
  DlBlendMode blend_mode = DlBlendMode::kSrcOver;
  uint8_t alpha = 255;
};

struct RecordedRect {
  DlRect rect;
  DlColor color = DlColor::kBlack();
};

class SaveLayerRecorder final : public virtual DlOpReceiver,
                                public IgnoreAttributeDispatchHelper,
                                public IgnoreClipDispatchHelper,
                                public IgnoreTransformDispatchHelper,
                                public IgnoreDrawDispatchHelper {
 public:
  void setColor(DlColor color) override { color_ = color; }
  void setBlendMode(DlBlendMode mode) override { blend_mode_ = mode; }

  void saveLayer(const DlRect& bounds,
                 const SaveLayerOptions options,
                 const DlImageFilter* backdrop,
                 std::optional<int64_t> backdrop_id) override {
    save_layers.push_back(RecordedSaveLayer{
        .has_backdrop = backdrop != nullptr,
        .renders_with_attributes = options.renders_with_attributes(),
        .blend_mode = options.renders_with_attributes() ? blend_mode_
                                                        : DlBlendMode::kSrcOver,
        .alpha = static_cast<uint8_t>(
            options.renders_with_attributes() ? (color_.argb() >> 24) : 255),
    });
  }

  void drawRect(const DlRect& rect) override {
    rects.push_back(RecordedRect{.rect = rect, .color = color_});
  }

  void drawDisplayList(const sk_sp<DisplayList> display_list,
                       DlScalar opacity) override {
    if (!display_list) {
      return;
    }
    const DlColor saved_color = color_;
    const DlBlendMode saved_blend = blend_mode_;
    color_ = DlPaint::kDefaultColor;
    blend_mode_ = DlBlendMode::kSrcOver;
    display_list->Dispatch(*this);
    color_ = saved_color;
    blend_mode_ = saved_blend;
  }

  std::vector<RecordedSaveLayer> save_layers;
  std::vector<RecordedRect> rects;

 private:
  DlColor color_ = DlPaint::kDefaultColor;
  DlBlendMode blend_mode_ = DlBlendMode::kSrcOver;
};

std::unique_ptr<SurfaceFrame> MakeRecordingFrame(
    sk_sp<DisplayList>* out_display_list,
    const DlISize& size = kFrameSize) {
  SurfaceFrame::FramebufferInfo info;
  return std::make_unique<SurfaceFrame>(
      /*surface=*/nullptr, info,
      [out_display_list](const SurfaceFrame& frame, DlCanvas*) {
        *out_display_list = const_cast<SurfaceFrame&>(frame).BuildDisplayList();
        return true;
      },
      [](const SurfaceFrame&) { return true; }, size,
      /*context_result=*/nullptr, /*display_list_fallback=*/true);
}

std::shared_ptr<AndroidSurfaceFactory> MakeRecordingOverlayFactory(
    sk_sp<DisplayList>* out_overlay_dl) {
  return std::make_shared<FakeSurfaceFactory>([out_overlay_dl]() {
    auto surface_mock = std::make_unique<NiceMock<MockSurface>>();
    ON_CALL(*surface_mock, AcquireFrame(_))
        .WillByDefault([out_overlay_dl](const DlISize& size)
                           -> std::unique_ptr<SurfaceFrame> {
          return MakeRecordingFrame(out_overlay_dl, size);
        });
    auto android_surface = std::make_unique<AndroidSurfaceMock>();
    EXPECT_CALL(*android_surface, IsValid())
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, SetNativeWindow(_, _))
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, OnScreenSurfaceResize(_))
        .Times(::testing::AnyNumber())
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*android_surface, CreateGPUSurface(_))
        .WillOnce(Return(ByMove(std::move(surface_mock))));
    return android_surface;
  });
}

std::shared_ptr<DlImageFilter> OpaqueTintFilter() {
  const float matrix[20] = {
      1, 0, 0, 0, 0,  //
      0, 1, 0, 0, 0,  //
      0, 0, 1, 0, 0,  //
      0, 0, 0, 1, 255,
  };
  return DlColorFilterImageFilter::Make(DlColorFilter::MakeMatrix(matrix));
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SubtractsLaterPlatformViewsIntoDisjointStrips) {
  // 1. Partial corner overlap -> 2 L-shaped strips keeping outer corner radii
  // and flattening newly exposed cut edges.
  {
    auto jni = std::make_shared<JNIMock>();
    auto embedder = MakeEmbedder(jni, MakeOverlayFactory());
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));

    MutatorsStack stack = DprStack();
    stack.PushClipRRect(DlRoundRect::MakeRectXY(
        DlRect::MakeLTRB(0, 0, 100, 100), 12.0f, 12.0f));
    embedder->PushBackdropFilterToVisitedPlatformViews(
        Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), stack);

    // PV2 covers the bottom-right quadrant [100, 100, 250, 250] in device px.
    AddPlatformView(*embedder, 2, DlRect::MakeLTRB(50, 50, 125, 125));

    const auto& blurs = embedder->GetBackdropBlursForTesting();
    ASSERT_EQ(blurs.size(), 2 * kFields);
    // Top strip: [0, 0, 200, 100], keeps TL & TR (24), flattens BL & BR (0).
    EXPECT_FLOAT_EQ(blurs[0], 0.0f);
    EXPECT_FLOAT_EQ(blurs[1], 0.0f);
    EXPECT_FLOAT_EQ(blurs[2], 200.0f);
    EXPECT_FLOAT_EQ(blurs[3], 100.0f);
    EXPECT_FLOAT_EQ(blurs[6], 24.0f);
    EXPECT_FLOAT_EQ(blurs[8], 24.0f);
    EXPECT_FLOAT_EQ(blurs[10], 0.0f);
    EXPECT_FLOAT_EQ(blurs[12], 0.0f);
    // Left middle strip: [0, 100, 100, 200], keeps BL (24), flattens others.
    const size_t b1 = kFields;
    EXPECT_FLOAT_EQ(blurs[b1 + 0], 0.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 1], 100.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 2], 100.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 3], 200.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 6], 0.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 8], 0.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 10], 24.0f);
    EXPECT_FLOAT_EQ(blurs[b1 + 12], 0.0f);
  }

  // 2. Center hole -> 4 disjoint strips keeping all 4 outer corner radii.
  {
    auto jni = std::make_shared<JNIMock>();
    auto embedder = MakeEmbedder(jni, MakeOverlayFactory());
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));

    MutatorsStack stack = DprStack();
    stack.PushClipRRect(DlRoundRect::MakeRectXY(
        DlRect::MakeLTRB(0, 0, 100, 100), 10.0f, 10.0f));
    embedder->PushBackdropFilterToVisitedPlatformViews(
        Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), stack);
    AddPlatformView(*embedder, 2, DlRect::MakeLTRB(25, 25, 75, 75));

    const auto& blurs = embedder->GetBackdropBlursForTesting();
    ASSERT_EQ(blurs.size(), 4 * kFields);
    // Top keeps TL/TR, bottom keeps BL/BR, left/right middle are sharp.
    EXPECT_FLOAT_EQ(blurs[6], 20.0f);
    EXPECT_FLOAT_EQ(blurs[8], 20.0f);
    EXPECT_FLOAT_EQ(blurs[kFields + 10], 20.0f);
    EXPECT_FLOAT_EQ(blurs[kFields + 12], 20.0f);
    EXPECT_FLOAT_EQ(blurs[2 * kFields + 6], 0.0f);
    EXPECT_FLOAT_EQ(blurs[3 * kFields + 12], 0.0f);
  }

  // 3. Full coverage by PV2 -> 0 native blurs emitted on submit.
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(_, _)).Times(0);
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(
        Blur(5), DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DprStack());
    AddPlatformView(*embedder, 2, DlRect::MakeLTRB(0, 0, 100, 100));

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->Save();
    slice->ClipRect(DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)));
    slice->SaveLayer(DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), nullptr,
                     Blur(5).get());
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(10, 10, 50, 50)),
                    DlPaint(DlColor::kWhite()));
    slice->Restore();
    slice->Restore();

    EXPECT_TRUE(embedder->GetBackdropBlursForTesting().empty());
    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    ASSERT_NE(ov_dl, nullptr);
    SaveLayerRecorder ov_rec;
    ov_dl->Dispatch(ov_rec);
    EXPECT_TRUE(ov_rec.save_layers.empty());
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     StripsRedundantOverlayBackdropAndCullsBackgroundBackdrop) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));

  sk_sp<DisplayList> bg_dl;
  sk_sp<DisplayList> ov_dl;
  auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(50, 50, 150, 150));

  const DlRect over_pv = DeviceRect(DlRect::MakeLTRB(60, 60, 140, 140));
  const DlRect outside_pv = DeviceRect(DlRect::MakeLTRB(60, 400, 140, 480));
  auto blur = Blur(6);

  MutatorsStack stack = DprStack();
  stack.PushClipRect(DlRect::MakeLTRB(60, 60, 140, 140));
  embedder->PushBackdropFilterToVisitedPlatformViews(blur, over_pv, stack);

  DlCanvas* slice = embedder->CompositeEmbeddedView(1);
  // 1. Backdrop blur wholly over PV1 (should be culled on background, stripped
  //    to a plain save on overlay while keeping its child rect).
  slice->Save();
  slice->ClipRect(over_pv);
  slice->SaveLayer(over_pv, nullptr, blur.get(), /*backdrop_id=*/42);
  slice->DrawRect(DeviceRect(DlRect::MakeLTRB(70, 70, 130, 130)),
                  DlPaint(DlColor::kRed()));
  slice->Restore();
  slice->Restore();

  // 2. Backdrop blur completely outside PV1 (must remain on background).
  slice->Save();
  slice->ClipRect(outside_pv);
  slice->SaveLayer(outside_pv, nullptr, blur.get());
  // Reuse the same red color set inside the culled subtree to confirm
  // persistent DlOpReceiver paint attributes survive skipping.
  slice->DrawRect(DeviceRect(DlRect::MakeLTRB(70, 410, 130, 470)),
                  DlPaint(DlColor::kRed()));
  slice->Restore();
  slice->Restore();

  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeRecordingFrame(&bg_dl));
  DrainLoop();

  ASSERT_NE(bg_dl, nullptr);
  ASSERT_NE(ov_dl, nullptr);
  SaveLayerRecorder bg_rec;
  bg_dl->Dispatch(bg_rec);
  ASSERT_EQ(bg_rec.save_layers.size(), 1u);
  EXPECT_TRUE(bg_rec.save_layers[0].has_backdrop);
  ASSERT_EQ(bg_rec.rects.size(), 1u);
  EXPECT_EQ(bg_rec.rects[0].rect,
            DeviceRect(DlRect::MakeLTRB(70, 410, 130, 470)));
  EXPECT_EQ(bg_rec.rects[0].color, DlColor::kRed());

  SaveLayerRecorder ov_rec;
  ov_dl->Dispatch(ov_rec);
  EXPECT_TRUE(ov_rec.save_layers.empty());
  bool saw_child = false;
  for (const auto& r : ov_rec.rects) {
    if (r.rect == DeviceRect(DlRect::MakeLTRB(70, 70, 130, 130))) {
      saw_child = true;
    }
  }
  EXPECT_TRUE(saw_child);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     SwitchesOverlayBackdropToSrcOnlyWhenOpaqueAndIntersectingPriorDraw) {
  auto run_case = [](bool draw_prior_overlapping, bool draw_prior_disjoint,
                     const DlPaint* layer_paint, bool wrap_translucent_parent,
                     const std::shared_ptr<DlImageFilter>& filter) {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    const DlRect blur_rect = DeviceRect(DlRect::MakeLTRB(50, 50, 150, 150));
    MutatorsStack stack = DprStack();
    stack.PushClipRect(DlRect::MakeLTRB(50, 50, 150, 150));
    embedder->PushBackdropFilterToVisitedPlatformViews(filter, blur_rect,
                                                       stack);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    if (draw_prior_overlapping) {
      slice->DrawRect(DeviceRect(DlRect::MakeLTRB(80, 80, 120, 120)),
                      DlPaint(DlColor::kCyan()));
    }
    if (draw_prior_disjoint) {
      slice->DrawRect(DeviceRect(DlRect::MakeLTRB(350, 350, 390, 390)),
                      DlPaint(DlColor::kGreen()));
    }
    if (wrap_translucent_parent) {
      DlPaint parent_paint;
      parent_paint.setAlpha(128);
      slice->SaveLayer(std::nullopt, &parent_paint);
    }
    slice->Save();
    slice->ClipRect(blur_rect);
    slice->SaveLayer(blur_rect, layer_paint, filter.get());
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(60, 60, 140, 140)),
                    DlPaint(DlColor::kWhite().withAlpha(64)));
    slice->Restore();
    slice->Restore();
    if (wrap_translucent_parent) {
      slice->Restore();
    }

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    if (ov_dl) {
      ov_dl->Dispatch(rec);
    }
    return rec;
  };

  auto blur = Blur(6);
  // Disjoint prior draw -> still stripped.
  {
    auto rec = run_case(false, true, nullptr, false, blur);
    EXPECT_TRUE(rec.save_layers.empty());
  }
  // Empty overlay with alpha < 255 -> strips backdrop, preserves alpha layer.
  {
    DlPaint p;
    p.setAlpha(128);
    auto rec = run_case(false, false, &p, false, blur);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_FALSE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].alpha, 128);
  }
  // Empty overlay with filter that modifies transparent black -> kept.
  {
    auto tinted = DlComposeImageFilter::Make(OpaqueTintFilter(), blur);
    auto rec = run_case(false, false, nullptr, false, tinted);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
  }
  // Overlapping prior draw + opaque kSrcOver -> kept and switched to kSrc.
  {
    auto rec = run_case(true, false, nullptr, false, blur);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrc);
  }
  // Overlapping prior draw + alpha < 255 -> kept with kSrcOver (not kSrc).
  {
    DlPaint p;
    p.setAlpha(128);
    auto rec = run_case(true, false, &p, false, blur);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrcOver);
  }
  // Overlapping prior draw + custom kMultiply -> kept with kMultiply.
  {
    DlPaint p;
    p.setBlendMode(DlBlendMode::kMultiply);
    auto rec = run_case(true, false, &p, false, blur);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kMultiply);
  }
  // Overlapping prior draw + enclosing translucent parent -> kept kSrcOver.
  {
    auto rec = run_case(true, false, nullptr, true, blur);
    ASSERT_EQ(rec.save_layers.size(), 2u);
    EXPECT_TRUE(rec.save_layers[1].has_backdrop);
    EXPECT_EQ(rec.save_layers[1].blend_mode, DlBlendMode::kSrcOver);
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     TracksDrawnOverlayContentAcrossSlices) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  sk_sp<DisplayList> bg_dl;
  sk_sp<DisplayList> ov_dl;
  auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 200, 200));
  // Partially overlapping PV2 leaves slice 1's [20, 20, 80, 80] draw visibly
  // outside PV2's difference clip.
  AddPlatformView(*embedder, 2, DlRect::MakeLTRB(100, 0, 200, 200));

  // Slice 1 draws into the overlay without a blur of its own.
  embedder->CompositeEmbeddedView(1)->DrawRect(
      DeviceRect(DlRect::MakeLTRB(20, 20, 80, 80)), DlPaint(DlColor::kBlue()));

  // Slice 2 adds a native blur over the same region -> must keep blur w/ kSrc.
  const DlRect blur_rect = DeviceRect(DlRect::MakeLTRB(10, 10, 150, 100));
  auto blur = Blur(5);
  MutatorsStack stack = DprStack();
  stack.PushClipRect(DlRect::MakeLTRB(10, 10, 150, 100));
  embedder->PushBackdropFilterToVisitedPlatformViews(blur, blur_rect, stack);
  DlCanvas* slice2 = embedder->CompositeEmbeddedView(2);
  slice2->Save();
  slice2->ClipRect(blur_rect);
  slice2->SaveLayer(blur_rect, nullptr, blur.get());
  slice2->Restore();
  slice2->Restore();

  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeRecordingFrame(&bg_dl));
  DrainLoop();

  ASSERT_NE(ov_dl, nullptr);
  SaveLayerRecorder rec;
  ov_dl->Dispatch(rec);
  ASSERT_EQ(rec.save_layers.size(), 1u);
  EXPECT_TRUE(rec.save_layers[0].has_backdrop);
  EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrc);
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     DrawDisplayListUsesBoundedAndUnboundedMetadata) {
  auto run_dl = [](const sk_sp<DisplayList>& child_dl) {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    const DlRect blur_rect = DeviceRect(DlRect::MakeLTRB(50, 50, 150, 150));
    auto blur = Blur(5);
    MutatorsStack stack = DprStack();
    stack.PushClipRect(DlRect::MakeLTRB(50, 50, 150, 150));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur, blur_rect, stack);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->DrawDisplayList(child_dl, 1.0f);
    slice->Save();
    slice->ClipRect(blur_rect);
    slice->SaveLayer(blur_rect, nullptr, blur.get());
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    if (ov_dl) {
      ov_dl->Dispatch(rec);
    }
    return rec;
  };

  // Disjoint bounded child DisplayList -> must still strip blur.
  {
    DisplayListBuilder b(DlRect::MakeLTRB(0, 0, 800, 800));
    b.DrawRect(DeviceRect(DlRect::MakeLTRB(300, 300, 360, 360)),
               DlPaint(DlColor::kGreen()));
    auto rec = run_dl(b.Build());
    EXPECT_TRUE(rec.save_layers.empty());
  }
  // Overlapping bounded child DisplayList -> must keep blur with kSrc.
  {
    DisplayListBuilder b(DlRect::MakeLTRB(0, 0, 800, 800));
    b.DrawRect(DeviceRect(DlRect::MakeLTRB(70, 70, 120, 120)),
               DlPaint(DlColor::kCyan()));
    auto rec = run_dl(b.Build());
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrc);
  }
  // Unbounded child DisplayList (DrawColor) -> must keep blur with kSrc.
  {
    DisplayListBuilder b(DlRect::MakeLTRB(0, 0, 800, 800));
    b.DrawColor(DlColor::kBlack().withAlpha(64), DlBlendMode::kSrcOver);
    auto rec = run_dl(b.Build());
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrc);
  }
  // Non-modifying child DisplayList (kClear only) -> must strip blur.
  {
    DisplayListBuilder b(DlRect::MakeLTRB(0, 0, 800, 800));
    DlPaint p;
    p.setBlendMode(DlBlendMode::kClear);
    b.DrawRect(DeviceRect(DlRect::MakeLTRB(70, 70, 120, 120)), p);
    auto rec = run_dl(b.Build());
    EXPECT_TRUE(rec.save_layers.empty());
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     RewriterHandlesChainedBlursImageFilterHaloGroupedAndNestedSubpass) {
  // 1. Chained blurs: blur 1 spreads prior draw across [0, 0, 200, 200], so
  //    blur 2 over [130, 0, 250, 200] (disjoint from the raw rect) stays kept.
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(2 * kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    auto blur1 = Blur(20);
    auto blur2 = Blur(5);
    const DlRect r1 = DeviceRect(DlRect::MakeLTRB(0, 0, 200, 200));
    const DlRect r2 = DeviceRect(DlRect::MakeLTRB(130, 0, 250, 200));
    MutatorsStack s1 = DprStack();
    s1.PushClipRect(DlRect::MakeLTRB(0, 0, 200, 200));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur1, r1, s1);
    MutatorsStack s2 = DprStack();
    s2.PushClipRect(DlRect::MakeLTRB(130, 0, 250, 200));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur2, r2, s2);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(0, 0, 50, 200)),
                    DlPaint(DlColor::kRed()));
    slice->Save();
    slice->ClipRect(r1);
    slice->SaveLayer(r1, nullptr, blur1.get());
    slice->Restore();
    slice->Restore();

    slice->Save();
    slice->ClipRect(r2);
    slice->SaveLayer(r2, nullptr, blur2.get());
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    ov_dl->Dispatch(rec);
    ASSERT_EQ(rec.save_layers.size(), 2u);
    EXPECT_TRUE(rec.save_layers[0].has_backdrop);
    EXPECT_TRUE(rec.save_layers[1].has_backdrop);
    EXPECT_EQ(rec.save_layers[1].blend_mode, DlBlendMode::kSrc);
  }

  // 2. SaveLayer with imageFilter and explicit tight bounds still marks its
  //    outer cull rect so a later blur overlapping the halo stays kept.
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    auto blur = Blur(5);
    const DlRect blur_rect = DeviceRect(DlRect::MakeLTRB(120, 0, 200, 100));
    MutatorsStack s = DprStack();
    s.PushClipRect(DlRect::MakeLTRB(120, 0, 200, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur, blur_rect, s);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    DlPaint img_paint;
    img_paint.setImageFilter(Blur(20));
    slice->SaveLayer(DeviceRect(DlRect::MakeLTRB(0, 0, 50, 100)), &img_paint);
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(0, 0, 50, 100)),
                    DlPaint(DlColor::kBlue()));
    slice->Restore();

    slice->Save();
    slice->ClipRect(blur_rect);
    slice->SaveLayer(blur_rect, nullptr, blur.get());
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    ov_dl->Dispatch(rec);
    ASSERT_EQ(rec.save_layers.size(), 2u);
    EXPECT_TRUE(rec.save_layers[1].has_backdrop);
    EXPECT_EQ(rec.save_layers[1].blend_mode, DlBlendMode::kSrc);
  }

  // 3. Grouped backdrop (backdrop_id present) keeps kSrcOver so it cannot
  //    erase intervening draws against a cached pre-group snapshot.
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(2 * kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    auto blur = Blur(5);
    const DlRect r1 = DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100));
    const DlRect r2 = DeviceRect(DlRect::MakeLTRB(200, 0, 300, 100));
    MutatorsStack s1 = DprStack();
    s1.PushClipRect(DlRect::MakeLTRB(0, 0, 100, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur, r1, s1);
    MutatorsStack s2 = DprStack();
    s2.PushClipRect(DlRect::MakeLTRB(200, 0, 300, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur, r2, s2);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(20, 20, 40, 40)),
                    DlPaint(DlColor::kRed()));
    slice->Save();
    slice->ClipRect(r1);
    slice->SaveLayer(r1, nullptr, blur.get(), /*backdrop_id=*/7);
    slice->Restore();
    slice->Restore();

    // Intervening widget inside r2 drawn after member 1.
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(220, 20, 280, 80)),
                    DlPaint(DlColor::kGreen()));
    slice->Save();
    slice->ClipRect(r2);
    slice->SaveLayer(r2, nullptr, blur.get(), /*backdrop_id=*/7);
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    ov_dl->Dispatch(rec);
    ASSERT_EQ(rec.save_layers.size(), 2u);
    EXPECT_EQ(rec.save_layers[0].blend_mode, DlBlendMode::kSrcOver);
    EXPECT_EQ(rec.save_layers[1].blend_mode, DlBlendMode::kSrcOver);
  }

  // 4. Nested backdrop filter or max_content_blend_mode > kSrcOver prevents
  //    folding the stripped outer SaveLayer down to a plain Save.
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    auto outer_blur = Blur(5);
    auto inner_non_blur = OpaqueTintFilter();
    const DlRect r = DeviceRect(DlRect::MakeLTRB(150, 0, 250, 100));
    MutatorsStack s = DprStack();
    s.PushClipRect(DlRect::MakeLTRB(150, 0, 250, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(outer_blur, r, s);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->Save();
    slice->ClipRect(r);
    slice->SaveLayer(r, nullptr, outer_blur.get());
    slice->SaveLayer(r, nullptr, inner_non_blur.get());
    slice->Restore();
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    ov_dl->Dispatch(rec);
    ASSERT_EQ(rec.save_layers.size(), 2u);
    EXPECT_FALSE(rec.save_layers[0].has_backdrop);
    EXPECT_TRUE(rec.save_layers[1].has_backdrop);
  }
  {
    auto jni = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni);
    EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
        .WillOnce(Return(true));
    sk_sp<DisplayList> bg_dl;
    sk_sp<DisplayList> ov_dl;
    auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
    AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 400, 400));

    auto blur = Blur(5);
    const DlRect r = DeviceRect(DlRect::MakeLTRB(150, 0, 250, 100));
    MutatorsStack s = DprStack();
    s.PushClipRect(DlRect::MakeLTRB(150, 0, 250, 100));
    embedder->PushBackdropFilterToVisitedPlatformViews(blur, r, s);

    DlCanvas* slice = embedder->CompositeEmbeddedView(1);
    slice->Save();
    slice->ClipRect(r);
    slice->SaveLayer(r, nullptr, blur.get());
    DlPaint mult(DlColor::kRed());
    mult.setBlendMode(DlBlendMode::kMultiply);
    slice->DrawRect(DeviceRect(DlRect::MakeLTRB(160, 10, 240, 90)), mult);
    slice->Restore();
    slice->Restore();

    embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                                MakeRecordingFrame(&bg_dl));
    DrainLoop();
    SaveLayerRecorder rec;
    ov_dl->Dispatch(rec);
    ASSERT_EQ(rec.save_layers.size(), 1u);
    EXPECT_FALSE(rec.save_layers[0].has_backdrop);
  }
}

TEST(AndroidExternalViewEmbedder2BackdropBlur,
     CullsBackgroundBackdropAcrossMultipleAdjacentCutouts) {
  auto jni = std::make_shared<JNIMock>();
  ExpectCreateOverlay(*jni);
  EXPECT_CALL(*jni, onBackdropBlurs2(::testing::SizeIs(kFields), true))
      .WillOnce(Return(true));
  sk_sp<DisplayList> bg_dl;
  sk_sp<DisplayList> ov_dl;
  auto embedder = MakeEmbedder(jni, MakeRecordingOverlayFactory(&ov_dl));
  AddPlatformView(*embedder, 1, DlRect::MakeLTRB(0, 0, 100, 100));
  AddPlatformView(*embedder, 2, DlRect::MakeLTRB(100, 0, 200, 100));

  // Slice 1 creates overlay cutout [0, 0, 200, 200] in device px.
  embedder->CompositeEmbeddedView(1)->DrawRect(
      DeviceRect(DlRect::MakeLTRB(0, 0, 100, 100)), DlPaint(DlColor::kRed()));

  // Slice 2 creates overlay cutout [200, 0, 400, 200], and paints a backdrop
  // blur spanning [100, 20, 300, 180] across both adjacent cutouts.
  const DlRect span = DeviceRect(DlRect::MakeLTRB(50, 10, 150, 90));
  auto blur = Blur(5);
  MutatorsStack s = DprStack();
  s.PushClipRect(DlRect::MakeLTRB(50, 10, 150, 90));
  embedder->PushBackdropFilterToVisitedPlatformViews(blur, span, s);
  DlCanvas* slice2 = embedder->CompositeEmbeddedView(2);
  slice2->DrawRect(DeviceRect(DlRect::MakeLTRB(100, 0, 200, 100)),
                   DlPaint(DlColor::kBlue()));
  slice2->Save();
  slice2->ClipRect(span);
  slice2->SaveLayer(span, nullptr, blur.get());
  slice2->Restore();
  slice2->Restore();

  embedder->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                              MakeRecordingFrame(&bg_dl));
  DrainLoop();
  SaveLayerRecorder bg_rec;
  bg_dl->Dispatch(bg_rec);
  EXPECT_TRUE(bg_rec.save_layers.empty());

  // Also cover the multi-cutout DlRegion path on the overlay canvas where
  // neither PV2 nor PV3 alone contains the blur rect, only their union does.
  {
    auto jni2 = std::make_shared<JNIMock>();
    ExpectCreateOverlay(*jni2);
    EXPECT_CALL(*jni2, onBackdropBlurs2(_, _)).Times(0);
    sk_sp<DisplayList> bg2;
    sk_sp<DisplayList> ov2;
    auto e2 = MakeEmbedder(jni2, MakeRecordingOverlayFactory(&ov2));
    AddPlatformView(*e2, 1, DlRect::MakeLTRB(0, 0, 200, 200));
    MutatorsStack s2 = DprStack();
    s2.PushClipRect(DlRect::MakeLTRB(50, 10, 150, 90));
    e2->PushBackdropFilterToVisitedPlatformViews(blur, span, s2);
    AddPlatformView(*e2, 2, DlRect::MakeLTRB(0, 0, 100, 100));
    AddPlatformView(*e2, 3, DlRect::MakeLTRB(100, 0, 200, 100));
    DlCanvas* sl = e2->CompositeEmbeddedView(1);
    sl->Save();
    sl->ClipRect(span);
    sl->SaveLayer(span, nullptr, blur.get());
    sl->Restore();
    sl->Restore();
    e2->SubmitFlutterView(kImplicitViewId, nullptr, nullptr,
                          MakeRecordingFrame(&bg2));
    DrainLoop();
    ASSERT_NE(ov2, nullptr);
    SaveLayerRecorder ov_rec;
    ov2->Dispatch(ov_rec);
    EXPECT_TRUE(ov_rec.save_layers.empty());
  }
}

}  // namespace testing
}  // namespace flutter

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/pattern_f_classifier.h"

#include "gtest/gtest.h"

namespace flutter {
namespace {

EmbeddedViewParams MakeParams(const DlMatrix& m,
                              DlSize size_pts,
                              MutatorsStack stack) {
  return EmbeddedViewParams(m, size_pts, std::move(stack));
}

TEST(PatternFClassifierTest, OpaqueTranslatedScaledUsesUnderlay) {
  MutatorsStack stack;
  DlMatrix m = DlMatrix::MakeTranslation({100.0f, 200.0f, 0.0f}) *
               DlMatrix::MakeScale({3.0f, 3.0f, 1.0f});
  stack.PushTransform(m);
  auto params = MakeParams(m, DlSize(200, 150), stack);
  auto res = ClassifyPatternFViews(
      {{.view_id = 1, .params = &params, .is_opaque_hint = true}},
      PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 1u);
  EXPECT_EQ(res[0].sink, PatternFSink::kUnderlaySc);
  EXPECT_FLOAT_EQ(res[0].opacity, 1.0f);
  EXPECT_FALSE(res[0].has_non_rect_clip);
}

TEST(PatternFClassifierTest, TranslucentViewUsesInline) {
  MutatorsStack stack;
  DlMatrix m = DlMatrix::MakeScale({2.0f, 2.0f, 1.0f});
  stack.PushTransform(m);
  auto params = MakeParams(m, DlSize(100, 100), stack);
  auto res = ClassifyPatternFViews(
      {{.view_id = 1, .params = &params, .is_opaque_hint = false}},
      PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 1u);
  EXPECT_EQ(res[0].sink, PatternFSink::kInlineImpeller);
}

TEST(PatternFClassifierTest, RotationAndNegativeScaleUseInline) {
  MutatorsStack s_rot;
  DlMatrix rot = DlMatrix::MakeRotationZ(impeller::Degrees(30.0f));
  s_rot.PushTransform(rot);
  auto p_rot = MakeParams(rot, DlSize(100, 100), s_rot);

  MutatorsStack s_flip;
  DlMatrix flip = DlMatrix::MakeScale({-1.0f, 1.0f, 1.0f});
  s_flip.PushTransform(flip);
  auto p_flip = MakeParams(flip, DlSize(100, 100), s_flip);

  auto res = ClassifyPatternFViews(
      {{.view_id = 1, .params = &p_rot}, {.view_id = 2, .params = &p_flip}},
      PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 2u);
  EXPECT_EQ(res[0].sink, PatternFSink::kInlineImpeller);
  EXPECT_EQ(res[1].sink, PatternFSink::kInlineImpeller);
}

TEST(PatternFClassifierTest, SingleOpaqueRRectAndOpacityUsesUnderlay) {
  MutatorsStack stack;
  DlMatrix m = DlMatrix::MakeTranslation({10.0f, 20.0f, 0.0f});
  stack.PushTransform(m);
  stack.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeWH(200, 200), 16.0f, 16.0f));
  stack.PushOpacity(128);
  auto params = MakeParams(m, DlSize(200, 200), stack);
  auto res = ClassifyPatternFViews({{.view_id = 1, .params = &params}},
                                   PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 1u);
  EXPECT_EQ(res[0].sink, PatternFSink::kUnderlaySc);
  EXPECT_TRUE(res[0].has_non_rect_clip);
  EXPECT_NEAR(res[0].opacity, 128.0f / 255.0f, 1e-3f);
  EXPECT_EQ(res[0].clip_bounds_px, DlRect::MakeXYWH(10, 20, 200, 200));
}

TEST(PatternFClassifierTest, OverlappingRRectOrOpacityDemotesSecondToInline) {
  MutatorsStack s1;
  DlMatrix m1 = DlMatrix::MakeTranslation({0.0f, 0.0f, 0.0f});
  s1.PushTransform(m1);
  auto p1 = MakeParams(m1, DlSize(200, 200), s1);

  MutatorsStack s2;
  DlMatrix m2 = DlMatrix::MakeTranslation({50.0f, 50.0f, 0.0f});
  s2.PushTransform(m2);
  s2.PushOpacity(128);
  auto p2 = MakeParams(m2, DlSize(200, 200), s2);

  MutatorsStack s3;
  DlMatrix m3 = DlMatrix::MakeTranslation({60.0f, 60.0f, 0.0f});
  s3.PushTransform(m3);
  s3.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeWH(200, 200), 12.0f, 12.0f));
  auto p3 = MakeParams(m3, DlSize(200, 200), s3);

  // Disjoint RRect stays underlay.
  MutatorsStack s4;
  DlMatrix m4 = DlMatrix::MakeTranslation({500.0f, 500.0f, 0.0f});
  s4.PushTransform(m4);
  s4.PushClipRRect(
      DlRoundRect::MakeRectXY(DlRect::MakeWH(200, 200), 12.0f, 12.0f));
  auto p4 = MakeParams(m4, DlSize(200, 200), s4);

  auto res = ClassifyPatternFViews({{.view_id = 1, .params = &p1},
                                    {.view_id = 2, .params = &p2},
                                    {.view_id = 3, .params = &p3},
                                    {.view_id = 4, .params = &p4}},
                                   PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 4u);
  EXPECT_EQ(res[0].sink, PatternFSink::kUnderlaySc);
  EXPECT_EQ(res[1].sink, PatternFSink::kInlineImpeller);
  EXPECT_EQ(res[2].sink, PatternFSink::kInlineImpeller);
  EXPECT_EQ(res[3].sink, PatternFSink::kUnderlaySc);
}

TEST(PatternFClassifierTest, OverlayBackdropFilterDemotesToInline) {
  MutatorsStack stack;
  auto params = MakeParams(DlMatrix(), DlSize(200, 200), stack);
  auto res = ClassifyPatternFViews(
      {{.view_id = 1, .params = &params, .has_overlay_backdrop_filter = true}},
      PatternFMode::kDual, 4);
  ASSERT_EQ(res.size(), 1u);
  EXPECT_EQ(res[0].sink, PatternFSink::kInlineImpeller);
}

TEST(PatternFClassifierTest, SurfaceViewAlwaysStaysUnderlay) {
  MutatorsStack stack;
  DlMatrix rot = DlMatrix::MakeRotationZ(impeller::Degrees(45.0f));
  stack.PushTransform(rot);
  auto params = MakeParams(rot, DlSize(200, 200), stack);
  auto res = ClassifyPatternFViews({{.view_id = 1,
                                     .params = &params,
                                     .has_surface_view = true,
                                     .is_opaque_hint = false,
                                     .has_overlay_backdrop_filter = true}},
                                   PatternFMode::kForceInline, 0);
  ASSERT_EQ(res.size(), 1u);
  EXPECT_EQ(res[0].sink, PatternFSink::kUnderlaySc);
}

TEST(PatternFClassifierTest, RespectsMaxUnderlayPlaneCap) {
  MutatorsStack s1, s2, s3;
  auto p1 =
      MakeParams(DlMatrix::MakeTranslation({0, 0, 0}), DlSize(50, 50), s1);
  auto p2 =
      MakeParams(DlMatrix::MakeTranslation({100, 0, 0}), DlSize(50, 50), s2);
  auto p3 =
      MakeParams(DlMatrix::MakeTranslation({200, 0, 0}), DlSize(50, 50), s3);
  auto res = ClassifyPatternFViews({{.view_id = 1, .params = &p1},
                                    {.view_id = 2, .params = &p2},
                                    {.view_id = 3, .params = &p3}},
                                   PatternFMode::kDual, 2);
  ASSERT_EQ(res.size(), 3u);
  EXPECT_EQ(res[0].sink, PatternFSink::kUnderlaySc);
  EXPECT_EQ(res[1].sink, PatternFSink::kUnderlaySc);
  EXPECT_EQ(res[2].sink, PatternFSink::kInlineImpeller);
}

}  // namespace
}  // namespace flutter

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.doAnswer;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;

import android.view.SurfaceHolder;
import io.flutter.Build.API_LEVELS;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.renderer.FlutterUiDisplayListener;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

@RunWith(RobolectricTestRunner.class)
public class SurfaceHolderCallbackCompatTest {

  @Test
  @Config(minSdk = API_LEVELS.FLUTTER_MIN, maxSdk = API_LEVELS.API_25)
  public void onAttachToRendererShouldRemoveListenerBelowApi26() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onAttachToRenderer(null);
    verify(fakeFlutterRenderer, times(1)).removeIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void onAttachToRendererShouldNotRemoveListenerApi26OrAbove() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onAttachToRenderer(null);
    verify(fakeFlutterRenderer, never()).removeIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.FLUTTER_MIN, maxSdk = API_LEVELS.API_25)
  public void onResumeShouldAddListenerBelowApi26() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onResume();
    verify(fakeFlutterRenderer, times(1)).addIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void onResumeShouldAddListenerOnApi26OrAbove() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onResume();
    verify(fakeFlutterRenderer, never()).addIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.FLUTTER_MIN, maxSdk = API_LEVELS.API_25)
  public void onDetachFromRendererShouldRemoveListenerAndSetAlphaBelowApi26() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onDetachFromRenderer();
    verify(fakeFlutterRenderer, times(1)).removeIsDisplayingFlutterUiListener(test.alphaCallback);
    verify(fakeSurfaceView, times(2)).setAlpha(0.0f);
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void onDetachFromRendererShouldNotRemoveListenerOnApi26OrAbove() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.onDetachFromRenderer();
    verify(fakeFlutterRenderer, never()).removeIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.FLUTTER_MIN, maxSdk = API_LEVELS.API_25)
  public void alphaCallbackShouldSetAlphaOnSurfaceViewBelowApi26() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    test.alphaCallback.onFlutterUiDisplayed();
    verify(fakeSurfaceView, times(1)).setAlpha(0.0f);
    verify(fakeSurfaceView, times(1)).setAlpha(1.0f);
    verify(fakeFlutterRenderer, times(1)).removeIsDisplayingFlutterUiListener(test.alphaCallback);
  }

  @Test
  @Config(minSdk = API_LEVELS.FLUTTER_MIN)
  public void testSurfaceHolderCallbackPassesThroughToInnerCallback() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolder.Callback innerCallback = mock(SurfaceHolder.Callback.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(innerCallback, fakeSurfaceView, fakeFlutterRenderer);
    test.surfaceCreated(null);
    verify(innerCallback, times(1)).surfaceCreated(null);
    test.surfaceChanged(null, 0, 0, 0);
    verify(innerCallback, times(1)).surfaceChanged(null, 0, 0, 0);
    test.surfaceDestroyed(null);
    verify(innerCallback, times(1)).surfaceDestroyed(null);
  }

  // A FlutterSurfaceView whose finishRedraw() runs the callback it is given, like the real one.
  private static FlutterSurfaceView mockSurfaceView() {
    FlutterSurfaceView fakeSurfaceView = mock(FlutterSurfaceView.class);
    doAnswer(
            invocation -> {
              ((Runnable) invocation.getArgument(0)).run();
              return null;
            })
        .when(fakeSurfaceView)
        .finishRedraw(any());
    return fakeSurfaceView;
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void surfaceRedrawNeededAsyncBuildsFrameAndFinishesDrawingOnceUiIsDisplayed() {
    FlutterSurfaceView fakeSurfaceView = mockSurfaceView();
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    Runnable finishDrawing = mock(Runnable.class);
    assertFalse(test.isRedrawPending());

    test.surfaceRedrawNeededAsync(null, finishDrawing);

    // The framework waits for the redraw, so the frame is built without waiting for a vsync.
    ArgumentCaptor<FlutterUiDisplayListener> listenerCaptor =
        ArgumentCaptor.forClass(FlutterUiDisplayListener.class);
    verify(fakeFlutterRenderer, times(1)).addIsDisplayingFlutterUiListener(listenerCaptor.capture());
    verify(fakeSurfaceView, times(1)).ensureFirstFrameInFlight();
    verify(finishDrawing, never()).run();
    assertTrue(test.isRedrawPending());

    listenerCaptor.getValue().onFlutterUiDisplayed();
    verify(finishDrawing, times(1)).run();
    assertFalse(test.isRedrawPending());

    // A repeated notification does not finish drawing a second time.
    listenerCaptor.getValue().onFlutterUiDisplayed();
    verify(finishDrawing, times(1)).run();
    assertFalse(test.isRedrawPending());
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void surfaceRedrawNeededAsyncFinishesDrawingImmediatelyWhenUiIsAlreadyDisplayed() {
    FlutterSurfaceView fakeSurfaceView = mockSurfaceView();
    FlutterRenderer fakeFlutterRenderer = mock(FlutterRenderer.class);
    // A FlutterRenderer that already displays Flutter UI notifies new listeners right away.
    doAnswer(
            invocation -> {
              ((FlutterUiDisplayListener) invocation.getArgument(0)).onFlutterUiDisplayed();
              return null;
            })
        .when(fakeFlutterRenderer)
        .addIsDisplayingFlutterUiListener(any());
    SurfaceHolderCallbackCompat test =
        new SurfaceHolderCallbackCompat(null, fakeSurfaceView, fakeFlutterRenderer);
    Runnable finishDrawing = mock(Runnable.class);

    test.surfaceRedrawNeededAsync(null, finishDrawing);

    verify(finishDrawing, times(1)).run();
    verify(fakeSurfaceView, never()).ensureFirstFrameInFlight();
    assertFalse(test.isRedrawPending());
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void surfaceRedrawNeededAsyncIsNotPendingWithoutRenderer() {
    FlutterSurfaceView fakeSurfaceView = mockSurfaceView();
    SurfaceHolderCallbackCompat test = new SurfaceHolderCallbackCompat(null, fakeSurfaceView, null);
    Runnable finishDrawing = mock(Runnable.class);

    test.surfaceRedrawNeededAsync(null, finishDrawing);

    verify(finishDrawing, never()).run();
    verify(fakeSurfaceView, never()).ensureFirstFrameInFlight();
    assertFalse(test.isRedrawPending());
  }
}

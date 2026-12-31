// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.mutatorsstack;

import static android.view.View.OnFocusChangeListener;
import static junit.framework.TestCase.*;
import static org.mockito.Mockito.*;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.accessibility.AccessibilityEvent;
import android.widget.FrameLayout;
import androidx.annotation.Nullable;
import androidx.test.core.app.ApplicationProvider;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.android.AndroidTouchProcessor;
import java.util.ArrayList;
import java.util.List;
import org.junit.After;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.Robolectric;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;

@RunWith(AndroidJUnit4.class)
public class FlutterMutatorViewTest {
  private final Context ctx = ApplicationProvider.getApplicationContext();
  private final List<ActivityController<Activity>> activityControllers = new ArrayList<>();

  @After
  public void tearDownActivities() {
    for (int i = activityControllers.size() - 1; i >= 0; i--) {
      activityControllers.get(i).pause().stop().destroy();
    }
    activityControllers.clear();
  }

  @Test
  public void canDragViews() {
    final AndroidTouchProcessor touchProcessor = mock(AndroidTouchProcessor.class);
    final FlutterMutatorView view = new FlutterMutatorView(ctx, 1.0f, touchProcessor);
    final FlutterMutatorsStack mutatorStack = mock(FlutterMutatorsStack.class);

    assertTrue(view.onInterceptTouchEvent(mock(MotionEvent.class)));

    {
      view.readyToDisplay(mutatorStack, /*left=*/ 1, /*top=*/ 2, /*width=*/ 0, /*height=*/ 0);
      view.layout(1, 2, 1, 2);
      view.onTouchEvent(MotionEvent.obtain(0, 0, MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0));
      final ArgumentCaptor<Matrix> matrixCaptor = ArgumentCaptor.forClass(Matrix.class);
      verify(touchProcessor).onTouchEvent(any(), matrixCaptor.capture());

      final Matrix screenMatrix = new Matrix();
      screenMatrix.postTranslate(1, 2);
      assertEquals(matrixCaptor.getValue(), screenMatrix);
    }

    reset(touchProcessor);

    {
      view.readyToDisplay(mutatorStack, /*left=*/ 3, /*top=*/ 4, /*width=*/ 0, /*height=*/ 0);
      view.layout(3, 4, 3, 4);
      view.onTouchEvent(MotionEvent.obtain(0, 0, MotionEvent.ACTION_MOVE, 0.0f, 0.0f, 0));
      final ArgumentCaptor<Matrix> matrixCaptor = ArgumentCaptor.forClass(Matrix.class);
      verify(touchProcessor).onTouchEvent(any(), matrixCaptor.capture());

      final Matrix screenMatrix = new Matrix();
      screenMatrix.postTranslate(3, 4);
      assertEquals(matrixCaptor.getValue(), screenMatrix);
    }

    reset(touchProcessor);

    {
      view.readyToDisplay(mutatorStack, /*left=*/ 5, /*top=*/ 6, /*width=*/ 0, /*height=*/ 0);
      view.layout(5, 6, 5, 6);
      view.onTouchEvent(MotionEvent.obtain(0, 0, MotionEvent.ACTION_MOVE, 0.0f, 0.0f, 0));
      final ArgumentCaptor<Matrix> matrixCaptor = ArgumentCaptor.forClass(Matrix.class);
      verify(touchProcessor).onTouchEvent(any(), matrixCaptor.capture());

      final Matrix screenMatrix = new Matrix();
      screenMatrix.postTranslate(5, 6);
      assertEquals(matrixCaptor.getValue(), screenMatrix);
    }

    reset(touchProcessor);

    {
      view.readyToDisplay(mutatorStack, /*left=*/ 7, /*top=*/ 8, /*width=*/ 0, /*height=*/ 0);
      view.layout(7, 8, 7, 8);
      view.onTouchEvent(MotionEvent.obtain(0, 0, MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0));
      final ArgumentCaptor<Matrix> matrixCaptor = ArgumentCaptor.forClass(Matrix.class);
      verify(touchProcessor).onTouchEvent(any(), matrixCaptor.capture());

      final Matrix screenMatrix = new Matrix();
      screenMatrix.postTranslate(7, 8);
      assertEquals(matrixCaptor.getValue(), screenMatrix);
    }
  }

  @Test
  public void focusChangeListener_hasFocus() {
    final ViewTreeObserver viewTreeObserver = mock(ViewTreeObserver.class);
    when(viewTreeObserver.isAlive()).thenReturn(true);

    final FlutterMutatorView view =
        new FlutterMutatorView(ctx) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return viewTreeObserver;
          }

          @Override
          public boolean hasFocus() {
            return true;
          }
        };

    final OnFocusChangeListener focusListener = mock(OnFocusChangeListener.class);
    view.setOnDescendantFocusChangeListener(focusListener);

    final ArgumentCaptor<ViewTreeObserver.OnGlobalFocusChangeListener> focusListenerCaptor =
        ArgumentCaptor.forClass(ViewTreeObserver.OnGlobalFocusChangeListener.class);
    verify(viewTreeObserver).addOnGlobalFocusChangeListener(focusListenerCaptor.capture());

    focusListenerCaptor.getValue().onGlobalFocusChanged(null, null);
    verify(focusListener).onFocusChange(view, true);
  }

  @Test
  public void focusChangeListener_doesNotHaveFocus() {
    final ViewTreeObserver viewTreeObserver = mock(ViewTreeObserver.class);
    when(viewTreeObserver.isAlive()).thenReturn(true);

    final FlutterMutatorView view =
        new FlutterMutatorView(ctx) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return viewTreeObserver;
          }

          @Override
          public boolean hasFocus() {
            return false;
          }
        };

    final OnFocusChangeListener focusListener = mock(OnFocusChangeListener.class);
    view.setOnDescendantFocusChangeListener(focusListener);

    final ArgumentCaptor<ViewTreeObserver.OnGlobalFocusChangeListener> focusListenerCaptor =
        ArgumentCaptor.forClass(ViewTreeObserver.OnGlobalFocusChangeListener.class);
    verify(viewTreeObserver).addOnGlobalFocusChangeListener(focusListenerCaptor.capture());

    focusListenerCaptor.getValue().onGlobalFocusChanged(null, null);
    verify(focusListener).onFocusChange(view, false);
  }

  @Test
  public void focusChangeListener_viewTreeObserverIsAliveFalseDoesNotThrow() {
    final FlutterMutatorView view =
        new FlutterMutatorView(ctx) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            final ViewTreeObserver viewTreeObserver = mock(ViewTreeObserver.class);
            when(viewTreeObserver.isAlive()).thenReturn(false);
            return viewTreeObserver;
          }
        };
    view.setOnDescendantFocusChangeListener(mock(OnFocusChangeListener.class));
  }

  @Test
  public void setOnDescendantFocusChangeListener_keepsSingleListener() {
    final ViewTreeObserver viewTreeObserver = mock(ViewTreeObserver.class);
    when(viewTreeObserver.isAlive()).thenReturn(true);

    final FlutterMutatorView view =
        new FlutterMutatorView(ctx) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return viewTreeObserver;
          }
        };

    assertNull(view.activeFocusListener);

    view.setOnDescendantFocusChangeListener(mock(OnFocusChangeListener.class));
    assertNotNull(view.activeFocusListener);

    final ViewTreeObserver.OnGlobalFocusChangeListener activeFocusListener =
        view.activeFocusListener;

    view.setOnDescendantFocusChangeListener(mock(OnFocusChangeListener.class));
    assertNotNull(view.activeFocusListener);

    verify(viewTreeObserver, times(1)).removeOnGlobalFocusChangeListener(activeFocusListener);
  }

  @Test
  public void unsetOnDescendantFocusChangeListener_removesActiveListener() {
    final ViewTreeObserver viewTreeObserver = mock(ViewTreeObserver.class);
    when(viewTreeObserver.isAlive()).thenReturn(true);

    final FlutterMutatorView view =
        new FlutterMutatorView(ctx) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return viewTreeObserver;
          }
        };

    assertNull(view.activeFocusListener);

    view.setOnDescendantFocusChangeListener(mock(OnFocusChangeListener.class));
    assertNotNull(view.activeFocusListener);

    final ViewTreeObserver.OnGlobalFocusChangeListener activeFocusListener =
        view.activeFocusListener;

    view.unsetOnDescendantFocusChangeListener();
    assertNull(view.activeFocusListener);

    view.unsetOnDescendantFocusChangeListener();
    verify(viewTreeObserver, times(1)).removeOnGlobalFocusChangeListener(activeFocusListener);
  }

  @Test
  @Config(
      shadows = {
        ShadowViewGroup.class,
      })
  public void ignoreAccessibilityEvents() {
    final FlutterMutatorView wrapperView = new FlutterMutatorView(ctx);

    final View embeddedView = mock(View.class);
    wrapperView.addView(embeddedView);

    when(embeddedView.getImportantForAccessibility())
        .thenReturn(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
    final boolean eventSent =
        wrapperView.requestSendAccessibilityEvent(embeddedView, mock(AccessibilityEvent.class));
    assertFalse(eventSent);
  }

  @Test
  public void onTouchEvent_delegatesToGestureTrackerAndRequestsUnbufferedOnMove() {
    final AndroidTouchProcessor touchProcessor = mock(AndroidTouchProcessor.class);
    final MotionEvent[] lastRequestedEvent = new MotionEvent[1];
    final FlutterMutatorView view =
        new FlutterMutatorView(ctx, 1.0f, touchProcessor) {
          @Override
          void requestUnbuffered(MotionEvent event) {
            lastRequestedEvent[0] = event;
          }
        };

    // Before Flutter wins the arena: touches are buffered.
    final MotionEvent downEvent =
        MotionEvent.obtain(100, 100, MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0);
    view.onTouchEvent(downEvent);
    assertTrue(view.isGestureActive());
    assertEquals(100, view.getCurrentDownTime());
    assertNull(lastRequestedEvent[0]);

    // Matching gestureId sets flutterWonGesture.
    view.onFlutterWonGesture(100);
    assertTrue(view.getFlutterWonGesture());

    // Subsequent move event triggers unbuffered dispatch.
    final MotionEvent moveEvent =
        MotionEvent.obtain(100, 101, MotionEvent.ACTION_MOVE, 10.0f, 10.0f, 0);
    view.onTouchEvent(moveEvent);
    assertEquals(moveEvent, lastRequestedEvent[0]);
    assertFalse(view.getFlutterWonGesture());
  }

  @Test
  public void opacityUpdatesAlphaWithoutChangingLayerType() {
    final List<Float> alphaCalls = new ArrayList<>();
    final List<Integer> layerTypeCalls = new ArrayList<>();
    final FlutterMutatorView view = newRecordingView(alphaCalls, layerTypeCalls);

    assertEquals(1.0f, view.getAlpha());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());

    // Initial opaque display does not call setAlpha or setLayerType.
    view.readyToDisplay(stackWithOpacity(1.0f), 0, 0, 100, 100);
    view.draw(new Canvas());
    assertEquals(1.0f, view.getAlpha());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertTrue(alphaCalls.isEmpty());
    assertTrue(layerTypeCalls.isEmpty());

    // Translucent opacity updates View alpha in readyToDisplay, not draw, without changing layer
    // type.
    view.readyToDisplay(stackWithOpacity(0.5f), 0, 0, 100, 100);
    assertEquals(0.5f, view.getAlpha());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertEquals(1, alphaCalls.size());
    assertEquals(0.5f, alphaCalls.get(0));
    assertTrue(layerTypeCalls.isEmpty());
    view.draw(new Canvas());
    assertEquals(1, alphaCalls.size());
    assertTrue(layerTypeCalls.isEmpty());

    // Repeating the same translucent opacity does not trigger redundant setAlpha calls.
    view.readyToDisplay(stackWithOpacity(0.5f), 0, 0, 100, 100);
    assertEquals(0.5f, view.getAlpha());
    assertEquals(1, alphaCalls.size());

    // Changing to another translucent opacity updates View alpha.
    view.readyToDisplay(stackWithOpacity(0.25f), 0, 0, 100, 100);
    assertEquals(0.25f, view.getAlpha());
    assertEquals(2, alphaCalls.size());
    assertEquals(0.25f, alphaCalls.get(1));

    // Returning to full opacity restores alpha to 1.0f while remaining at LAYER_TYPE_NONE.
    view.readyToDisplay(stackWithOpacity(1.0f), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertEquals(3, alphaCalls.size());
    assertEquals(1.0f, alphaCalls.get(2));
    view.draw(new Canvas());
    assertEquals(3, alphaCalls.size());
    assertTrue(layerTypeCalls.isEmpty());

    // Staying at full opacity does not call setAlpha again.
    view.readyToDisplay(stackWithOpacity(1.0f), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(3, alphaCalls.size());

    // Subsequent fade-out and restore cycle works cleanly.
    view.readyToDisplay(stackWithOpacity(0.5f), 0, 0, 100, 100);
    assertEquals(0.5f, view.getAlpha());
    assertEquals(4, alphaCalls.size());
    assertEquals(0.5f, alphaCalls.get(3));

    view.readyToDisplay(stackWithOpacity(1.0f), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(5, alphaCalls.size());
    assertEquals(1.0f, alphaCalls.get(4));
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertTrue(layerTypeCalls.isEmpty());
  }

  @Test
  public void opacityZeroAndOutOfRangeValuesAreClamped() {
    final List<Float> alphaCalls = new ArrayList<>();
    final List<Integer> layerTypeCalls = new ArrayList<>();
    final FlutterMutatorView view = newRecordingView(alphaCalls, layerTypeCalls);

    view.readyToDisplay(stackWithOpacity(0.0f), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(1, alphaCalls.size());
    assertEquals(0.0f, alphaCalls.get(0));

    // Negative opacity clamps to 0.0f (no redundant call).
    view.readyToDisplay(stackWithOpacity(-0.5f), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(1, alphaCalls.size());

    // Opacity > 1.0 clamps to 1.0f.
    view.readyToDisplay(stackWithOpacity(1.5f), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(2, alphaCalls.size());
    assertEquals(1.0f, alphaCalls.get(1));

    // Positive infinity clamps to 1.0f (no redundant call).
    view.readyToDisplay(stackWithOpacity(Float.POSITIVE_INFINITY), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(2, alphaCalls.size());

    // Negative zero normalizes to +0.0f.
    view.readyToDisplay(stackWithOpacity(-0.0f), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(3, alphaCalls.size());
    assertEquals(0.0f, alphaCalls.get(2));

    // Reset to 1.0f before verifying NaN transitions to 0.0f.
    view.readyToDisplay(stackWithOpacity(1.0f), 0, 0, 100, 100);
    assertEquals(1.0f, view.getAlpha());
    assertEquals(4, alphaCalls.size());

    // NaN clamps to 0.0f and does not repeatedly call setAlpha on subsequent frames.
    view.readyToDisplay(stackWithOpacity(Float.NaN), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(5, alphaCalls.size());
    assertEquals(0.0f, alphaCalls.get(4));

    view.readyToDisplay(stackWithOpacity(Float.NaN), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(5, alphaCalls.size());

    // Negative infinity clamps to 0.0f (no redundant call).
    view.readyToDisplay(stackWithOpacity(Float.NEGATIVE_INFINITY), 0, 0, 100, 100);
    assertEquals(0.0f, view.getAlpha());
    assertEquals(5, alphaCalls.size());

    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertTrue(layerTypeCalls.isEmpty());
  }

  @Test
  public void externalAlphaChangeIsReconciledOnNextFrame() {
    final FlutterMutatorView view = new FlutterMutatorView(ctx);

    view.readyToDisplay(stackWithOpacity(0.5f), 0, 0, 100, 100);
    assertEquals(0.5f, view.getAlpha());

    // Simulate external alpha change.
    view.setAlpha(1.0f);
    assertEquals(1.0f, view.getAlpha());

    // Next frame at the same opacity restores 0.5f.
    view.readyToDisplay(stackWithOpacity(0.5f), 0, 0, 100, 100);
    assertEquals(0.5f, view.getAlpha());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
  }

  @Test
  public void readyToDisplay_doesNotApplyOpacityWhenDisabled() {
    final List<Float> alphaCalls = new ArrayList<>();
    final List<Integer> layerTypeCalls = new ArrayList<>();
    final FlutterMutatorView view = newRecordingView(alphaCalls, layerTypeCalls);
    // Arbitrary non-zero layout bounds to confirm layout parameters still update.
    final int left = 4;
    final int top = 8;
    final int width = 100;
    final int height = 120;
    final float defaultOpaqueAlpha = 1.0f;
    final float translucentAlpha = 0.3f;
    final float ignoredAlpha = 0.8f;

    view.readyToDisplay(
        stackWithOpacity(translucentAlpha), left, top, width, height, /*applyOpacity=*/ false);
    view.draw(new Canvas());
    assertEquals(defaultOpaqueAlpha, view.getAlpha());
    assertTrue(alphaCalls.isEmpty());
    assertTrue(layerTypeCalls.isEmpty());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
    assertFalse(view.willNotDraw());
    final FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) view.getLayoutParams();
    assertEquals(left, params.leftMargin);
    assertEquals(top, params.topMargin);
    assertEquals(width, params.width);
    assertEquals(height, params.height);

    // Zero alpha is also skipped when applyOpacity is false.
    view.readyToDisplay(stackWithOpacity(0.0f), left, top, width, height, /*applyOpacity=*/ false);
    view.draw(new Canvas());
    assertEquals(defaultOpaqueAlpha, view.getAlpha());
    assertTrue(alphaCalls.isEmpty());
    assertTrue(layerTypeCalls.isEmpty());

    // Enabling applyOpacity applies the stack opacity without touching layer type.
    view.readyToDisplay(
        stackWithOpacity(translucentAlpha), left, top, width, height, /*applyOpacity=*/ true);
    assertEquals(translucentAlpha, view.getAlpha());
    assertEquals(1, alphaCalls.size());
    assertEquals(translucentAlpha, alphaCalls.get(0));
    assertTrue(layerTypeCalls.isEmpty());

    // Disabling applyOpacity again leaves the existing alpha unchanged.
    view.readyToDisplay(
        stackWithOpacity(ignoredAlpha), left, top, width, height, /*applyOpacity=*/ false);
    assertEquals(translucentAlpha, view.getAlpha());
    assertEquals(1, alphaCalls.size());
    assertTrue(layerTypeCalls.isEmpty());
    assertEquals(View.LAYER_TYPE_NONE, view.getLayerType());
  }

  private FlutterMutatorView newRecordingView(
      List<Float> alphaCalls, List<Integer> layerTypeCalls) {
    return new FlutterMutatorView(ctx) {
      @Override
      public void setAlpha(float alpha) {
        alphaCalls.add(alpha);
        super.setAlpha(alpha);
      }

      @Override
      public void setLayerType(int layerType, @Nullable Paint paint) {
        layerTypeCalls.add(layerType);
        super.setLayerType(layerType, paint);
      }
    };
  }

  private static FlutterMutatorsStack stackWithOpacity(float opacity) {
    final FlutterMutatorsStack stack = new FlutterMutatorsStack();
    if (opacity != 1.0f) {
      stack.pushOpacity(opacity);
    }
    return stack;
  }

  private Activity createVisibleActivity() {
    // Robolectric defaults to marking windows invisible under legacy graphics mode, which leaves
    // AttachInfo#mWindowVisibility == GONE and skips onWindowVisibilityChanged(VISIBLE) during
    // View#dispatchAttachedToWindow. Enable visible windows only while constructing the Activity.
    final String previous = System.getProperty("robolectric.areWindowsMarkedVisible");
    System.setProperty("robolectric.areWindowsMarkedVisible", "true");
    try {
      final ActivityController<Activity> controller =
          Robolectric.buildActivity(Activity.class).setup();
      activityControllers.add(controller);
      return controller.get();
    } finally {
      if (previous == null) {
        System.clearProperty("robolectric.areWindowsMarkedVisible");
      } else {
        System.setProperty("robolectric.areWindowsMarkedVisible", previous);
      }
    }
  }

  private static class RecordingSurfaceView extends SurfaceView {
    int lastVisibilityDuringWindowVisible = -1;
    int windowVisibleCallbackCount = 0;

    RecordingSurfaceView(Context context) {
      super(context);
    }

    @Override
    protected void onAttachedToWindow() {
      super.onAttachedToWindow();
      // Robolectric's ShadowSurfaceView stubs onAttachedToWindow() as a no-op. Mirror AOSP
      // SurfaceView#onAttachedToWindow(), which requests a transparent region from its parent
      // before View#dispatchAttachedToWindow invokes onWindowVisibilityChanged(VISIBLE).
      if (getParent() != null) {
        getParent().requestTransparentRegion(this);
      }
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
      if (visibility == View.VISIBLE) {
        windowVisibleCallbackCount++;
        lastVisibilityDuringWindowVisible = getVisibility();
      }
      super.onWindowVisibilityChanged(visibility);
    }
  }

  @Test
  public void foregroundHide_doesNotMutateAlreadyMountedSurfaceView() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    // Foreground hide relies on RenderThread positionLost rather than destroying the surface.
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void windowResumeWhileHidden_suppressesDirectAndNestedSurfaceViewsBeforeChildCallback() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView directSurface = new RecordingSurfaceView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final RecordingSurfaceView nestedSurface = new RecordingSurfaceView(activity);
    final View regularView = new View(activity);
    nestedContainer.addView(nestedSurface);
    mutatorView.addView(directSurface);
    mutatorView.addView(nestedContainer);
    mutatorView.addView(regularView);
    root.addView(mutatorView);
    activity.setContentView(root);

    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    // Simulate background -> resume through top-down window visibility dispatch.
    root.dispatchWindowVisibilityChanged(View.GONE);
    directSurface.windowVisibleCallbackCount = 0;
    nestedSurface.windowVisibleCallbackCount = 0;
    root.dispatchWindowVisibilityChanged(View.VISIBLE);

    assertEquals(1, directSurface.windowVisibleCallbackCount);
    assertEquals(View.INVISIBLE, directSurface.lastVisibilityDuringWindowVisible);
    assertEquals(1, nestedSurface.windowVisibleCallbackCount);
    assertEquals(View.INVISIBLE, nestedSurface.lastVisibilityDuringWindowVisible);
    assertEquals(View.VISIBLE, nestedContainer.getVisibility());
    assertEquals(View.VISIBLE, regularView.getVisibility());

    // Showing the mutator restores both suppressed SurfaceViews.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void windowResumeWhileVisible_ignoresDecorViewInvisibleAndPreservesPluginVisibility() {
    final Activity activity = createVisibleActivity();
    final FrameLayout flutterView = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    flutterView.addView(mutatorView);
    activity.setContentView(flutterView);

    // Simulate FlutterActivityAndFragmentDelegate#onStop -> ActivityThread#handleStopActivity.
    final View decorView = activity.getWindow().getDecorView();
    flutterView.setVisibility(View.GONE);
    decorView.setVisibility(View.INVISIBLE);
    decorView.dispatchWindowVisibilityChanged(View.GONE);

    // Visible platform views must not be marked suppressed on Activity stop.
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Simulate onStart() restoring FlutterView VISIBLE while DecorView is still INVISIBLE (before
    // makeVisible()): DecorView exclusion must keep surfaceView unsuppressed.
    flutterView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Attaching a new visible mutator while DecorView is INVISIBLE must also not suppress it.
    final FlutterMutatorView newlyAttachedMutator = new FlutterMutatorView(activity);
    final SurfaceView newlyAttachedSurface = new SurfaceView(activity);
    newlyAttachedMutator.addView(newlyAttachedSurface);
    flutterView.addView(newlyAttachedMutator);
    assertEquals(View.VISIBLE, newlyAttachedSurface.getVisibility());

    // If the plugin hides its SurfaceView while backgrounded, makeVisible() must preserve it.
    surfaceView.setVisibility(View.GONE);
    decorView.setVisibility(View.VISIBLE);
    decorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.GONE, surfaceView.getVisibility());
  }

  @Test
  public void suppressedSurfaceView_staysInvisibleUntilBothAncestorAndMutatorAreVisible() {
    final Activity activity = createVisibleActivity();
    final FrameLayout ancestor = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    ancestor.addView(mutatorView);
    activity.setContentView(ancestor);

    ancestor.setVisibility(View.INVISIBLE);
    ancestor.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Mutator GONE keeps SurfaceView suppressed with View.INVISIBLE.
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Showing ancestor while mutator is still GONE must keep SurfaceView suppressed.
    ancestor.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Showing mutator restores SurfaceView to VISIBLE.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void
      windowResumeWhileHidden_preservesPluginOwnedGoneAndOverwritesWithoutInterveningSync() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView hiddenByPlugin = new SurfaceView(activity);
    hiddenByPlugin.setVisibility(View.INVISIBLE);
    final SurfaceView goneByPlugin = new SurfaceView(activity);
    goneByPlugin.setVisibility(View.GONE);
    final SurfaceView pluginSetGoneWhileSuppressed = new SurfaceView(activity);
    final SurfaceView pluginSetVisibleThenGone = new SurfaceView(activity);
    final SurfaceView pluginSetGoneBeforeRemoval = new SurfaceView(activity);
    mutatorView.addView(hiddenByPlugin);
    mutatorView.addView(goneByPlugin);
    mutatorView.addView(pluginSetGoneWhileSuppressed);
    mutatorView.addView(pluginSetVisibleThenGone);
    mutatorView.addView(pluginSetGoneBeforeRemoval);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, hiddenByPlugin.getVisibility());
    assertEquals(View.GONE, goneByPlugin.getVisibility());
    assertEquals(View.INVISIBLE, pluginSetGoneWhileSuppressed.getVisibility());
    assertEquals(View.INVISIBLE, pluginSetVisibleThenGone.getVisibility());
    assertEquals(View.INVISIBLE, pluginSetGoneBeforeRemoval.getVisibility());

    // Without any intervening mutator visibility change, the plugin sets GONE (or VISIBLE -> GONE)
    // while suppressed. Because FlutterMutatorView suppresses with View.INVISIBLE, plugin-owned
    // View.GONE remains completely distinguishable on both removal and show.
    pluginSetGoneWhileSuppressed.setVisibility(View.GONE);
    pluginSetVisibleThenGone.setVisibility(View.VISIBLE);
    pluginSetVisibleThenGone.setVisibility(View.GONE);
    pluginSetGoneBeforeRemoval.setVisibility(View.GONE);
    mutatorView.removeView(pluginSetGoneBeforeRemoval);
    assertEquals(View.GONE, pluginSetGoneBeforeRemoval.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, hiddenByPlugin.getVisibility());
    assertEquals(View.GONE, goneByPlugin.getVisibility());
    assertEquals(View.GONE, pluginSetGoneWhileSuppressed.getVisibility());
    assertEquals(View.GONE, pluginSetVisibleThenGone.getVisibility());
    assertEquals(View.GONE, pluginSetGoneBeforeRemoval.getVisibility());
  }

  @Test
  public void windowResumeWhileHidden_resuppressesPluginVisibleOverwriteAndRestoresOnShow() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Plugin forces SurfaceView back to VISIBLE while hidden; a second window resume re-suppresses
    // it before the child callback and later showing mutatorView restores VISIBLE.
    surfaceView.setVisibility(View.VISIBLE);
    surfaceView.windowVisibleCallbackCount = 0;
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    mutatorView.dispatchWindowVisibilityChanged(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(1, surfaceView.windowVisibleCallbackCount);
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void ancestorVisibilityTransitionsWhileMutatorHidden_suppressAndLaterRestore() {
    final Activity activity = createVisibleActivity();
    final FrameLayout flutterView = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    flutterView.addView(mutatorView);
    activity.setContentView(flutterView);

    // Case 1: Screen 2 (mutator GONE) followed by onStop() hiding FlutterView. Must suppress right
    // away so API 26-29 SurfaceView#windowStopped(false) in performRestart() sees INVISIBLE before
    // onStart() runs (flutter#93276).
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    flutterView.setVisibility(View.GONE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    flutterView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Case 2: Ancestor hides while mutator is VISIBLE (no foreground teardown), then mutator hides,
    // then ancestor becomes VISIBLE while mutator remains GONE -> must suppress on ancestor show.
    flutterView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    flutterView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void dynamicAddWhileAttachedAndHidden_suppressesDirectAndNestedBeforeWindowVisibility() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);

    // Direct SurfaceView added while attached and GONE: requestTransparentRegion suppresses it
    // before SurfaceView's own onWindowVisibilityChanged(VISIBLE) runs during attach.
    final RecordingSurfaceView directDynamic = new RecordingSurfaceView(activity);
    mutatorView.addView(directDynamic);
    assertEquals(View.INVISIBLE, directDynamic.getVisibility());
    assertEquals(View.INVISIBLE, directDynamic.lastVisibilityDuringWindowVisible);

    // Nested SurfaceView added into a child container while attached and GONE.
    final RecordingSurfaceView nestedDynamic = new RecordingSurfaceView(activity);
    nestedContainer.addView(nestedDynamic);
    assertEquals(View.INVISIBLE, nestedDynamic.getVisibility());
    assertEquals(View.INVISIBLE, nestedDynamic.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, directDynamic.getVisibility());
    assertEquals(View.VISIBLE, nestedDynamic.getVisibility());
  }

  @Test
  public void requestTransparentRegionWhileForegroundHidden_skipsAlreadyMountedSurfaceView() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final RecordingSurfaceView mountedSurface = new RecordingSurfaceView(activity);
    nestedContainer.addView(mountedSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    // Foreground hide leaves mountedSurface VISIBLE.
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());

    // Case 1: Late requestTransparentRegion from already-mounted mountedSurface (e.g., Android 13
    // SurfaceView#performDrawFinished()) must not tear down mountedSurface in the foreground.
    nestedContainer.requestTransparentRegion(mountedSurface);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());

    // Case 2: Dynamically adding siblingSurface into the same nestedContainer must suppress
    // siblingSurface before its window-visible callback without tearing down mountedSurface.
    final RecordingSurfaceView siblingSurface = new RecordingSurfaceView(activity);
    nestedContainer.addView(siblingSurface);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, siblingSurface.getVisibility());
    assertEquals(View.INVISIBLE, siblingSurface.lastVisibilityDuringWindowVisible);

    // Case 3: Detaching and re-adding mountedSurface into nestedContainer while still hidden
    // destroys its old surface on detach, so re-attaching must now suppress it.
    nestedContainer.removeView(mountedSurface);
    mountedSurface.lastVisibilityDuringWindowVisible = -1;
    nestedContainer.addView(mountedSurface);
    assertEquals(View.INVISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, mountedSurface.lastVisibilityDuringWindowVisible);

    // Showing mutatorView restores both SurfaceViews.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.VISIBLE, siblingSurface.getVisibility());
  }

  @Test
  @Config(sdk = 26)
  public void
      api26NestedDynamicAddWhileHidden_suppressedOnPreDrawWithoutRequestTransparentRegion() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView mountedSurface = new SurfaceView(activity);
    nestedContainer.addView(mountedSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());

    // On API 26, SurfaceView#onAttachedToWindow omits requestTransparentRegion(). A reused
    // nested SurfaceView added dynamically is caught by FlutterMutatorView's API 26 pre-draw
    // listener before the child's own pre-draw listener runs, while leaving mountedSurface alive.
    final SurfaceView api26NestedDynamic = new SurfaceView(activity);
    api26NestedDynamic.layout(0, 0, 100, 100);
    nestedContainer.addView(api26NestedDynamic);
    assertEquals(View.VISIBLE, api26NestedDynamic.getVisibility());

    mutatorView.getViewTreeObserver().dispatchOnPreDraw();
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, api26NestedDynamic.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.VISIBLE, api26NestedDynamic.getVisibility());
  }

  @Test
  public void onViewRemoved_restoresDirectNestedAndPreviouslyDetachedSuppressedSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directSurface = new SurfaceView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    final SurfaceView previouslyRemovedNested = new SurfaceView(activity);
    nestedContainer.addView(nestedSurface);
    nestedContainer.addView(previouslyRemovedNested);
    mutatorView.addView(directSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, previouslyRemovedNested.getVisibility());

    // Plugin removes previouslyRemovedNested from nestedContainer while suppressed (onViewRemoved
    // does not fire on mutatorView), then mutatorView removes directSurface and nestedContainer
    // (as during dispose()). All detached views must be restored to VISIBLE.
    nestedContainer.removeView(previouslyRemovedNested);
    assertFalse(previouslyRemovedNested.isAttachedToWindow());

    assertTrue(directSurface.isAttachedToWindow());
    assertTrue(nestedSurface.isAttachedToWindow());
    mutatorView.removeView(directSurface);
    mutatorView.removeView(nestedContainer);
    assertFalse(directSurface.isAttachedToWindow());
    assertFalse(nestedSurface.isAttachedToWindow());
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
    assertEquals(View.VISIBLE, previouslyRemovedNested.getVisibility());

    // Subsequent visibility changes on mutatorView must not touch the removed/reparented views.
    directSurface.setVisibility(View.INVISIBLE);
    nestedSurface.setVisibility(View.GONE);
    previouslyRemovedNested.setVisibility(View.GONE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, directSurface.getVisibility());
    assertEquals(View.GONE, nestedSurface.getVisibility());
    assertEquals(View.GONE, previouslyRemovedNested.getVisibility());
  }

  @Test
  public void nestedRemovalWhileSuppressed_restoresOnMutatorShowBeforeReadd() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nestedContainer.addView(nestedSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    // Plugin detaches nestedSurface from nestedContainer while suppressed, then mutatorView shows
    // and the plugin re-adds nestedSurface. It must be restored to VISIBLE rather than stuck.
    nestedContainer.removeView(nestedSurface);
    assertFalse(nestedSurface.isAttachedToWindow());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    nestedContainer.addView(nestedSurface);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void onAttachedToWindow_suppressesInHiddenAncestorAndRestoresInVisibleAncestor() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout hiddenAncestor = new FrameLayout(activity);
    hiddenAncestor.setVisibility(View.GONE);
    final FrameLayout visibleAncestor = new FrameLayout(activity);
    root.addView(hiddenAncestor);
    root.addView(visibleAncestor);
    activity.setContentView(root);

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    mutatorView.addView(surfaceView);

    // Attaching a VISIBLE mutator to an already-GONE ancestor suppresses before child attach.
    hiddenAncestor.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    // Detaching from hidden ancestor and reattaching to a visible ancestor restores VISIBLE.
    hiddenAncestor.removeView(mutatorView);
    visibleAncestor.addView(mutatorView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void onAttachedToWindow_suppressesHiddenMutatorWhenReattachedToNewVisibleParent() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout oldFlutterView = new FrameLayout(activity);
    final FrameLayout newFlutterView = new FrameLayout(activity);
    root.addView(oldFlutterView);
    root.addView(newFlutterView);
    activity.setContentView(root);

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    mutatorView.addView(surfaceView);
    oldFlutterView.addView(mutatorView);

    // Foreground hide keeps SurfaceView VISIBLE.
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Simulate detachFromView() -> attachToView(newFlutterView) while hidden (e.g., rotation).
    oldFlutterView.removeView(mutatorView);
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    surfaceView.windowVisibleCallbackCount = 0;
    newFlutterView.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(1, surfaceView.windowVisibleCallbackCount);
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    // Showing mutator restores SurfaceView.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void restoreSuppressedSurfaceViews_handlesReentrantHideWithoutLosingRemainingEntries() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantHide = {false};
    final SurfaceView[] firstRestored = {null};
    final SurfaceView first =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantHide[0] && visibility == View.VISIBLE) {
              triggerReentrantHide[0] = false;
              firstRestored[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView second =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantHide[0] && visibility == View.VISIBLE) {
              triggerReentrantHide[0] = false;
              firstRestored[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    mutatorView.addView(first);
    mutatorView.addView(second);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());

    // Whichever view WeakHashMap restores first re-entrantly hides mutatorView to INVISIBLE; the
    // remaining view must stay tracked as INVISIBLE and restore on the next show.
    triggerReentrantHide[0] = true;
    mutatorView.setVisibility(View.VISIBLE);
    assertNotNull(firstRestored[0]);
    final SurfaceView remaining = firstRestored[0] == first ? second : first;
    assertEquals(View.INVISIBLE, mutatorView.getVisibility());
    assertEquals(View.INVISIBLE, remaining.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());
  }

  @Test
  public void restoreSuppressedSurfaceViews_handlesReentrantRemovalOfSiblingDuringCallback() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantRemove = {false};
    final SurfaceView[] removedSibling = {null};
    final SurfaceView[] pair = new SurfaceView[2];
    for (int i = 0; i < 2; i++) {
      final int index = i;
      pair[i] =
          new SurfaceView(activity) {
            @Override
            protected void onVisibilityChanged(View changedView, int visibility) {
              super.onVisibilityChanged(changedView, visibility);
              if (changedView == this && triggerReentrantRemove[0] && visibility == View.VISIBLE) {
                triggerReentrantRemove[0] = false;
                final SurfaceView other = pair[1 - index];
                removedSibling[0] = other;
                mutatorView.removeView(other);
              }
            }
          };
      mutatorView.addView(pair[i]);
    }
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, pair[0].getVisibility());
    assertEquals(View.INVISIBLE, pair[1].getVisibility());

    // Removing the sibling inside the first restored view's callback must still restore the
    // removed detached sibling to VISIBLE (not leave it stuck INVISIBLE).
    triggerReentrantRemove[0] = true;
    mutatorView.setVisibility(View.VISIBLE);
    assertNotNull(removedSibling[0]);
    assertFalse(removedSibling[0].isAttachedToWindow());
    assertEquals(View.VISIBLE, pair[0].getVisibility());
    assertEquals(View.VISIBLE, pair[1].getVisibility());
  }

  @Test
  public void restoreSuppressedSurfaceViews_handlesReentrantNestedRemovalDuringCallback() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final boolean[] triggerReentrantRemove = {false};
    final SurfaceView[] removedSibling = {null};
    final SurfaceView[] pair = new SurfaceView[2];
    for (int i = 0; i < 2; i++) {
      final int index = i;
      pair[i] =
          new SurfaceView(activity) {
            @Override
            protected void onVisibilityChanged(View changedView, int visibility) {
              super.onVisibilityChanged(changedView, visibility);
              if (changedView == this && triggerReentrantRemove[0] && visibility == View.VISIBLE) {
                triggerReentrantRemove[0] = false;
                final SurfaceView other = pair[1 - index];
                removedSibling[0] = other;
                nestedContainer.removeView(other);
              }
            }
          };
      nestedContainer.addView(pair[i]);
    }
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, pair[0].getVisibility());
    assertEquals(View.INVISIBLE, pair[1].getVisibility());

    // Removing the sibling from a nested container inside the first restored view's callback does
    // not fire FlutterMutatorView#onViewRemoved; restore must still restore the detached sibling.
    triggerReentrantRemove[0] = true;
    mutatorView.setVisibility(View.VISIBLE);
    assertNotNull(removedSibling[0]);
    assertFalse(removedSibling[0].isAttachedToWindow());
    assertEquals(View.VISIBLE, pair[0].getVisibility());
    assertEquals(View.VISIBLE, pair[1].getVisibility());
  }

  @Test
  public void suppressSurfaceViews_handlesReentrantHiddenToggleWithoutAbortingRemainingChildren() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantToggle = {false};
    final SurfaceView[] firstSuppressed = {null};
    final SurfaceView first =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              firstSuppressed[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView second =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              firstSuppressed[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    mutatorView.addView(first);
    mutatorView.addView(second);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);

    // Toggling mutatorView GONE -> INVISIBLE during suppression of the first SurfaceView must not
    // abort suppression of the second SurfaceView.
    triggerReentrantToggle[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertNotNull(firstSuppressed[0]);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());
  }

  @Test
  public void detachedHiddenMutator_defersSuppressionUntilAttachAndPreservesPluginGone() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    mutatorView.setVisibility(View.GONE);

    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    final SurfaceView pluginGoneSurface = new SurfaceView(activity);
    pluginGoneSurface.setVisibility(View.GONE);
    mutatorView.addView(surfaceView);
    mutatorView.addView(pluginGoneSurface);

    // Never-attached children have no live surface yet; suppression is deferred until attach.
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.GONE, pluginGoneSurface.getVisibility());

    // Attaching while hidden suppresses before child onWindowVisibilityChanged(VISIBLE) runs.
    root.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);
    assertEquals(View.GONE, pluginGoneSurface.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.GONE, pluginGoneSurface.getVisibility());
  }

  @Test
  @Config(sdk = 26)
  public void api26PreDrawSuppression_reentrantGoneToInvisibleDoesNotSkipRemainingSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView mountedSurface = new SurfaceView(activity);
    nestedContainer.addView(mountedSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());

    // Add two dynamic nested SurfaceViews on API 26; whichever is suppressed first on pre-draw
    // toggles mutatorView GONE -> INVISIBLE. That already-hidden toggle must NOT poison
    // foregroundMountedSurfaceViews with the second SurfaceView.
    final boolean[] triggerReentrantToggle = {true};
    final SurfaceView[] firstSuppressed = {null};
    final SurfaceView firstDynamic =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              firstSuppressed[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView secondDynamic =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              firstSuppressed[0] = this;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    nestedContainer.addView(firstDynamic);
    nestedContainer.addView(secondDynamic);

    mutatorView.getViewTreeObserver().dispatchOnPreDraw();
    assertNotNull(firstSuppressed[0]);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, firstDynamic.getVisibility());
    assertEquals(View.INVISIBLE, secondDynamic.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.VISIBLE, firstDynamic.getVisibility());
    assertEquals(View.VISIBLE, secondDynamic.getVisibility());
  }

  @Test
  public void
      reentrantGoneToInvisibleDuringWindowResume_doesNotExemptSuppressedViewsFromTransparentRegion() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantToggle = {false};
    final SurfaceView first =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView second =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantToggle[0] && visibility == View.INVISIBLE) {
              triggerReentrantToggle[0] = false;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    mutatorView.addView(first);
    mutatorView.addView(second);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    triggerReentrantToggle[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());

    // Neither view may remain in foregroundMountedSurfaceViews: if forced back to VISIBLE, a
    // subsequent requestTransparentRegion() must still suppress both.
    first.setVisibility(View.VISIBLE);
    second.setVisibility(View.VISIBLE);
    mutatorView.requestTransparentRegion(first);
    mutatorView.requestTransparentRegion(second);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());
  }

  @Test
  public void immediateNestedTransferToVisibleSibling_restoresSurfaceViewBeforeForeignAttach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final RecordingSurfaceView nestedSurface = new RecordingSurfaceView(activity);
    final FrameLayout fullscreenContainer = new FrameLayout(activity);
    nestedContainer.addView(nestedSurface);
    mutatorView.addView(nestedContainer);
    root.addView(mutatorView);
    root.addView(fullscreenContainer);
    activity.setContentView(root);

    mutatorView.setVisibility(View.GONE);
    root.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    // Transfer nestedSurface to a visible sibling in a single turn with no intervening mutator
    // event: detach must restore VISIBLE immediately so it attaches VISIBLE in fullscreenContainer.
    nestedContainer.removeView(nestedSurface);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    nestedSurface.lastVisibilityDuringWindowVisible = -1;
    fullscreenContainer.addView(nestedSurface);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.lastVisibilityDuringWindowVisible);

    // mutatorView must no longer track or mutate the transferred SurfaceView.
    nestedSurface.setVisibility(View.GONE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.GONE, nestedSurface.getVisibility());
  }

  @Test
  public void detachedNestedTransfer_toAttachedHiddenAndVisibleDestinationsWorksCleanly() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView attachedHiddenDestination = new FlutterMutatorView(activity);
    final FrameLayout destinationContainer = new FrameLayout(activity);
    attachedHiddenDestination.addView(destinationContainer);
    final FrameLayout visibleDestination = new FrameLayout(activity);
    root.addView(attachedHiddenDestination);
    root.addView(visibleDestination);
    activity.setContentView(root);
    attachedHiddenDestination.setVisibility(View.GONE);

    final FlutterMutatorView detachedSource = new FlutterMutatorView(activity);
    detachedSource.setVisibility(View.GONE);
    final FrameLayout sourceContainer = new FrameLayout(activity);
    final RecordingSurfaceView surfaceForHiddenDest = new RecordingSurfaceView(activity);
    final RecordingSurfaceView surfaceForVisibleDest = new RecordingSurfaceView(activity);
    sourceContainer.addView(surfaceForHiddenDest);
    sourceContainer.addView(surfaceForVisibleDest);
    detachedSource.addView(sourceContainer);

    // Deferring suppression until attach leaves both SurfaceViews VISIBLE while detachedSource is
    // detached (with no attach listener pointing back to detachedSource).
    assertEquals(View.VISIBLE, surfaceForHiddenDest.getVisibility());
    assertEquals(View.VISIBLE, surfaceForVisibleDest.getVisibility());

    // Transfer into an attached GONE destination: destination must suppress before child
    // onWindowVisibilityChanged(VISIBLE) runs, and later showing destination must restore VISIBLE.
    sourceContainer.removeView(surfaceForHiddenDest);
    surfaceForHiddenDest.lastVisibilityDuringWindowVisible = -1;
    destinationContainer.addView(surfaceForHiddenDest);
    assertEquals(View.INVISIBLE, surfaceForHiddenDest.getVisibility());
    assertEquals(View.INVISIBLE, surfaceForHiddenDest.lastVisibilityDuringWindowVisible);

    attachedHiddenDestination.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceForHiddenDest.getVisibility());

    // Transfer into an attached VISIBLE destination: SurfaceView arrives VISIBLE.
    sourceContainer.removeView(surfaceForVisibleDest);
    surfaceForVisibleDest.lastVisibilityDuringWindowVisible = -1;
    visibleDestination.addView(surfaceForVisibleDest);
    assertEquals(View.VISIBLE, surfaceForVisibleDest.getVisibility());
    assertEquals(View.VISIBLE, surfaceForVisibleDest.lastVisibilityDuringWindowVisible);
  }

  @Test
  public void sameHostHiddenNestedReadd_resuppressesAndRestoresOnShow() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final RecordingSurfaceView nestedSurface = new RecordingSurfaceView(activity);
    nestedContainer.addView(nestedSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    // Removing and re-adding into the same hidden container restores on detach and re-suppresses
    // before the child's onWindowVisibilityChanged(VISIBLE) runs.
    nestedContainer.removeView(nestedSurface);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    nestedSurface.lastVisibilityDuringWindowVisible = -1;
    nestedContainer.addView(nestedSurface);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void wholeWrapperDetachAndReattachWhileSuppressed_resuppressesBeforeChildAttach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout oldFlutterView = new FrameLayout(activity);
    final FrameLayout newFlutterView = new FrameLayout(activity);
    root.addView(oldFlutterView);
    root.addView(newFlutterView);
    activity.setContentView(root);

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    mutatorView.addView(surfaceView);
    oldFlutterView.addView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    root.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Detach the whole mutatorView while suppressed, then reattach while still hidden:
    // onAttachedToWindow() must run top-down and re-suppress before child window-visible.
    oldFlutterView.removeView(mutatorView);
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    surfaceView.windowVisibleCallbackCount = 0;
    newFlutterView.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(1, surfaceView.windowVisibleCallbackCount);
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void bulkRemoveAllViewsAndRemoveViews_restoresSuppressedSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView attachedMutator = new FlutterMutatorView(activity);
    final SurfaceView directAttached = new SurfaceView(activity);
    final FrameLayout nestedAttachedContainer = new FrameLayout(activity);
    final SurfaceView nestedAttached = new SurfaceView(activity);
    nestedAttachedContainer.addView(nestedAttached);
    attachedMutator.addView(directAttached);
    attachedMutator.addView(nestedAttachedContainer);
    activity.setContentView(attachedMutator);

    attachedMutator.setVisibility(View.GONE);
    attachedMutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directAttached.getVisibility());
    assertEquals(View.INVISIBLE, nestedAttached.getVisibility());

    attachedMutator.removeAllViews();
    assertEquals(View.VISIBLE, directAttached.getVisibility());
    assertEquals(View.VISIBLE, nestedAttached.getVisibility());

    final SurfaceView rangeAttached1 = new SurfaceView(activity);
    final SurfaceView rangeAttached2 = new SurfaceView(activity);
    attachedMutator.addView(rangeAttached1);
    attachedMutator.addView(rangeAttached2);
    assertEquals(View.INVISIBLE, rangeAttached1.getVisibility());
    assertEquals(View.INVISIBLE, rangeAttached2.getVisibility());

    attachedMutator.removeViews(0, 2);
    assertEquals(View.VISIBLE, rangeAttached1.getVisibility());
    assertEquals(View.VISIBLE, rangeAttached2.getVisibility());

    // Removed views must no longer be tracked.
    directAttached.setVisibility(View.INVISIBLE);
    nestedAttached.setVisibility(View.INVISIBLE);
    rangeAttached1.setVisibility(View.INVISIBLE);
    attachedMutator.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, directAttached.getVisibility());
    assertEquals(View.INVISIBLE, nestedAttached.getVisibility());
    assertEquals(View.INVISIBLE, rangeAttached1.getVisibility());
  }

  @Test
  public void startViewTransitionRemove_restoresSuppressedSurfaceViewsOnEndViewTransition() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directSurface = new SurfaceView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nestedContainer.addView(nestedSurface);
    mutatorView.addView(directSurface);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    // startViewTransition() + removeView() fires onViewRemoved() while children remain attached as
    // disappearing views; restoration must wait until endViewTransition() actually detaches them.
    mutatorView.startViewTransition(directSurface);
    mutatorView.removeView(directSurface);
    mutatorView.startViewTransition(nestedContainer);
    mutatorView.removeView(nestedContainer);
    assertTrue(directSurface.isAttachedToWindow());
    assertTrue(nestedSurface.isAttachedToWindow());
    assertEquals(View.INVISIBLE, directSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    mutatorView.endViewTransition(directSurface);
    mutatorView.endViewTransition(nestedContainer);
    assertFalse(directSurface.isAttachedToWindow());
    assertFalse(nestedSurface.isAttachedToWindow());
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    // Once detached by endViewTransition(), mutatorView must no longer track either view.
    directSurface.setVisibility(View.GONE);
    nestedSurface.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.GONE, directSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
  }

  private static class CompletionTrackingSurfaceView extends SurfaceView {
    int lastCompletedVisibility = View.VISIBLE;

    CompletionTrackingSurfaceView(Context context) {
      super(context);
    }

    @Override
    public void setVisibility(int visibility) {
      super.setVisibility(visibility);
      // Mirrors AOSP SurfaceView#setVisibility(), which assigns mViewVisibility from its parameter
      // after super.setVisibility() (and therefore after synchronous onVisibilityChanged).
      lastCompletedVisibility = visibility;
    }
  }

  @Test
  public void reentrantShowDuringSuppression_completesFinalSurfaceViewVisibilityInOrder() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantShow = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantShow[0] && visibility == View.INVISIBLE) {
              triggerReentrantShow[0] = false;
              mutatorView.setVisibility(View.VISIBLE);
            }
          }
        };
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    triggerReentrantShow[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);

    assertEquals(View.VISIBLE, mutatorView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);
  }

  @Test
  public void reentrantShowThenPluginGoneDuringSuppression_preservesPluginGone() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] triggerReentrantShow = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && triggerReentrantShow[0] && visibility == View.INVISIBLE) {
              triggerReentrantShow[0] = false;
              mutatorView.setVisibility(View.VISIBLE);
              setVisibility(View.GONE);
            }
          }
        };
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    triggerReentrantShow[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);

    assertEquals(View.VISIBLE, mutatorView.getVisibility());
    assertEquals(View.GONE, surfaceView.getVisibility());
  }

  @Test
  public void pluginSelfHideDuringEngineRestore_reconcilesCompletedVisibilityForGoneAndInvisible() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] hideToGoneOnReveal = {false};
    final boolean[] hideToInvisibleOnReveal = {false};
    final CompletionTrackingSurfaceView hideToGoneSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && hideToGoneOnReveal[0] && visibility == View.VISIBLE) {
              hideToGoneOnReveal[0] = false;
              setVisibility(View.GONE);
            }
          }
        };
    final CompletionTrackingSurfaceView hideToInvisibleSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && hideToInvisibleOnReveal[0] && visibility == View.VISIBLE) {
              hideToInvisibleOnReveal[0] = false;
              setVisibility(View.INVISIBLE);
            }
          }
        };
    mutatorView.addView(hideToGoneSurface);
    mutatorView.addView(hideToInvisibleSurface);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, hideToGoneSurface.getVisibility());
    assertEquals(View.INVISIBLE, hideToInvisibleSurface.getVisibility());

    // When plugin callbacks synchronously hide their SurfaceView inside
    // onVisibilityChanged(VISIBLE)
    // during engine restoration, FlutterMutatorView must reconcile SurfaceView's completed
    // visibility (modeling mViewVisibility) and must not track either view as engine-suppressed.
    hideToGoneOnReveal[0] = true;
    hideToInvisibleOnReveal[0] = true;
    mutatorView.setVisibility(View.VISIBLE);

    assertEquals(View.GONE, hideToGoneSurface.getVisibility());
    assertEquals(View.GONE, hideToGoneSurface.lastCompletedVisibility);
    assertEquals(View.INVISIBLE, hideToInvisibleSurface.getVisibility());
    assertEquals(View.INVISIBLE, hideToInvisibleSurface.lastCompletedVisibility);

    // Subsequent hide -> window resume -> show must preserve both plugin-owned visibilities.
    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.GONE, hideToGoneSurface.getVisibility());
    assertEquals(View.INVISIBLE, hideToInvisibleSurface.getVisibility());
  }

  @Test
  public void pluginGoneThenInvisibleWhileSuppressed_preservedOnShowAndRemoval() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directForShow = new SurfaceView(activity);
    final SurfaceView directForRemove = new SurfaceView(activity);
    final FrameLayout nestedShowContainer = new FrameLayout(activity);
    final SurfaceView nestedForShow = new SurfaceView(activity);
    final FrameLayout nestedRemoveContainer = new FrameLayout(activity);
    final SurfaceView nestedForRemove = new SurfaceView(activity);
    nestedShowContainer.addView(nestedForShow);
    nestedRemoveContainer.addView(nestedForRemove);
    mutatorView.addView(directForShow);
    mutatorView.addView(directForRemove);
    mutatorView.addView(nestedShowContainer);
    mutatorView.addView(nestedRemoveContainer);
    activity.setContentView(mutatorView);

    // Lay out views as in a live app before hiding so nested containers have cleared layout flags.
    mutatorView.measure(
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY),
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY));
    mutatorView.layout(0, 0, 200, 200);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directForShow.getVisibility());
    assertEquals(View.INVISIBLE, directForRemove.getVisibility());
    assertEquals(View.INVISIBLE, nestedForShow.getVisibility());
    assertEquals(View.INVISIBLE, nestedForRemove.getVisibility());

    // Plugin transitions INVISIBLE -> GONE -> INVISIBLE with no intervening mutator event.
    directForShow.setVisibility(View.GONE);
    directForShow.setVisibility(View.INVISIBLE);
    directForRemove.setVisibility(View.GONE);
    directForRemove.setVisibility(View.INVISIBLE);
    nestedForShow.setVisibility(View.GONE);
    nestedForShow.setVisibility(View.INVISIBLE);
    nestedForRemove.setVisibility(View.GONE);
    nestedForRemove.setVisibility(View.INVISIBLE);

    mutatorView.removeView(directForRemove);
    nestedRemoveContainer.removeView(nestedForRemove);
    assertEquals(View.INVISIBLE, directForRemove.getVisibility());
    assertEquals(View.INVISIBLE, nestedForRemove.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, directForShow.getVisibility());
    assertEquals(View.INVISIBLE, nestedForShow.getVisibility());
  }

  @Test
  public void pluginVisibleThenInvisibleWhileSuppressed_preservedOnShowAndRemoval() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directForShow = new SurfaceView(activity);
    final SurfaceView directForRemove = new SurfaceView(activity);
    final FrameLayout nestedContainer = new FrameLayout(activity);
    final SurfaceView nestedForShow = new SurfaceView(activity);
    final SurfaceView nestedForRemove = new SurfaceView(activity);
    nestedContainer.addView(nestedForShow);
    nestedContainer.addView(nestedForRemove);
    mutatorView.addView(directForShow);
    mutatorView.addView(directForRemove);
    mutatorView.addView(nestedContainer);
    activity.setContentView(mutatorView);

    mutatorView.measure(
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY),
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY));
    mutatorView.layout(0, 0, 200, 200);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directForShow.getVisibility());
    assertEquals(View.INVISIBLE, directForRemove.getVisibility());
    assertEquals(View.INVISIBLE, nestedForShow.getVisibility());
    assertEquals(View.INVISIBLE, nestedForRemove.getVisibility());

    // Plugin transitions INVISIBLE -> VISIBLE -> INVISIBLE with no intervening mutator event.
    directForShow.setVisibility(View.VISIBLE);
    directForShow.setVisibility(View.INVISIBLE);
    directForRemove.setVisibility(View.VISIBLE);
    directForRemove.setVisibility(View.INVISIBLE);
    nestedForShow.setVisibility(View.VISIBLE);
    nestedForShow.setVisibility(View.INVISIBLE);
    nestedForRemove.setVisibility(View.VISIBLE);
    nestedForRemove.setVisibility(View.INVISIBLE);

    mutatorView.removeView(directForRemove);
    nestedContainer.removeView(nestedForRemove);
    assertEquals(View.INVISIBLE, directForRemove.getVisibility());
    assertEquals(View.INVISIBLE, nestedForRemove.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, directForShow.getVisibility());
    assertEquals(View.INVISIBLE, nestedForShow.getVisibility());
  }

  @Test
  @Config(sdk = 24)
  public void api24_pluginGoneAndVisibleThenInvisibleWhileSuppressed_preservedOnShow() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView goneThenInvisible = new SurfaceView(activity);
    final SurfaceView visibleThenInvisible = new SurfaceView(activity);
    mutatorView.addView(goneThenInvisible);
    mutatorView.addView(visibleThenInvisible);
    activity.setContentView(mutatorView);

    mutatorView.measure(
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY),
        View.MeasureSpec.makeMeasureSpec(200, View.MeasureSpec.EXACTLY));
    mutatorView.layout(0, 0, 200, 200);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, goneThenInvisible.getVisibility());
    assertEquals(View.INVISIBLE, visibleThenInvisible.getVisibility());

    goneThenInvisible.setVisibility(View.GONE);
    goneThenInvisible.setVisibility(View.INVISIBLE);
    visibleThenInvisible.setVisibility(View.VISIBLE);
    visibleThenInvisible.setVisibility(View.INVISIBLE);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, goneThenInvisible.getVisibility());
    assertEquals(View.INVISIBLE, visibleThenInvisible.getVisibility());
  }

  @Implements(ViewGroup.class)
  public static class ShadowViewGroup extends org.robolectric.shadows.ShadowViewGroup {
    @Implementation
    protected boolean requestSendAccessibilityEvent(View child, AccessibilityEvent event) {
      return true;
    }
  }

  @Implements(FrameLayout.class)
  public static class ShadowFrameLayout
      extends io.flutter.plugin.platform.PlatformViewWrapperTest.ShadowViewGroup {}
}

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
import android.view.animation.AlphaAnimation;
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
    // Enable visible windows only while building the Activity so AttachInfo#mWindowVisibility is
    // VISIBLE and dispatchAttachedToWindow() invokes onWindowVisibilityChanged(VISIBLE).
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

    RecordingSurfaceView(Context context) {
      super(context);
    }

    @Override
    protected void onAttachedToWindow() {
      super.onAttachedToWindow();
      // Mirror AOSP SurfaceView#onAttachedToWindow(), which Robolectric stubs as a no-op.
      if (getParent() != null) {
        getParent().requestTransparentRegion(this);
      }
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
      if (visibility == View.VISIBLE) {
        lastVisibilityDuringWindowVisible = getVisibility();
      }
      super.onWindowVisibilityChanged(visibility);
    }
  }

  private static class CompletionTrackingSurfaceView extends SurfaceView {
    int lastCompletedVisibility = View.VISIBLE;

    CompletionTrackingSurfaceView(Context context) {
      super(context);
    }

    @Override
    public void setVisibility(int visibility) {
      super.setVisibility(visibility);
      // Mirrors AOSP SurfaceView#setVisibility(), which writes mViewVisibility from its argument
      // after super.setVisibility() (and thus after synchronous onVisibilityChanged).
      lastCompletedVisibility = visibility;
    }
  }

  private static void suppressViaWindowResume(FlutterMutatorView mutatorView) {
    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
  }

  private static AlphaAnimation startStubAnimation(View view) {
    final AlphaAnimation animation = new AlphaAnimation(1.0f, 0.0f);
    animation.setDuration(250);
    view.setAnimation(animation);
    return animation;
  }

  @Test
  public void foregroundHide_doesNotMutateAlreadyMountedSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directSurface = new SurfaceView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nested.addView(nestedSurface);
    mutatorView.addView(directSurface);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    mutatorView.setVisibility(View.INVISIBLE);
    assertEquals(View.VISIBLE, directSurface.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void windowResumeWhileHidden_suppressesDirectAndNestedSurfaceViewsBeforeChildCallback() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView direct = new RecordingSurfaceView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final RecordingSurfaceView nestedSurface = new RecordingSurfaceView(activity);
    nested.addView(nestedSurface);
    mutatorView.addView(direct);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.GONE);
    direct.lastVisibilityDuringWindowVisible = -1;
    nestedSurface.lastVisibilityDuringWindowVisible = -1;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);

    assertEquals(View.INVISIBLE, direct.getVisibility());
    assertEquals(View.INVISIBLE, direct.lastVisibilityDuringWindowVisible);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, direct.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void windowResumeWhileVisible_ignoresDecorViewInvisibleAndPreservesPluginVisibility() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView visibleSurface = new SurfaceView(activity);
    final SurfaceView pluginGone = new SurfaceView(activity);
    final SurfaceView pluginInvisible = new SurfaceView(activity);
    final SurfaceView pluginGoneWhileHidden = new SurfaceView(activity);
    final SurfaceView pluginGoneBeforeDetach = new SurfaceView(activity);
    pluginGone.setVisibility(View.GONE);
    pluginInvisible.setVisibility(View.INVISIBLE);
    mutatorView.addView(visibleSurface);
    mutatorView.addView(pluginGone);
    mutatorView.addView(pluginInvisible);
    mutatorView.addView(pluginGoneWhileHidden);
    mutatorView.addView(pluginGoneBeforeDetach);
    activity.setContentView(mutatorView);

    // Stopping an Activity sets DecorView INVISIBLE; a visible mutator must not suppress itself
    // when no intermediate ancestor (such as FlutterView) is hidden.
    final View decorView = activity.getWindow().getDecorView();
    decorView.setVisibility(View.INVISIBLE);
    mutatorView.dispatchWindowVisibilityChanged(View.GONE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.VISIBLE, visibleSurface.getVisibility());
    decorView.setVisibility(View.VISIBLE);

    // Hide and resume while hidden: suppress only VISIBLE SurfaceViews.
    suppressViaWindowResume(mutatorView);
    assertEquals(View.INVISIBLE, visibleSurface.getVisibility());
    assertEquals(View.GONE, pluginGone.getVisibility());
    assertEquals(View.INVISIBLE, pluginInvisible.getVisibility());
    assertEquals(View.INVISIBLE, pluginGoneWhileHidden.getVisibility());
    assertEquals(View.INVISIBLE, pluginGoneBeforeDetach.getVisibility());

    // Plugin-owned GONE set while suppressed must be preserved on both detach and show.
    pluginGoneWhileHidden.setVisibility(View.GONE);
    pluginGoneBeforeDetach.setVisibility(View.GONE);
    mutatorView.removeView(pluginGoneBeforeDetach);
    assertEquals(View.GONE, pluginGoneBeforeDetach.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, visibleSurface.getVisibility());
    assertEquals(View.GONE, pluginGone.getVisibility());
    assertEquals(View.INVISIBLE, pluginInvisible.getVisibility());
    assertEquals(View.GONE, pluginGoneWhileHidden.getVisibility());
  }

  @Test
  public void
      ancestorVisibilityTransitions_suppressWhenMutatorAlreadyHiddenAndRestoreWhenBothShow() {
    final Activity activity = createVisibleActivity();
    final FrameLayout ancestor = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    ancestor.addView(mutatorView);
    activity.setContentView(ancestor);

    // Hiding an ancestor while mutator is VISIBLE keeps the mounted surface alive in foreground.
    ancestor.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    ancestor.setVisibility(View.VISIBLE);

    // Hiding an ancestor while mutator is already GONE (e.g. FlutterView stop) suppresses.
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    ancestor.setVisibility(View.GONE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Showing only mutatorView while ancestor remains GONE keeps SurfaceView suppressed.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Showing ancestor once mutator is VISIBLE restores SurfaceView.
    ancestor.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Showing an ancestor while mutator remains GONE also suppresses before window resume.
    ancestor.setVisibility(View.GONE);
    mutatorView.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    ancestor.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void threeLevelHiddenAncestor_decorViewInvisibleSuppressesAndClearsForegroundExemption() {
    final Activity activity = createVisibleActivity();
    final FrameLayout ancestor = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    ancestor.addView(mutatorView);
    activity.setContentView(ancestor);

    // DecorView -> GONE ancestor (e.g. Add-to-App FlutterView) -> VISIBLE mutatorView.
    // Foreground-hiding ancestor leaves surfaceView mounted and VISIBLE.
    ancestor.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, mutatorView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Activity onStop() sets DecorView INVISIBLE while mutatorView is already effectively hidden:
    // must suppress surfaceView and clear its foreground-mounted exemption.
    final View decorView = activity.getWindow().getDecorView();
    decorView.setVisibility(View.INVISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    surfaceView.setVisibility(View.VISIBLE);
    mutatorView.requestTransparentRegion(surfaceView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Showing DecorView alone keeps it suppressed; showing ancestor restores VISIBLE.
    decorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    ancestor.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void windowResumeWhileHidden_resuppressesPluginVisibleOverwriteAndRestoresOnShow() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    surfaceView.setVisibility(View.VISIBLE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void dynamicAddWhileAttachedAndHidden_suppressesDirectAndNestedBeforeWindowVisibility() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);
    mutatorView.setVisibility(View.GONE);

    final RecordingSurfaceView direct = new RecordingSurfaceView(activity);
    final RecordingSurfaceView nestedSurface = new RecordingSurfaceView(activity);
    mutatorView.addView(direct);
    nested.addView(nestedSurface);

    assertEquals(View.INVISIBLE, direct.getVisibility());
    assertEquals(View.INVISIBLE, direct.lastVisibilityDuringWindowVisible);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, direct.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
  }

  @Test
  public void requestTransparentRegionWhileForegroundHidden_skipsAlreadyMountedSurfaceView() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final RecordingSurfaceView mountedSurface = new RecordingSurfaceView(activity);
    nested.addView(mountedSurface);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);

    // Late requestTransparentRegion from an already-mounted surface keeps it VISIBLE.
    nested.requestTransparentRegion(mountedSurface);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());

    // Dynamically adding a sibling suppresses only the sibling.
    final RecordingSurfaceView sibling = new RecordingSurfaceView(activity);
    nested.addView(sibling);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, sibling.getVisibility());
    assertEquals(View.INVISIBLE, sibling.lastVisibilityDuringWindowVisible);

    // Detaching mountedSurface clears its foreground exemption, so re-adding suppresses it.
    nested.removeView(mountedSurface);
    mountedSurface.lastVisibilityDuringWindowVisible = -1;
    nested.addView(mountedSurface);
    assertEquals(View.INVISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, mountedSurface.lastVisibilityDuringWindowVisible);

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.VISIBLE, sibling.getVisibility());
  }

  @Test
  @Config(sdk = 26)
  public void api26NestedDynamicAddWhileHidden_suppressedOnPreDrawAndListenerCleanedUp() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView mountedSurface = new SurfaceView(activity);
    nested.addView(mountedSurface);
    mutatorView.addView(nested);
    root.addView(mutatorView);
    activity.setContentView(root);

    mutatorView.setVisibility(View.GONE);
    // Plain SurfaceView omits requestTransparentRegion() (matching API 26 AOSP).
    final SurfaceView dynamicNested = new SurfaceView(activity);
    nested.addView(dynamicNested);
    assertEquals(View.VISIBLE, dynamicNested.getVisibility());

    mutatorView.getViewTreeObserver().dispatchOnPreDraw();
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, dynamicNested.getVisibility());

    // Showing restores the dynamically added view.
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, dynamicNested.getVisibility());

    // Verify with a mocked ViewTreeObserver that the listener is registered once when hidden and
    // unregistered on both show and detach.
    final ViewTreeObserver observer = mock(ViewTreeObserver.class);
    when(observer.isAlive()).thenReturn(true);
    final FlutterMutatorView observedMutator =
        new FlutterMutatorView(activity) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return observer;
          }
        };
    root.addView(observedMutator);
    verify(observer, never()).addOnPreDrawListener(any());

    observedMutator.setVisibility(View.GONE);
    observedMutator.setVisibility(View.INVISIBLE);
    final ArgumentCaptor<ViewTreeObserver.OnPreDrawListener> captor =
        ArgumentCaptor.forClass(ViewTreeObserver.OnPreDrawListener.class);
    verify(observer, times(1)).addOnPreDrawListener(captor.capture());

    observedMutator.setVisibility(View.VISIBLE);
    verify(observer, times(1)).removeOnPreDrawListener(captor.getValue());

    reset(observer);
    when(observer.isAlive()).thenReturn(true);
    observedMutator.setVisibility(View.GONE);
    verify(observer, times(1)).addOnPreDrawListener(captor.capture());
    root.removeView(observedMutator);
    verify(observer, times(1)).removeOnPreDrawListener(captor.getValue());
  }

  @Test
  @Config(sdk = 27)
  public void api27AndAbove_doesNotRegisterHiddenPreDrawListener() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);
    final ViewTreeObserver observer = mock(ViewTreeObserver.class);
    when(observer.isAlive()).thenReturn(true);
    final FlutterMutatorView mutatorView =
        new FlutterMutatorView(activity) {
          @Override
          public ViewTreeObserver getViewTreeObserver() {
            return observer;
          }
        };
    root.addView(mutatorView);
    mutatorView.setVisibility(View.GONE);
    verify(observer, never()).addOnPreDrawListener(any());
  }

  @Test
  @Config(sdk = 26)
  public void api26PreDrawSuppression_reentrantGoneToInvisibleDoesNotSkipRemainingSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView mountedSurface = new SurfaceView(activity);
    nested.addView(mountedSurface);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    final boolean[] toggleOnce = {true};
    final SurfaceView firstDynamic =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && toggleOnce[0] && visibility == View.INVISIBLE) {
              toggleOnce[0] = false;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView secondDynamic = new SurfaceView(activity);
    nested.addView(firstDynamic);
    nested.addView(secondDynamic);

    mutatorView.getViewTreeObserver().dispatchOnPreDraw();
    assertFalse(toggleOnce[0]);
    assertEquals(View.VISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, firstDynamic.getVisibility());
    assertEquals(View.INVISIBLE, secondDynamic.getVisibility());
  }

  @Test
  public void reentrantGoneToInvisibleDuringWindowResume_doesNotAbortOrExemptSuppressedViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] toggleOnce = {false};
    final SurfaceView first =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && toggleOnce[0] && visibility == View.INVISIBLE) {
              toggleOnce[0] = false;
              mutatorView.setVisibility(View.INVISIBLE);
            }
          }
        };
    final SurfaceView second = new SurfaceView(activity);
    mutatorView.addView(first);
    mutatorView.addView(second);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    toggleOnce[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());

    // Neither view may remain in foregroundMountedSurfaceViews.
    first.setVisibility(View.VISIBLE);
    second.setVisibility(View.VISIBLE);
    mutatorView.requestTransparentRegion(first);
    mutatorView.requestTransparentRegion(second);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());
  }

  @Test
  public void detachedHiddenMutator_defersSuppressionUntilAttachAndPreservesPluginGone() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    mutatorView.setVisibility(View.GONE);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    final SurfaceView pluginGone = new SurfaceView(activity);
    pluginGone.setVisibility(View.GONE);
    mutatorView.addView(surfaceView);
    mutatorView.addView(pluginGone);

    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.GONE, pluginGone.getVisibility());

    root.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);
    assertEquals(View.GONE, pluginGone.getVisibility());

    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.GONE, pluginGone.getVisibility());
  }

  @Test
  public void attachDetachAndTransfer_restoreImmediatelyOnDetachAndResuppressWhenHidden() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout hiddenAncestor = new FrameLayout(activity);
    hiddenAncestor.setVisibility(View.GONE);
    final FrameLayout visibleSibling = new FrameLayout(activity);
    root.addView(hiddenAncestor);
    root.addView(visibleSibling);
    activity.setContentView(root);

    // Whole-wrapper detach restores VISIBLE; reattach while hidden suppresses before child attach.
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    nested.addView(surfaceView);
    mutatorView.addView(nested);
    visibleSibling.addView(mutatorView);

    suppressViaWindowResume(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    visibleSibling.removeView(mutatorView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    surfaceView.lastVisibilityDuringWindowVisible = -1;
    visibleSibling.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    // Immediate nested transfer to a visible sibling restores VISIBLE before foreign attach.
    final RecordingSurfaceView transferred = new RecordingSurfaceView(activity);
    nested.addView(transferred);
    assertEquals(View.INVISIBLE, transferred.getVisibility());
    nested.removeView(transferred);
    assertEquals(View.VISIBLE, transferred.getVisibility());
    transferred.lastVisibilityDuringWindowVisible = -1;
    visibleSibling.addView(transferred);
    assertEquals(View.VISIBLE, transferred.lastVisibilityDuringWindowVisible);

    // Transferred view is no longer tracked by mutatorView.
    transferred.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, transferred.getVisibility());

    // Moving a VISIBLE mutator into a GONE ancestor suppresses; moving back restores.
    visibleSibling.removeView(mutatorView);
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    hiddenAncestor.addView(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);
    hiddenAncestor.removeView(mutatorView);
    visibleSibling.addView(mutatorView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void bulkRemoveAllViewsAndRemoveViews_restoresAndUntracksSuppressedSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView direct = new SurfaceView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nested.addView(nestedSurface);
    mutatorView.addView(direct);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    mutatorView.removeAllViews();
    assertEquals(View.VISIBLE, direct.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    final SurfaceView first = new SurfaceView(activity);
    final SurfaceView second = new SurfaceView(activity);
    final SurfaceView third = new SurfaceView(activity);
    mutatorView.addView(first);
    mutatorView.addView(second);
    mutatorView.addView(third);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());
    assertEquals(View.INVISIBLE, third.getVisibility());

    mutatorView.removeViews(0, 2);
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());
    assertEquals(View.INVISIBLE, third.getVisibility());

    // Removed views are no longer tracked.
    direct.setVisibility(View.INVISIBLE);
    nestedSurface.setVisibility(View.INVISIBLE);
    first.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, direct.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, third.getVisibility());
  }

  @Test
  public void bulkRemoveAllViews_duringAttachRestoresUnattachedSuppressedSurfaceViews() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    // Override setVisibility() (not onVisibilityChanged(), which View#setFlags() skips while
    // mAttachInfo == null) so removal runs during mutatorView.onAttachedToWindow() strictly before
    // any child attaches. Set a stub animation on the unattached nested container so
    // removeAllViewsInLayout()/removeViewsInternal() take addDisappearingView() instead of calling
    // dispatchDetachedFromWindow() (which they otherwise do whenever the parent has mAttachInfo).
    final int[] detachCount = {0};
    final View.OnAttachStateChangeListener countDetach =
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            detachCount[0]++;
          }
        };

    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    mutatorView.setVisibility(View.GONE);
    final boolean[] removeAllOnSuppress = {true};
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nestedSurface.addOnAttachStateChangeListener(countDetach);
    nested.addView(nestedSurface);
    final SurfaceView direct =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (removeAllOnSuppress[0] && visibility == View.INVISIBLE) {
              removeAllOnSuppress[0] = false;
              assertTrue(mutatorView.isAttachedToWindow());
              assertFalse(nestedSurface.isAttachedToWindow());
              assertFalse(isAttachedToWindow());
              assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
              startStubAnimation(nested);
              mutatorView.removeAllViews();
            }
          }
        };
    mutatorView.addView(nested);
    mutatorView.addView(direct);

    // removeAllViews() invokes onViewRemoved() before clearing child.mParent; unattached
    // nestedSurface must be restored strictly by onViewRemoved() without a detach callback.
    root.addView(mutatorView);
    assertFalse(removeAllOnSuppress[0]);
    assertEquals(0, detachCount[0]);
    assertFalse(nestedSurface.isAttachedToWindow());
    assertFalse(direct.isAttachedToWindow());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());
    assertEquals(View.VISIBLE, direct.getVisibility());
    nestedSurface.setVisibility(View.INVISIBLE);
    direct.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());
    assertEquals(View.INVISIBLE, direct.getVisibility());

    // removeViews() of one unattached animated subtree during attach restores only that subtree
    // while keeping surviving unattached siblings suppressed and tracked.
    final FlutterMutatorView partialMutator = new FlutterMutatorView(activity);
    partialMutator.setVisibility(View.GONE);
    final boolean[] removeRangeOnSuppress = {true};
    final FrameLayout removedNested = new FrameLayout(activity);
    final SurfaceView removedNestedSurface = new SurfaceView(activity);
    removedNestedSurface.addOnAttachStateChangeListener(countDetach);
    removedNested.addView(removedNestedSurface);
    final SurfaceView survivor = new SurfaceView(activity);
    final SurfaceView trigger =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (removeRangeOnSuppress[0] && visibility == View.INVISIBLE) {
              removeRangeOnSuppress[0] = false;
              assertTrue(partialMutator.isAttachedToWindow());
              assertFalse(removedNestedSurface.isAttachedToWindow());
              assertFalse(survivor.isAttachedToWindow());
              assertFalse(isAttachedToWindow());
              assertEquals(View.INVISIBLE, removedNestedSurface.getVisibility());
              assertEquals(View.INVISIBLE, survivor.getVisibility());
              startStubAnimation(removedNested);
              partialMutator.removeViews(0, 1);
            }
          }
        };
    partialMutator.addView(removedNested);
    partialMutator.addView(survivor);
    partialMutator.addView(trigger);

    root.addView(partialMutator);
    assertFalse(removeRangeOnSuppress[0]);
    assertEquals(0, detachCount[0]);
    assertFalse(removedNestedSurface.isAttachedToWindow());
    assertEquals(View.VISIBLE, removedNestedSurface.getVisibility());
    assertTrue(survivor.isAttachedToWindow());
    assertTrue(trigger.isAttachedToWindow());
    assertEquals(View.INVISIBLE, survivor.getVisibility());
    assertEquals(View.INVISIBLE, trigger.getVisibility());

    removedNestedSurface.setVisibility(View.INVISIBLE);
    partialMutator.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, removedNestedSurface.getVisibility());
    assertEquals(View.VISIBLE, survivor.getVisibility());
    assertEquals(View.VISIBLE, trigger.getVisibility());
  }

  @Test
  public void startViewTransitionRemove_restoresSuppressedSurfaceViewsOnEndViewTransition() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView direct = new SurfaceView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView nestedSurface = new SurfaceView(activity);
    nested.addView(nestedSurface);
    mutatorView.addView(direct);
    mutatorView.addView(nested);
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    mutatorView.startViewTransition(direct);
    mutatorView.removeView(direct);
    mutatorView.startViewTransition(nested);
    mutatorView.removeView(nested);
    assertTrue(direct.isAttachedToWindow());
    assertTrue(nestedSurface.isAttachedToWindow());
    assertEquals(View.INVISIBLE, direct.getVisibility());
    assertEquals(View.INVISIBLE, nestedSurface.getVisibility());

    mutatorView.endViewTransition(direct);
    mutatorView.endViewTransition(nested);
    assertFalse(direct.isAttachedToWindow());
    assertFalse(nestedSurface.isAttachedToWindow());
    assertEquals(View.VISIBLE, direct.getVisibility());
    assertEquals(View.VISIBLE, nestedSurface.getVisibility());

    direct.setVisibility(View.INVISIBLE);
    nestedSurface.setVisibility(View.GONE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, direct.getVisibility());
    assertEquals(View.GONE, nestedSurface.getVisibility());
  }

  @Test
  public void removeViewDuringRunningAnimation_keepsDetachListenerAliveUntilDetach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView directAnimated = new SurfaceView(activity);
    final FrameLayout nestedAnimatedContainer = new FrameLayout(activity);
    final SurfaceView nestedAnimated = new SurfaceView(activity);
    nestedAnimatedContainer.addView(nestedAnimated);
    final SurfaceView shownMidAnim = new SurfaceView(activity);
    final FrameLayout survivingNested = new FrameLayout(activity);
    final SurfaceView innerAnimated = new SurfaceView(activity);
    survivingNested.addView(innerAnimated);
    final SurfaceView detachedWithMutator = new SurfaceView(activity);
    mutatorView.addView(directAnimated);
    mutatorView.addView(nestedAnimatedContainer);
    mutatorView.addView(shownMidAnim);
    mutatorView.addView(survivingNested);
    mutatorView.addView(detachedWithMutator);
    root.addView(mutatorView);
    activity.setContentView(root);

    suppressViaWindowResume(mutatorView);

    // Removing views with a running Animation clears mParent while keeping them attached as
    // disappearing children until the animation finishes and detaches them.
    startStubAnimation(directAnimated);
    startStubAnimation(nestedAnimatedContainer);
    startStubAnimation(innerAnimated);
    mutatorView.removeView(directAnimated);
    mutatorView.removeView(nestedAnimatedContainer);
    survivingNested.removeView(innerAnimated);
    assertNull(directAnimated.getParent());
    assertNull(nestedAnimatedContainer.getParent());
    assertNull(innerAnimated.getParent());
    assertTrue(directAnimated.isAttachedToWindow());
    assertTrue(nestedAnimated.isAttachedToWindow());
    assertTrue(innerAnimated.isAttachedToWindow());

    // Layout, invalidation, and hidden visibility updates while animating must not drop the
    // detach listener before detachment completes.
    mutatorView.requestLayout();
    mutatorView.isLayoutRequested();
    mutatorView.invalidate();
    mutatorView.setVisibility(View.INVISIBLE);
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, directAnimated.getVisibility());
    assertEquals(View.INVISIBLE, nestedAnimated.getVisibility());
    assertEquals(View.INVISIBLE, innerAnimated.getVisibility());

    mutatorView.clearDisappearingChildren();
    survivingNested.clearDisappearingChildren();
    assertFalse(directAnimated.isAttachedToWindow());
    assertFalse(nestedAnimated.isAttachedToWindow());
    assertFalse(innerAnimated.isAttachedToWindow());
    assertEquals(View.VISIBLE, directAnimated.getVisibility());
    assertEquals(View.VISIBLE, nestedAnimated.getVisibility());
    assertEquals(View.VISIBLE, innerAnimated.getVisibility());

    // Showing the mutator mid-animation must also leave the detach listener active so
    // shownMidAnim is restored when its disappearing animation finishes rather than stranded.
    startStubAnimation(shownMidAnim);
    mutatorView.removeView(shownMidAnim);
    assertNull(shownMidAnim.getParent());
    assertTrue(shownMidAnim.isAttachedToWindow());
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, shownMidAnim.getVisibility());
    mutatorView.clearDisappearingChildren();
    assertFalse(shownMidAnim.isAttachedToWindow());
    assertEquals(View.VISIBLE, shownMidAnim.getVisibility());

    // Detaching the mutator itself while a child is mid-animation also restores it.
    suppressViaWindowResume(mutatorView);
    startStubAnimation(detachedWithMutator);
    mutatorView.removeView(detachedWithMutator);
    assertNull(detachedWithMutator.getParent());
    assertTrue(detachedWithMutator.isAttachedToWindow());
    root.removeView(mutatorView);
    assertFalse(detachedWithMutator.isAttachedToWindow());
    assertEquals(View.VISIBLE, detachedWithMutator.getVisibility());

    // Detached views are no longer tracked.
    directAnimated.setVisibility(View.INVISIBLE);
    shownMidAnim.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, directAnimated.getVisibility());
    assertEquals(View.INVISIBLE, shownMidAnim.getVisibility());
  }

  @Test
  public void removeViewDuringRunningAnimation_clearsForegroundMountedExemptionOnDetach() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final RecordingSurfaceView mountedSurface = new RecordingSurfaceView(activity);
    mutatorView.addView(mountedSurface);
    activity.setContentView(mutatorView);

    mutatorView.setVisibility(View.GONE);
    startStubAnimation(mountedSurface);
    mutatorView.removeView(mountedSurface);
    assertNull(mountedSurface.getParent());
    assertTrue(mountedSurface.isAttachedToWindow());

    mutatorView.clearDisappearingChildren();
    assertFalse(mountedSurface.isAttachedToWindow());
    mountedSurface.clearAnimation();
    mountedSurface.lastVisibilityDuringWindowVisible = -1;
    mutatorView.addView(mountedSurface);
    assertEquals(View.INVISIBLE, mountedSurface.getVisibility());
    assertEquals(View.INVISIBLE, mountedSurface.lastVisibilityDuringWindowVisible);
  }

  @Test
  public void reentrantVisibilityUpdates_completeFinalVisibilityAndReconcilePluginSelfHide() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final int[] mode = {0};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView != this) {
              return;
            }
            if (mode[0] == 1 && visibility == View.INVISIBLE) {
              mode[0] = 0;
              mutatorView.setVisibility(View.VISIBLE);
            } else if (mode[0] == 2 && visibility == View.INVISIBLE) {
              mode[0] = 0;
              mutatorView.setVisibility(View.VISIBLE);
              setVisibility(View.GONE);
            } else if (mode[0] == 3 && visibility == View.VISIBLE) {
              mode[0] = 0;
              mutatorView.setVisibility(View.GONE);
              mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
              setVisibility(View.GONE);
            } else if (mode[0] == 4 && visibility == View.INVISIBLE) {
              mode[0] = 0;
              startStubAnimation(this);
              mutatorView.removeView(this);
            }
          }
        };
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    // Mode 1: re-entrant show during suppression completes with VISIBLE.
    mutatorView.setVisibility(View.GONE);
    mode[0] = 1;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);

    // Mode 2: re-entrant show + plugin GONE during suppression preserves GONE. Both INVISIBLE and
    // GONE are non-VISIBLE, so SurfaceView's mViewVisibility stays false without re-applying GONE.
    mutatorView.setVisibility(View.GONE);
    mode[0] = 2;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.GONE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);

    // Mode 3: re-entrant hide + plugin GONE during engine restore reconciles completed visibility.
    surfaceView.setVisibility(View.VISIBLE);
    suppressViaWindowResume(mutatorView);
    mode[0] = 3;
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.GONE, surfaceView.getVisibility());
    assertEquals(View.GONE, surfaceView.lastCompletedVisibility);

    // Mode 4: re-entrant animated removal during suppression keeps detach listener alive.
    surfaceView.setVisibility(View.VISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    mutatorView.setVisibility(View.GONE);
    mode[0] = 4;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertNull(surfaceView.getParent());
    assertTrue(surfaceView.isAttachedToWindow());
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    mutatorView.clearDisappearingChildren();
    assertFalse(surfaceView.isAttachedToWindow());
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void pluginSelfShowDuringEngineSuppression_reconcilesCompletedVisibilityAndUntracks() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] forceVisibleOnSuppress = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && forceVisibleOnSuppress[0] && visibility == View.INVISIBLE) {
              forceVisibleOnSuppress[0] = false;
              setVisibility(View.VISIBLE);
            }
          }
        };
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    // Without reconciling the mirror polarity, the outer SurfaceView#setVisibility(INVISIBLE)
    // frame would overwrite mViewVisibility = false while getVisibility() remains VISIBLE.
    mutatorView.setVisibility(View.GONE);
    forceVisibleOnSuppress[0] = true;
    mutatorView.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertFalse(forceVisibleOnSuppress[0]);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);

    // Also untracked: setting plugin INVISIBLE before show leaves it INVISIBLE.
    surfaceView.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);

    // Subsequent normal hide -> resume -> show works cleanly when plugin stops overriding.
    surfaceView.setVisibility(View.VISIBLE);
    suppressViaWindowResume(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);
  }

  @Test
  public void pluginSelfHideDuringEngineRestore_reconcilesCompletedVisibilityForGoneAndInvisible() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] hideToGone = {false};
    final boolean[] hideToInvisible = {false};
    final CompletionTrackingSurfaceView goneSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && hideToGone[0] && visibility == View.VISIBLE) {
              hideToGone[0] = false;
              setVisibility(View.GONE);
            }
          }
        };
    final CompletionTrackingSurfaceView invisibleSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && hideToInvisible[0] && visibility == View.VISIBLE) {
              hideToInvisible[0] = false;
              setVisibility(View.INVISIBLE);
            }
          }
        };
    mutatorView.addView(goneSurface);
    mutatorView.addView(invisibleSurface);
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    hideToGone[0] = true;
    hideToInvisible[0] = true;
    mutatorView.setVisibility(View.VISIBLE);

    assertEquals(View.GONE, goneSurface.getVisibility());
    assertEquals(View.GONE, goneSurface.lastCompletedVisibility);
    assertEquals(View.INVISIBLE, invisibleSurface.getVisibility());
    assertEquals(View.INVISIBLE, invisibleSurface.lastCompletedVisibility);

    // Subsequent hide -> resume -> show preserves both plugin-owned visibilities.
    suppressViaWindowResume(mutatorView);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.GONE, goneSurface.getVisibility());
    assertEquals(View.INVISIBLE, invisibleSurface.getVisibility());
  }

  @Test
  public void restoreSuppressedSurfaceViews_handlesReentrantHideAndSiblingRemoval() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final boolean[] rehideOnce = {false};
    final boolean[] removeSecondOnce = {false};
    final SurfaceView[] pair = new SurfaceView[2];
    for (int i = 0; i < 2; i++) {
      final int index = i;
      pair[i] =
          new SurfaceView(activity) {
            @Override
            protected void onVisibilityChanged(View changedView, int visibility) {
              super.onVisibilityChanged(changedView, visibility);
              if (changedView != this || visibility != View.VISIBLE) {
                return;
              }
              if (rehideOnce[0]) {
                rehideOnce[0] = false;
                suppressViaWindowResume(mutatorView);
              } else if (removeSecondOnce[0]) {
                removeSecondOnce[0] = false;
                mutatorView.removeView(pair[1 - index]);
              }
            }
          };
      mutatorView.addView(pair[i]);
    }
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    rehideOnce[0] = true;
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, pair[0].getVisibility());
    assertEquals(View.INVISIBLE, pair[1].getVisibility());

    removeSecondOnce[0] = true;
    mutatorView.setVisibility(View.VISIBLE);
    assertFalse(removeSecondOnce[0]);
    assertEquals(View.VISIBLE, pair[0].getVisibility());
    assertEquals(View.VISIBLE, pair[1].getVisibility());
  }

  @Test
  public void pluginGoneThenInvisibleWhileSuppressed_followsDocumentedVisibilityFlagContract() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutatorView = new FlutterMutatorView(activity);
    final SurfaceView surfaceView = new SurfaceView(activity);
    mutatorView.addView(surfaceView);
    activity.setContentView(mutatorView);

    suppressViaWindowResume(mutatorView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Without layout/invalidation/focus overrides, a direct GONE -> INVISIBLE round-trip with no
    // intervening suppression pass or show leaves Android's visibility flag at INVISIBLE, matching
    // the suppression sentinel, so show restores VISIBLE.
    surfaceView.setVisibility(View.GONE);
    surfaceView.setVisibility(View.INVISIBLE);
    mutatorView.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  @Config(sdk = 26)
  public void api26_onViewDetachedFromWindowSetVisibilityGone_doesNotLeakPreDrawListener() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final ViewTreeObserver observer = mock(ViewTreeObserver.class);
    when(observer.isAlive()).thenReturn(true);
    final FlutterMutatorView mutator = newObservedMutator(activity, observer);
    mutator.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            // isAttachedToWindow() is still true here during dispatchDetachedFromWindow().
            mutator.setVisibility(View.GONE);
          }
        });
    root.addView(mutator);
    root.removeView(mutator);
    verify(observer, never()).addOnPreDrawListener(any());
  }

  @Test
  @Config(sdk = 26)
  public void api26_onDetachedFromWindowRestoreSetsInvisible_doesNotLeakPreDrawListener() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final ViewTreeObserver observer = mock(ViewTreeObserver.class);
    when(observer.isAlive()).thenReturn(true);
    final FlutterMutatorView mutator = newObservedMutator(activity, observer);
    mutator.setVisibility(View.GONE);
    final FrameLayout nested = new FrameLayout(activity);
    final boolean[] toggleOnRestore = {false};
    final SurfaceView first =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (toggleOnRestore[0] && visibility == View.VISIBLE) {
              toggleOnRestore[0] = false;
              mutator.setVisibility(View.INVISIBLE);
            }
          }
        };
    final boolean[] detachDuringAttach = {true};
    final SurfaceView second =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (detachDuringAttach[0] && visibility == View.INVISIBLE) {
              detachDuringAttach[0] = false;
              nested.removeView(first);
              toggleOnRestore[0] = true;
              root.removeView(mutator);
            }
          }
        };
    nested.addView(first);
    mutator.addView(nested);
    mutator.addView(second);

    root.addView(mutator);
    assertFalse(toggleOnRestore[0]);
    verify(observer, never()).addOnPreDrawListener(any());
  }

  @Test
  @Config(sdk = 26)
  public void api26_unattachedNestedRemovalDuringAttach_restoresImmediatelyAndCleansUpOnDetach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final ViewTreeObserver observer = mock(ViewTreeObserver.class);
    when(observer.isAlive()).thenReturn(true);
    final FlutterMutatorView mutator = newObservedMutator(activity, observer);
    mutator.setVisibility(View.GONE);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView removedChild = new SurfaceView(activity);
    final boolean[] removeDuringAttach = {true};
    final SurfaceView sibling =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (removeDuringAttach[0] && visibility == View.INVISIBLE) {
              removeDuringAttach[0] = false;
              nested.removeView(removedChild);
            }
          }
        };
    nested.addView(removedChild);
    mutator.addView(nested);
    mutator.addView(sibling);

    root.addView(mutator);
    assertEquals(View.VISIBLE, removedChild.getVisibility());
    final ArgumentCaptor<ViewTreeObserver.OnPreDrawListener> captor =
        ArgumentCaptor.forClass(ViewTreeObserver.OnPreDrawListener.class);
    verify(observer, times(1)).addOnPreDrawListener(captor.capture());
    root.removeView(mutator);
    verify(observer, times(1)).removeOnPreDrawListener(captor.getValue());
  }

  @Test
  public void onViewDetachedFromWindow_addViewDoesNotSuppressOnDetachingMutator() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    activity.setContentView(root);

    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    mutator.setVisibility(View.GONE);
    final SurfaceView addedDuringDetach = new SurfaceView(activity);
    mutator.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            mutator.addView(addedDuringDetach);
          }
        });
    root.addView(mutator);
    root.removeView(mutator);
    assertFalse(mutator.isAttachedToWindow());
    assertEquals(View.VISIBLE, addedDuringDetach.getVisibility());
  }

  @Test
  public void reentrantShowHideResumeDuringSuppression_keepsSurfaceViewSuppressedAndTracked() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final boolean[] fireOnce = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && fireOnce[0] && visibility == View.INVISIBLE) {
              fireOnce[0] = false;
              mutator.setVisibility(View.VISIBLE);
              mutator.setVisibility(View.GONE);
              mutator.dispatchWindowVisibilityChanged(View.GONE);
              mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            }
          }
        };
    mutator.addView(surfaceView);
    activity.setContentView(mutator);

    mutator.setVisibility(View.GONE);
    fireOnce[0] = true;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);
    mutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void reentrantPluginVisibleThenResumeDuringSuppression_keepsSurfaceViewSuppressed() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final boolean[] fireOnce = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && fireOnce[0] && visibility == View.INVISIBLE) {
              fireOnce[0] = false;
              setVisibility(View.VISIBLE);
              mutator.dispatchWindowVisibilityChanged(View.GONE);
              mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            }
          }
        };
    mutator.addView(surfaceView);
    activity.setContentView(mutator);

    mutator.setVisibility(View.GONE);
    fireOnce[0] = true;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);
    mutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void reentrantShowThenHideDuringSuppression_preservesForegroundMountedExemption() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final boolean[] fireOnce = {false};
    final SurfaceView surfaceView =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && fireOnce[0] && visibility == View.INVISIBLE) {
              fireOnce[0] = false;
              mutator.setVisibility(View.VISIBLE);
              mutator.setVisibility(View.GONE);
            }
          }
        };
    mutator.addView(surfaceView);
    activity.setContentView(mutator);

    mutator.setVisibility(View.GONE);
    fireOnce[0] = true;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    mutator.requestTransparentRegion(surfaceView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void alwaysReassertingPluginDuringSuppression_boundsRetriesAndReconcilesVisibility() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final boolean[] alwaysReassert = {false};
    final int[] setVisibilityCalls = {0};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            setVisibilityCalls[0]++;
            if (setVisibilityCalls[0] > 20) {
              fail("Unbounded setVisibility retry loop detected");
            }
            super.setVisibility(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && alwaysReassert[0] && visibility == View.INVISIBLE) {
              setVisibility(View.VISIBLE);
              mutator.requestTransparentRegion(this);
            }
          }
        };
    mutator.addView(surfaceView);
    activity.setContentView(mutator);

    mutator.setVisibility(View.GONE);
    setVisibilityCalls[0] = 0;
    alwaysReassert[0] = true;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertTrue(setVisibilityCalls[0] <= 10);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);

    // Once the plugin stops reasserting, a later independent resume suppresses normally.
    alwaysReassert[0] = false;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);
    mutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void alternatingReentrantVisibilityCycle_terminatesWithConsistentCompletedVisibility() {
    final Activity activity = createVisibleActivity();
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final boolean[] cycleActive = {false};
    final int[] setVisibilityCalls = {0};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            setVisibilityCalls[0]++;
            if (setVisibilityCalls[0] > 20) {
              fail("Unbounded alternating setVisibility cycle detected");
            }
            super.setVisibility(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView != this || !cycleActive[0]) {
              return;
            }
            if (visibility == View.INVISIBLE) {
              mutator.setVisibility(View.VISIBLE);
            } else if (visibility == View.VISIBLE) {
              mutator.setVisibility(View.GONE);
              mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            }
          }
        };
    mutator.addView(surfaceView);
    activity.setContentView(mutator);

    mutator.setVisibility(View.GONE);
    setVisibilityCalls[0] = 0;
    cycleActive[0] = true;
    mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertTrue(setVisibilityCalls[0] <= 10);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);

    // Recovers cleanly on subsequent hide/resume/show/removal without resetting surfaceView.
    cycleActive[0] = false;
    mutator.setVisibility(View.VISIBLE);
    suppressViaWindowResume(mutator);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    mutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    suppressViaWindowResume(mutator);
    mutator.removeView(surfaceView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void alternatingReentrantVisibilityCycle_startingFromRestore_honorsOwedVisibleRestore() {
    final Activity activity = createVisibleActivity();

    // Finite 4-flip sequence starting from restore that hits the drain cap while host ends VISIBLE.
    final FlutterMutatorView finiteMutator = new FlutterMutatorView(activity);
    final int[] remainingFlips = {0};
    final int[] finiteCalls = {0};
    final CompletionTrackingSurfaceView finiteSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            finiteCalls[0]++;
            if (finiteCalls[0] > 20) {
              fail("Unbounded alternating setVisibility cycle detected");
            }
            super.setVisibility(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView != this || remainingFlips[0] <= 0) {
              return;
            }
            remainingFlips[0]--;
            if (visibility == View.VISIBLE) {
              finiteMutator.setVisibility(View.GONE);
              finiteMutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            } else if (visibility == View.INVISIBLE) {
              finiteMutator.setVisibility(View.VISIBLE);
            }
          }
        };
    finiteMutator.addView(finiteSurface);
    activity.setContentView(finiteMutator);
    suppressViaWindowResume(finiteMutator);
    assertEquals(View.INVISIBLE, finiteSurface.getVisibility());

    finiteCalls[0] = 0;
    remainingFlips[0] = 4;
    finiteMutator.setVisibility(View.VISIBLE);
    assertEquals(0, remainingFlips[0]);
    assertTrue(finiteCalls[0] <= 10);
    assertEquals(View.VISIBLE, finiteMutator.getVisibility());
    assertEquals(View.VISIBLE, finiteSurface.getVisibility());
    assertEquals(View.VISIBLE, finiteSurface.lastCompletedVisibility);

    // Recovers cleanly without manually resetting finiteSurface's visibility flag.
    suppressViaWindowResume(finiteMutator);
    assertEquals(View.INVISIBLE, finiteSurface.getVisibility());
    finiteMutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, finiteSurface.getVisibility());
    suppressViaWindowResume(finiteMutator);
    finiteMutator.removeView(finiteSurface);
    assertEquals(View.VISIBLE, finiteSurface.getVisibility());

    // Unbounded alternating cycle starting from restore also terminates at VISIBLE and recovers.
    final FlutterMutatorView cycleMutator = new FlutterMutatorView(activity);
    final boolean[] cycleActive = {false};
    final int[] cycleCalls = {0};
    final CompletionTrackingSurfaceView cycleSurface =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            cycleCalls[0]++;
            if (cycleCalls[0] > 20) {
              fail("Unbounded alternating setVisibility cycle detected");
            }
            super.setVisibility(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView != this || !cycleActive[0]) {
              return;
            }
            if (visibility == View.VISIBLE) {
              cycleMutator.setVisibility(View.GONE);
              cycleMutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            } else if (visibility == View.INVISIBLE) {
              cycleMutator.setVisibility(View.VISIBLE);
            }
          }
        };
    cycleMutator.addView(cycleSurface);
    activity.setContentView(cycleMutator);
    suppressViaWindowResume(cycleMutator);

    cycleCalls[0] = 0;
    cycleActive[0] = true;
    cycleMutator.setVisibility(View.VISIBLE);
    assertTrue(cycleCalls[0] <= 10);
    assertEquals(View.VISIBLE, cycleSurface.getVisibility());
    assertEquals(View.VISIBLE, cycleSurface.lastCompletedVisibility);

    cycleActive[0] = false;
    cycleMutator.setVisibility(View.VISIBLE);
    suppressViaWindowResume(cycleMutator);
    assertEquals(View.INVISIBLE, cycleSurface.getVisibility());
    cycleMutator.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, cycleSurface.getVisibility());
  }

  @Test
  public void directTransferDuringSuppression_preservesTargetHiddenAndVisibleVisibility() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout visibleSibling = new FrameLayout(activity);
    root.addView(visibleSibling);
    activity.setContentView(root);

    final FlutterMutatorView sourceHidden = new FlutterMutatorView(activity);
    final FlutterMutatorView targetHidden = new FlutterMutatorView(activity);
    targetHidden.setVisibility(View.GONE);
    final boolean[] transferHidden = {false};
    final CompletionTrackingSurfaceView toHidden =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && transferHidden[0] && visibility == View.INVISIBLE) {
              transferHidden[0] = false;
              sourceHidden.removeView(this);
              targetHidden.addView(this);
            }
          }
        };
    sourceHidden.addView(toHidden);
    root.addView(sourceHidden);
    root.addView(targetHidden);
    sourceHidden.setVisibility(View.GONE);
    transferHidden[0] = true;
    sourceHidden.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertSame(targetHidden, toHidden.getParent());
    assertEquals(View.INVISIBLE, toHidden.getVisibility());
    assertEquals(View.INVISIBLE, toHidden.lastCompletedVisibility);
    targetHidden.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, toHidden.getVisibility());

    final FlutterMutatorView sourceVisible = new FlutterMutatorView(activity);
    final boolean[] transferVisible = {false};
    final CompletionTrackingSurfaceView toVisible =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && transferVisible[0] && visibility == View.INVISIBLE) {
              transferVisible[0] = false;
              sourceVisible.removeView(this);
              visibleSibling.addView(this);
            }
          }
        };
    sourceVisible.addView(toVisible);
    root.addView(sourceVisible);
    sourceVisible.setVisibility(View.GONE);
    transferVisible[0] = true;
    sourceVisible.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertSame(visibleSibling, toVisible.getParent());
    assertEquals(View.VISIBLE, toVisible.getVisibility());
    assertEquals(View.VISIBLE, toVisible.lastCompletedVisibility);
  }

  @Test
  public void directShowAndTransferDuringSuppression_flushesPendingRestoreBeforeTargetAttach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView source = new FlutterMutatorView(activity);
    final FlutterMutatorView target = new FlutterMutatorView(activity);
    target.setVisibility(View.GONE);
    final boolean[] showAndTransfer = {false};
    final SurfaceView surfaceView =
        new SurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && showAndTransfer[0] && visibility == View.INVISIBLE) {
              showAndTransfer[0] = false;
              source.setVisibility(View.VISIBLE);
              source.removeView(this);
              target.addView(this);
            }
          }
        };
    source.addView(surfaceView);
    root.addView(source);
    root.addView(target);
    activity.setContentView(root);

    source.setVisibility(View.GONE);
    showAndTransfer[0] = true;
    source.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertSame(target, surfaceView.getParent());
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    target.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void
      nestedShowAndTransferDuringSuppression_toHiddenTarget_staysSuppressedUntilTargetShows() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView source = new FlutterMutatorView(activity);
    final FrameLayout nestedSource = new FrameLayout(activity);
    final FlutterMutatorView target = new FlutterMutatorView(activity);
    final FrameLayout nestedTarget = new FrameLayout(activity);
    target.setVisibility(View.GONE);
    final boolean[] transferOnce = {false};
    final int[] visibilityOnTargetWindowVisible = {-1};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            if (getParent() != null) {
              getParent().requestTransparentRegion(this);
            }
          }

          @Override
          protected void onWindowVisibilityChanged(int visibility) {
            if (visibility == View.VISIBLE && getParent() == nestedTarget) {
              visibilityOnTargetWindowVisible[0] = getVisibility();
            }
            super.onWindowVisibilityChanged(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && transferOnce[0] && visibility == View.INVISIBLE) {
              transferOnce[0] = false;
              source.setVisibility(View.VISIBLE);
              nestedSource.removeView(this);
              nestedTarget.addView(this);
            }
          }
        };
    nestedSource.addView(surfaceView);
    source.addView(nestedSource);
    target.addView(nestedTarget);
    root.addView(source);
    root.addView(target);
    activity.setContentView(root);

    source.setVisibility(View.GONE);
    transferOnce[0] = true;
    source.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertFalse(transferOnce[0]);
    assertSame(nestedTarget, surfaceView.getParent());
    assertEquals(View.INVISIBLE, visibilityOnTargetWindowVisible[0]);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastCompletedVisibility);

    target.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);
  }

  @Test
  public void
      nestedShowAndTransferDuringSuppression_toVisibleTarget_restoresBeforeTargetCallback() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView source = new FlutterMutatorView(activity);
    final FrameLayout nestedSource = new FrameLayout(activity);
    final FlutterMutatorView target = new FlutterMutatorView(activity);
    final FrameLayout nestedTarget = new FrameLayout(activity);
    final boolean[] transferOnce = {false};
    final int[] visibilityOnTargetWindowVisible = {-1};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onWindowVisibilityChanged(int visibility) {
            if (visibility == View.VISIBLE && getParent() == nestedTarget) {
              visibilityOnTargetWindowVisible[0] = getVisibility();
            }
            super.onWindowVisibilityChanged(visibility);
          }

          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this && transferOnce[0] && visibility == View.INVISIBLE) {
              transferOnce[0] = false;
              source.setVisibility(View.VISIBLE);
              nestedSource.removeView(this);
              nestedTarget.addView(this);
            }
          }
        };
    nestedSource.addView(surfaceView);
    source.addView(nestedSource);
    target.addView(nestedTarget);
    root.addView(source);
    root.addView(target);
    activity.setContentView(root);

    source.setVisibility(View.GONE);
    transferOnce[0] = true;
    source.dispatchWindowVisibilityChanged(View.VISIBLE);
    assertFalse(transferOnce[0]);
    assertSame(nestedTarget, surfaceView.getParent());
    assertEquals(View.VISIBLE, visibilityOnTargetWindowVisible[0]);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);

    // Subsequent target hide -> resume -> show behaves normally without source interference.
    suppressViaWindowResume(target);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    target.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void nestedRemoveView_reentrantRequestTransparentRegionDuringRestore_doesNotResuppress() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout visibleSibling = new FrameLayout(activity);
    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final boolean[] requestOnRestore = {false};
    final CompletionTrackingSurfaceView surfaceView =
        new CompletionTrackingSurfaceView(activity) {
          @Override
          protected void onVisibilityChanged(View changedView, int visibility) {
            super.onVisibilityChanged(changedView, visibility);
            if (changedView == this
                && requestOnRestore[0]
                && visibility == View.VISIBLE
                && getParent() != null) {
              requestOnRestore[0] = false;
              getParent().requestTransparentRegion(this);
            }
          }
        };
    nested.addView(surfaceView);
    mutator.addView(nested);
    root.addView(mutator);
    root.addView(visibleSibling);
    activity.setContentView(root);
    suppressViaWindowResume(mutator);

    requestOnRestore[0] = true;
    nested.removeView(surfaceView);
    assertFalse(requestOnRestore[0]);
    visibleSibling.addView(surfaceView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastCompletedVisibility);
    surfaceView.setVisibility(View.INVISIBLE);
    mutator.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
  }

  @Test
  public void unattachedNestedReparentDuringAttach_toVisibleSibling_restoresAndUntracks() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FrameLayout visibleSibling = new FrameLayout(activity);
    root.addView(visibleSibling);
    activity.setContentView(root);

    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    mutator.setVisibility(View.GONE);
    final FrameLayout nested = new FrameLayout(activity);
    final SurfaceView movedSurface = new SurfaceView(activity);
    nested.addView(movedSurface);
    final boolean[] reparentOnce = {true};
    final SurfaceView trigger =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (reparentOnce[0] && visibility == View.INVISIBLE) {
              reparentOnce[0] = false;
              nested.removeView(movedSurface);
              visibleSibling.addView(movedSurface);
            }
          }
        };
    mutator.addView(nested);
    mutator.addView(trigger);
    root.addView(mutator);
    assertFalse(reparentOnce[0]);
    assertSame(visibleSibling, movedSurface.getParent());
    assertEquals(View.VISIBLE, movedSurface.getVisibility());
    movedSurface.setVisibility(View.INVISIBLE);
    mutator.setVisibility(View.VISIBLE);
    root.removeView(mutator);
    assertEquals(View.INVISIBLE, movedSurface.getVisibility());
  }

  @Test
  public void unattachedNestedReparentDuringAttach_toHiddenNestedSubtree_transfersSuppression() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView target = new FlutterMutatorView(activity);
    final FrameLayout nestedTarget = new FrameLayout(activity);
    target.setVisibility(View.GONE);
    target.addView(nestedTarget);
    root.addView(target);
    activity.setContentView(root);

    final FlutterMutatorView source = new FlutterMutatorView(activity);
    source.setVisibility(View.GONE);
    final FrameLayout nestedSource = new FrameLayout(activity);
    final List<Integer> movedVisibilityCalls = new ArrayList<>();
    final RecordingSurfaceView movedSurface =
        new RecordingSurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            movedVisibilityCalls.add(visibility);
            super.setVisibility(visibility);
          }
        };
    nestedSource.addView(movedSurface);
    final boolean[] reparentOnce = {true};
    final SurfaceView trigger =
        new SurfaceView(activity) {
          @Override
          public void setVisibility(int visibility) {
            super.setVisibility(visibility);
            if (reparentOnce[0] && visibility == View.INVISIBLE) {
              reparentOnce[0] = false;
              nestedSource.removeView(movedSurface);
              nestedTarget.addView(movedSurface);
            }
          }
        };
    source.addView(nestedSource);
    source.addView(trigger);
    root.addView(source);

    assertFalse(reparentOnce[0]);
    assertSame(nestedTarget, movedSurface.getParent());
    assertEquals(View.INVISIBLE, movedSurface.getVisibility());
    assertEquals(View.INVISIBLE, movedSurface.lastVisibilityDuringWindowVisible);
    // Ownership transferred directly without transiently restoring VISIBLE.
    assertFalse(movedVisibilityCalls.contains(View.VISIBLE));

    // Old wrapper can no longer mutate movedSurface.
    source.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, movedSurface.getVisibility());

    // New owner restores movedSurface when shown.
    target.setVisibility(View.VISIBLE);
    assertEquals(View.VISIBLE, movedSurface.getVisibility());

    // A plugin-owned INVISIBLE surface moved into a hidden subtree is never adopted.
    target.setVisibility(View.GONE);
    final SurfaceView pluginInvisible = new SurfaceView(activity);
    pluginInvisible.setVisibility(View.INVISIBLE);
    nestedTarget.addView(pluginInvisible);
    target.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, pluginInvisible.getVisibility());
  }

  @Test
  public void laterAttachStateListenerOnDetach_doesNotResuppressAndAllowsImmediateReuse() {
    final Activity activity = createVisibleActivity();
    final FrameLayout root = new FrameLayout(activity);
    final FlutterMutatorView oldHost = new FlutterMutatorView(activity);
    final FrameLayout nested = new FrameLayout(activity);
    final FrameLayout visibleSibling = new FrameLayout(activity);
    final RecordingSurfaceView surfaceView = new RecordingSurfaceView(activity);
    nested.addView(surfaceView);
    oldHost.addView(nested);
    root.addView(oldHost);
    root.addView(visibleSibling);
    activity.setContentView(root);

    suppressViaWindowResume(oldHost);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Registered after suppression so it runs after oldHost's detach listener in the same
    // dispatchDetachedFromWindow() pass while mAttachInfo and mParent are still non-null.
    final boolean[] requestOnDetach = {true};
    surfaceView.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            if (requestOnDetach[0] && v.getParent() != null) {
              requestOnDetach[0] = false;
              v.getParent().requestTransparentRegion(v);
            }
          }
        });

    nested.removeView(surfaceView);
    assertFalse(requestOnDetach[0]);
    assertFalse(surfaceView.isAttachedToWindow());
    assertEquals(View.VISIBLE, surfaceView.getVisibility());

    // Immediate reuse in the same hidden host still suppresses before window-visible callback.
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    nested.addView(surfaceView);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());
    assertEquals(View.INVISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    // Detach again with a listener registered after the second suppression and immediately reuse
    // in a visible host.
    final boolean[] requestOnSecondDetach = {true};
    surfaceView.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            if (requestOnSecondDetach[0] && v.getParent() != null) {
              requestOnSecondDetach[0] = false;
              v.getParent().requestTransparentRegion(v);
            }
          }
        });
    nested.removeView(surfaceView);
    assertFalse(requestOnSecondDetach[0]);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    surfaceView.lastVisibilityDuringWindowVisible = -1;
    visibleSibling.addView(surfaceView);
    assertEquals(View.VISIBLE, surfaceView.getVisibility());
    assertEquals(View.VISIBLE, surfaceView.lastVisibilityDuringWindowVisible);

    // Showing oldHost must not overwrite a plugin-owned hide on the reused view.
    surfaceView.setVisibility(View.INVISIBLE);
    oldHost.setVisibility(View.VISIBLE);
    assertEquals(View.INVISIBLE, surfaceView.getVisibility());

    // Same guarantee when detaching a foreground-mounted (non-suppressed) SurfaceView while hidden.
    final RecordingSurfaceView foregroundSurface = new RecordingSurfaceView(activity);
    nested.addView(foregroundSurface);
    oldHost.setVisibility(View.GONE);
    assertEquals(View.VISIBLE, foregroundSurface.getVisibility());
    final boolean[] requestOnForegroundDetach = {true};
    foregroundSurface.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            if (requestOnForegroundDetach[0] && v.getParent() != null) {
              requestOnForegroundDetach[0] = false;
              v.getParent().requestTransparentRegion(v);
            }
          }
        });
    nested.removeView(foregroundSurface);
    assertFalse(requestOnForegroundDetach[0]);
    assertEquals(View.VISIBLE, foregroundSurface.getVisibility());
  }

  @Test
  public void nestedContainerDetachWithTwoSuppressedChildren_keepsBothVisibleAndSupportsReattach() {
    final Activity activity = createVisibleActivity();
    final FrameLayout firstRoot = new FrameLayout(activity);
    final FrameLayout secondRoot = new FrameLayout(activity);
    final FrameLayout top = new FrameLayout(activity);
    top.addView(firstRoot);
    top.addView(secondRoot);
    activity.setContentView(top);

    final FlutterMutatorView mutator = new FlutterMutatorView(activity);
    final FrameLayout outer = new FrameLayout(activity);
    final FrameLayout inner = new FrameLayout(activity);
    final RecordingSurfaceView first = new RecordingSurfaceView(activity);
    final RecordingSurfaceView second = new RecordingSurfaceView(activity);
    inner.addView(first);
    inner.addView(second);
    outer.addView(inner);
    mutator.addView(outer);
    firstRoot.addView(mutator);

    suppressViaWindowResume(mutator);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());

    // When outer removes inner, first finishes detaching (mAttachInfo == null) before second.
    // Rescanning via requestTransparentRegion or window resume inside second's detach listener must
    // not prematurely clear first's departure marker or re-suppress first.
    final boolean[] fired = {false};
    second.addOnAttachStateChangeListener(
        new View.OnAttachStateChangeListener() {
          @Override
          public void onViewAttachedToWindow(View v) {}

          @Override
          public void onViewDetachedFromWindow(View v) {
            if (!fired[0]) {
              fired[0] = true;
              assertFalse(first.isAttachedToWindow());
              assertEquals(View.VISIBLE, first.getVisibility());
              mutator.requestTransparentRegion(outer);
              mutator.dispatchWindowVisibilityChanged(View.VISIBLE);
            }
          }
        });

    outer.removeView(inner);
    assertTrue(fired[0]);
    assertFalse(first.isAttachedToWindow());
    assertFalse(second.isAttachedToWindow());
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());

    // Immediate reuse inside the hidden host suppresses both before onWindowVisibilityChanged.
    first.lastVisibilityDuringWindowVisible = -1;
    second.lastVisibilityDuringWindowVisible = -1;
    outer.addView(inner);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());
    assertEquals(View.INVISIBLE, first.lastVisibilityDuringWindowVisible);
    assertEquals(View.INVISIBLE, second.lastVisibilityDuringWindowVisible);

    // Whole-wrapper detach and re-attach while hidden suppresses both before window callback.
    firstRoot.removeView(mutator);
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());
    first.lastVisibilityDuringWindowVisible = -1;
    second.lastVisibilityDuringWindowVisible = -1;
    secondRoot.addView(mutator);
    assertEquals(View.INVISIBLE, first.getVisibility());
    assertEquals(View.INVISIBLE, second.getVisibility());
    assertEquals(View.INVISIBLE, first.lastVisibilityDuringWindowVisible);
    assertEquals(View.INVISIBLE, second.lastVisibilityDuringWindowVisible);

    // Whole-wrapper detach, show, and re-attach leaves both VISIBLE.
    secondRoot.removeView(mutator);
    mutator.setVisibility(View.VISIBLE);
    first.lastVisibilityDuringWindowVisible = -1;
    second.lastVisibilityDuringWindowVisible = -1;
    firstRoot.addView(mutator);
    assertEquals(View.VISIBLE, first.getVisibility());
    assertEquals(View.VISIBLE, second.getVisibility());
    assertEquals(View.VISIBLE, first.lastVisibilityDuringWindowVisible);
    assertEquals(View.VISIBLE, second.lastVisibilityDuringWindowVisible);
  }

  private static FlutterMutatorView newObservedMutator(Context context, ViewTreeObserver observer) {
    return new FlutterMutatorView(context) {
      @Override
      public ViewTreeObserver getViewTreeObserver() {
        return observer;
      }
    };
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

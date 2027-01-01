// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.mutatorsstack;

import static android.view.View.OnFocusChangeListener;
import static io.flutter.Build.API_LEVELS;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Path;
import android.os.Build;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.view.ViewTreeObserver;
import android.view.accessibility.AccessibilityEvent;
import android.widget.FrameLayout;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import io.flutter.embedding.android.AndroidTouchProcessor;
import io.flutter.plugin.platform.PlatformViewGestureTracker;
import io.flutter.util.ViewUtils;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;

/**
 * A view that applies the {@link io.flutter.embedding.engine.mutatorsstack.FlutterMutatorsStack} to
 * its children.
 */
public class FlutterMutatorView extends FrameLayout {
  private FlutterMutatorsStack mutatorsStack;
  private float screenDensity;
  private int left;
  private int top;

  private final AndroidTouchProcessor androidTouchProcessor;
  private final PlatformViewGestureTracker gestureTracker = new PlatformViewGestureTracker();

  private static final int NO_PENDING_TARGET = -1;
  private static final int MAX_VISIBILITY_DRAIN_ITERATIONS = 4;

  // SurfaceViews mid-dispatchDetachedFromWindow() after our detach hook ran. Kept static with weak
  // keys so a detached SurfaceView never retains an old FlutterMutatorView while excluding it from
  // re-suppression (including by a sibling's detach callback in the same container) until it
  // genuinely reattaches.
  private static final Set<SurfaceView> DEPARTING_SURFACE_VIEWS =
      Collections.newSetFromMap(new WeakHashMap<>());
  private static final View.OnAttachStateChangeListener DEPARTURE_CLEAR_LISTENER =
      new View.OnAttachStateChangeListener() {
        @Override
        public void onViewAttachedToWindow(@NonNull View view) {
          view.removeOnAttachStateChangeListener(this);
          if (view instanceof SurfaceView) {
            final SurfaceView surfaceView = (SurfaceView) view;
            DEPARTING_SURFACE_VIEWS.remove(surfaceView);
            final FlutterMutatorView host = findContainingMutator(surfaceView);
            if (host != null && host.isActivelyAttached() && host.isEffectivelyHidden()) {
              host.suppressSurfaceViewsInSubtree(surfaceView, /* skipForegroundMounted= */ true);
            }
          }
        }

        @Override
        public void onViewDetachedFromWindow(@NonNull View view) {}
      };

  // Descendant SurfaceViews suppressed to View.INVISIBLE by this view (weak keys avoid leaks).
  private final Set<SurfaceView> suppressedSurfaceViews =
      Collections.newSetFromMap(new WeakHashMap<>());
  // Attached visible SurfaceViews left VISIBLE on a foreground hide so late
  // requestTransparentRegion() calls or sibling adds do not tear them down. Kept disjoint from
  // suppressedSurfaceViews and cleared on show, detach, window visibility change, or suppression.
  private final Set<SurfaceView> foregroundMountedSurfaceViews =
      Collections.newSetFromMap(new WeakHashMap<>());
  // Latest queued engine visibility (or NO_PENDING_TARGET while an engine setVisibility() call is
  // executing), serializing re-entrant updates against SurfaceView#setVisibility()'s
  // super.setVisibility() -> mViewVisibility order.
  private final Map<SurfaceView, Integer> inProgressVisibilityTargets = new WeakHashMap<>();
  // Mirrors onAttachedToWindow()/onDetachedFromWindow() because View#isAttachedToWindow() stays
  // true until after onDetachedFromWindow() and OnAttachStateChangeListeners finish.
  private boolean attachedToWindow;
  private boolean wasEffectivelyHidden;
  @Nullable private ViewTreeObserver.OnPreDrawListener hiddenPreDrawListener;
  @Nullable private ViewTreeObserver hiddenPreDrawObserver;

  private final View.OnAttachStateChangeListener suppressedDetachListener =
      new View.OnAttachStateChangeListener() {
        @Override
        public void onViewAttachedToWindow(@NonNull View view) {
          if (view instanceof SurfaceView && !isDescendant(view, null)) {
            view.removeOnAttachStateChangeListener(this);
            restoreOnDetach((SurfaceView) view, /* allowTransfer= */ true);
          }
        }

        @Override
        public void onViewDetachedFromWindow(@NonNull View view) {
          view.removeOnAttachStateChangeListener(this);
          if (view instanceof SurfaceView) {
            final SurfaceView surfaceView = (SurfaceView) view;
            markDeparting(surfaceView);
            restoreOnDetach(surfaceView, /* allowTransfer= */ false);
          }
        }
      };
  // Kept attached while a re-entrant VISIBLE restore is queued in inProgressVisibilityTargets
  // after leaving suppressedSurfaceViews (e.g. show -> nested remove -> add to another host).
  private final View.OnAttachStateChangeListener pendingRestoreDetachListener =
      new View.OnAttachStateChangeListener() {
        @Override
        public void onViewAttachedToWindow(@NonNull View view) {
          if (view instanceof SurfaceView && !isDescendant(view, null)) {
            flushPendingRestoreOnDeparture((SurfaceView) view, /* allowTransfer= */ true);
          }
        }

        @Override
        public void onViewDetachedFromWindow(@NonNull View view) {
          view.removeOnAttachStateChangeListener(this);
          if (view instanceof SurfaceView) {
            final SurfaceView surfaceView = (SurfaceView) view;
            markDeparting(surfaceView);
            flushPendingRestoreOnDeparture(surfaceView, /* allowTransfer= */ false);
          }
        }
      };
  private final View.OnAttachStateChangeListener foregroundMountedDetachListener =
      new View.OnAttachStateChangeListener() {
        @Override
        public void onViewAttachedToWindow(@NonNull View view) {}

        @Override
        public void onViewDetachedFromWindow(@NonNull View view) {
          view.removeOnAttachStateChangeListener(this);
          if (view instanceof SurfaceView) {
            final SurfaceView surfaceView = (SurfaceView) view;
            foregroundMountedSurfaceViews.remove(surfaceView);
            markDeparting(surfaceView);
          }
        }
      };

  /**
   * Initialize the FlutterMutatorView. Use this to set the screenDensity, which will be used to
   * correct the final transform matrix.
   */
  public FlutterMutatorView(
      @NonNull Context context,
      float screenDensity,
      @Nullable AndroidTouchProcessor androidTouchProcessor) {
    super(context, null);
    this.screenDensity = screenDensity;
    this.androidTouchProcessor = androidTouchProcessor;
  }

  /** Initialize the FlutterMutatorView. */
  public FlutterMutatorView(@NonNull Context context) {
    this(context, 1, /* androidTouchProcessor=*/ null);
  }

  @Nullable @VisibleForTesting ViewTreeObserver.OnGlobalFocusChangeListener activeFocusListener;

  /**
   * Sets a focus change listener that notifies when the current view or any of its descendant views
   * have received focus.
   *
   * <p>If there's an active focus listener, it will first remove the current listener, and then add
   * the new one.
   *
   * @param userFocusListener A user provided focus listener.
   */
  public void setOnDescendantFocusChangeListener(@NonNull OnFocusChangeListener userFocusListener) {
    unsetOnDescendantFocusChangeListener();

    final View mutatorView = this;
    final ViewTreeObserver observer = getViewTreeObserver();
    if (observer.isAlive() && activeFocusListener == null) {
      activeFocusListener =
          new ViewTreeObserver.OnGlobalFocusChangeListener() {
            @Override
            public void onGlobalFocusChanged(View oldFocus, View newFocus) {
              userFocusListener.onFocusChange(mutatorView, ViewUtils.childHasFocus(mutatorView));
            }
          };
      observer.addOnGlobalFocusChangeListener(activeFocusListener);
    }
  }

  /** Unsets any active focus listener. */
  public void unsetOnDescendantFocusChangeListener() {
    final ViewTreeObserver observer = getViewTreeObserver();
    if (observer.isAlive() && activeFocusListener != null) {
      final ViewTreeObserver.OnGlobalFocusChangeListener currFocusListener = activeFocusListener;
      activeFocusListener = null;
      observer.removeOnGlobalFocusChangeListener(currFocusListener);
    }
  }

  /**
   * Pass the necessary parameters to the view so it can apply correct mutations to its children,
   * including opacity from {@link FlutterMutatorsStack#getFinalOpacity()}.
   */
  public void readyToDisplay(
      @NonNull FlutterMutatorsStack mutatorsStack, int left, int top, int width, int height) {
    readyToDisplay(mutatorsStack, left, top, width, height, /*applyOpacity=*/ true);
  }

  /**
   * Pass the necessary parameters to the view so it can apply correct mutations to its children.
   *
   * @param mutatorsStack The mutator stack containing clipping paths, transforms, and opacity.
   * @param left The left offset of this view in its parent.
   * @param top The top offset of this view in its parent.
   * @param width The width of this view.
   * @param height The height of this view.
   * @param applyOpacity Whether to update this view's alpha from {@link
   *     FlutterMutatorsStack#getFinalOpacity()}. When {@code false}, the view's alpha and layer
   *     type are left unchanged.
   */
  public void readyToDisplay(
      @NonNull FlutterMutatorsStack mutatorsStack,
      int left,
      int top,
      int width,
      int height,
      boolean applyOpacity) {
    this.mutatorsStack = mutatorsStack;
    this.left = left;
    this.top = top;
    FrameLayout.LayoutParams layoutParams =
        new FrameLayout.LayoutParams(width, height, Gravity.LEFT | Gravity.TOP);
    layoutParams.leftMargin = left;
    layoutParams.topMargin = top;
    setLayoutParams(layoutParams);
    setWillNotDraw(false);
    if (applyOpacity) {
      updateOpacity();
    }
  }

  // Apply opacity via View.setAlpha rather than View.LAYER_TYPE_HARDWARE. Flutter's minSdk (24) is
  // above API 23, where HWUI automatically uses a transient offscreen layer when 0 < alpha < 1 and
  // hasOverlappingRendering() is true, and releases it once alpha returns to 1.0 (or skips drawing
  // at 0.0). Guarding on getAlpha() avoids allocating View.TransformationInfo for opaque views.
  private void updateOpacity() {
    final float finalOpacity = mutatorsStack.getFinalOpacity();
    final float clampedOpacity =
        Float.isNaN(finalOpacity) ? 0.0f : Math.max(0.0f, Math.min(1.0f, finalOpacity));
    if (getAlpha() != clampedOpacity) {
      setAlpha(clampedOpacity);
    }
  }

  @Override
  public void draw(Canvas canvas) {
    // Apply all clippings on the parent canvas.
    canvas.save();
    for (Path path : mutatorsStack.getFinalClippingPaths()) {
      // Reverse the current offset.
      //
      // The frame of this view includes the final offset of the bounding rect.
      // We need to apply all the mutators to the view, which includes the mutation that leads to
      // the final offset. We should reverse this final offset, both as a translate mutation and to
      // all the clipping paths
      Path pathCopy = new Path(path);
      pathCopy.offset(-left, -top);
      canvas.clipPath(pathCopy);
    }

    super.draw(canvas);
    canvas.restore();
  }

  @Override
  public void dispatchDraw(Canvas canvas) {
    // Apply all the transforms on the child canvas.
    canvas.save();

    canvas.concat(getPlatformViewMatrix());
    super.dispatchDraw(canvas);
    canvas.restore();
  }

  private Matrix getPlatformViewMatrix() {
    Matrix finalMatrix = new Matrix(mutatorsStack.getFinalMatrix());

    // Reverse scale based on screen scale.
    //
    // The Android frame is set based on the logical resolution instead of physical.
    // (https://developer.android.com/training/multiscreen/screendensities).
    // However, flow is based on the physical resolution. For example, 1000 pixels in flow equals
    // 500 points in Android. And until this point, we did all the calculation based on the flow
    // resolution. So we need to scale down to match Android's logical resolution.
    finalMatrix.preScale(1 / screenDensity, 1 / screenDensity);

    // Reverse the current offset.
    //
    // The frame of this view includes the final offset of the bounding rect.
    // We need to apply all the mutators to the view, which includes the mutation that leads to
    // the final offset. We should reverse this final offset, both as a translate mutation and to
    // all the clipping paths
    finalMatrix.postTranslate(-left, -top);

    return finalMatrix;
  }

  /** Intercept the events here and do not propagate them to the child platform views. */
  @Override
  public boolean onInterceptTouchEvent(MotionEvent event) {
    return true;
  }

  @Override
  public boolean requestSendAccessibilityEvent(View child, AccessibilityEvent event) {
    final View embeddedView = getChildAt(0);
    if (embeddedView != null
        && embeddedView.getImportantForAccessibility()
            == View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS) {
      return false;
    }
    // Forward the request only if the embedded view is in the Flutter accessibility tree.
    // The embedded view may be ignored when the framework doesn't populate a SemanticNode
    // for the current platform view.
    // See AccessibilityBridge for more.
    return super.requestSendAccessibilityEvent(child, event);
  }

  /**
   * Informs this view that Flutter has won the gesture arena for the active touch sequence.
   *
   * <p>Subsequent {@link MotionEvent#ACTION_MOVE} events will request unbuffered dispatch to
   * minimize latency and prevent stutter for Flutter-driven gestures (e.g., scrolling).
   *
   * @param gestureId The identifier (downTime) of the gesture that Flutter won. Unbuffered dispatch
   *     is only enabled if this matches the currently active gesture's downTime.
   */
  public void onFlutterWonGesture(long gestureId) {
    gestureTracker.onFlutterWonGesture(gestureId);
  }

  @VisibleForTesting
  public boolean getFlutterWonGesture() {
    return gestureTracker.getFlutterWonGesture();
  }

  @VisibleForTesting
  boolean isGestureActive() {
    return gestureTracker.isGestureActive();
  }

  @VisibleForTesting
  long getCurrentDownTime() {
    return gestureTracker.getCurrentDownTime();
  }

  @VisibleForTesting
  void requestUnbuffered(MotionEvent event) {
    requestUnbufferedDispatch(event);
  }

  @Override
  @SuppressLint("ClickableViewAccessibility")
  public boolean onTouchEvent(MotionEvent event) {
    if (androidTouchProcessor == null) {
      return super.onTouchEvent(event);
    }
    gestureTracker.onTouchEvent(event, this::requestUnbuffered);
    final Matrix screenMatrix = new Matrix();
    screenMatrix.postTranslate(getLeft(), getTop());
    return androidTouchProcessor.onTouchEvent(event, screenMatrix);
  }

  @Override
  public void setVisibility(int visibility) {
    final int previousVisibility = getVisibility();
    final boolean wasAttached = isAttachedToWindow();
    super.setVisibility(visibility);
    final int currentVisibility = getVisibility();
    // View#setVisibility only dispatches onVisibilityChanged while attached to a window.
    if (previousVisibility != currentVisibility && !wasAttached) {
      handleVisibilityChange(this, currentVisibility);
    }
  }

  @Override
  protected void onVisibilityChanged(@NonNull View changedView, int visibility) {
    super.onVisibilityChanged(changedView, visibility);
    handleVisibilityChange(changedView, visibility);
  }

  @Override
  protected void onWindowVisibilityChanged(int visibility) {
    super.onWindowVisibilityChanged(visibility);
    if (suppressedSurfaceViews == null) {
      return;
    }
    clearForegroundMountedSurfaceViews();
    // Dispatched top-down before child SurfaceViews run onWindowVisibilityChanged(VISIBLE) and
    // before ViewRootImpl#notifySurfaceCreated().
    if (visibility == View.VISIBLE && isEffectivelyHidden()) {
      suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
    }
  }

  @Override
  protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    if (suppressedSurfaceViews == null) {
      return;
    }
    attachedToWindow = true;
    clearForegroundMountedSurfaceViews();
    wasEffectivelyHidden = isEffectivelyHidden();
    if (wasEffectivelyHidden) {
      // Suppress before ViewGroup#dispatchAttachedToWindow attaches child SurfaceViews.
      suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
    } else {
      restoreSuppressedSurfaceViews();
    }
    // Restore any unattached nested entries removed without reattaching elsewhere during attach.
    for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
      if (!surfaceView.isAttachedToWindow() && !isDescendant(surfaceView, null)) {
        restoreAndUntrackSurfaceView(surfaceView);
      }
    }
    syncHiddenPreDrawListener();
  }

  @Override
  protected void onDetachedFromWindow() {
    attachedToWindow = false;
    unregisterHiddenPreDrawListener();
    clearForegroundMountedSurfaceViews();
    if (suppressedSurfaceViews != null) {
      for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
        if (!surfaceView.isAttachedToWindow()) {
          restoreAndUntrackSurfaceView(surfaceView);
        }
      }
    }
    wasEffectivelyHidden = getVisibility() != View.VISIBLE;
    super.onDetachedFromWindow();
  }

  @Override
  public void requestTransparentRegion(@Nullable View child) {
    super.requestTransparentRegion(child);
    // SurfaceView#onAttachedToWindow calls this before onWindowVisibilityChanged(VISIBLE).
    if (suppressedSurfaceViews != null && child != null && isEffectivelyHidden()) {
      // Skip already-detached descendants so a sibling's detach callback cannot re-suppress a
      // child whose mAttachInfo is already null while their shared container is detaching.
      suppressSurfaceViewsInSubtree(
          child, /* skipForegroundMounted= */ true, /* requireAttached= */ true);
    }
  }

  @Override
  public void onViewAdded(@Nullable View child) {
    super.onViewAdded(child);
    // Defer detached children until onAttachedToWindow(); while attached, also handles API 26
    // direct adds where SurfaceView#onAttachedToWindow omits requestTransparentRegion().
    if (suppressedSurfaceViews != null
        && child != null
        && isActivelyAttached()
        && isEffectivelyHidden()) {
      suppressSurfaceViewsInSubtree(child, /* skipForegroundMounted= */ true);
    }
  }

  @Override
  public void onViewRemoved(@Nullable View child) {
    super.onViewRemoved(child);
    if (suppressedSurfaceViews == null || child == null) {
      return;
    }
    // Keep tracking while still attached (startViewTransition or a running Animation defers
    // detach) so the detach listener restores VISIBLE when detachment completes. Exclude child
    // because removeAllViewsInLayout()/removeViewsInternal() fire this before clearing mParent.
    for (SurfaceView surfaceView : snapshotSet(foregroundMountedSurfaceViews)) {
      if (!surfaceView.isAttachedToWindow() && !isDescendant(surfaceView, child)) {
        untrack(foregroundMountedSurfaceViews, foregroundMountedDetachListener, surfaceView);
      }
    }
    for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
      if (!surfaceView.isAttachedToWindow() && !isDescendant(surfaceView, child)) {
        restoreAndUntrackSurfaceView(surfaceView);
      }
    }
    // Flush any pending VISIBLE restore synchronously on removal so an immediate transfer into
    // another host does not observe a stale INVISIBLE flag before the outer call unwinds.
    for (SurfaceView surfaceView : snapshotSet(inProgressVisibilityTargets.keySet())) {
      if (!surfaceView.isAttachedToWindow() && !isDescendant(surfaceView, child)) {
        flushPendingRestoreOnDeparture(surfaceView, /* allowTransfer= */ false);
      }
    }
  }

  /**
   * Synchronizes descendant {@link SurfaceView} visibility while this view is effectively hidden.
   *
   * <p>{@link SurfaceView} checks only its own visibility ({@code mViewVisibility}), ignoring
   * ancestor visibility, so a still-{@code VISIBLE} descendant recreates (and on Android 13 and
   * below, shows) its {@code SurfaceControl} on window resume or attach while hidden. Ordinary
   * foreground hides leave already-mounted surfaces {@code VISIBLE} so RenderThread hides them
   * without tearing down the surface.
   *
   * <p>Suppressed {@code SurfaceView}s are set to {@code View.INVISIBLE}, preserving plugin-owned
   * {@code View.GONE} (pre-existing or set while hidden) and pre-existing {@code View.INVISIBLE}.
   * This class does not override layout, invalidation, or focus callbacks to infer intermediate
   * plugin visibility changes: a plugin explicitly toggling {@code GONE -> INVISIBLE} (or {@code
   * VISIBLE -> INVISIBLE}) while suppressed without showing this view is outside what Android's
   * visibility flags can distinguish, and will be restored to {@code View.VISIBLE} on show or
   * detach. Likewise, if a plugin explicitly calls {@code setVisibility(View.VISIBLE)} after resume
   * while this view remains hidden, it stays {@code View.VISIBLE} until the next stop, resume, or
   * show (except on API 26, where the pre-draw listener re-suppresses it).
   *
   * <p>See https://github.com/flutter/flutter/issues/177167.
   */
  private void handleVisibilityChange(@NonNull View changedView, int visibility) {
    if (suppressedSurfaceViews == null) {
      return;
    }
    final boolean previouslyHidden = wasEffectivelyHidden;
    final boolean currentlyHidden = isEffectivelyHidden();
    wasEffectivelyHidden = currentlyHidden;
    if (!currentlyHidden) {
      clearForegroundMountedSurfaceViews();
      restoreSuppressedSurfaceViews();
    } else if (changedView != this && (visibility == View.VISIBLE || previouslyHidden)) {
      // Suppress when an ancestor shows while this view stays hidden (e.g. onStart), or hides while
      // already effectively hidden (e.g. DecorView onStop over a GONE FlutterView before API 26-29
      // windowStopped(false) runs in performRestart).
      clearForegroundMountedSurfaceViews();
      suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
    } else if (isActivelyAttached() && !previouslyHidden) {
      ViewUtils.traverseHierarchy(
          this,
          view -> {
            if (view instanceof SurfaceView) {
              final SurfaceView surfaceView = (SurfaceView) view;
              if (surfaceView.isAttachedToWindow()
                  && effectiveVisibility(surfaceView) == View.VISIBLE
                  && !isDeparting(surfaceView)
                  && !suppressedSurfaceViews.contains(surfaceView)) {
                track(foregroundMountedSurfaceViews, foregroundMountedDetachListener, surfaceView);
              }
            }
            return false;
          });
    }
    syncHiddenPreDrawListener();
  }

  private void restoreSuppressedSurfaceViews() {
    for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
      if (isEffectivelyHidden()) {
        return;
      }
      if (!isDescendant(surfaceView, null) && surfaceView.isAttachedToWindow()) {
        // Still attached (e.g. a running Animation cleared mParent before detach); keep the detach
        // listener alive so eventual detachment restores VISIBLE.
        continue;
      }
      restoreAndUntrackSurfaceView(surfaceView);
    }
  }

  private void suppressSurfaceViewsInSubtree(@NonNull View root, boolean skipForegroundMounted) {
    suppressSurfaceViewsInSubtree(root, skipForegroundMounted, /* requireAttached= */ false);
  }

  private void suppressSurfaceViewsInSubtree(
      @NonNull View root, boolean skipForegroundMounted, boolean requireAttached) {
    if (!isActivelyAttached()) {
      return;
    }
    final List<SurfaceView> toUpdate =
        collectSurfaceViewsToSuppress(root, skipForegroundMounted, requireAttached, null);
    if (toUpdate == null) {
      return;
    }
    for (SurfaceView surfaceView : toUpdate) {
      if (!isActivelyAttached() || !isEffectivelyHidden()) {
        return;
      }
      if (isDescendant(surfaceView, null)
          && shouldSuppressSurfaceView(surfaceView, skipForegroundMounted, requireAttached)) {
        untrack(foregroundMountedSurfaceViews, foregroundMountedDetachListener, surfaceView);
        track(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
        applyEngineSurfaceViewVisibility(surfaceView, View.INVISIBLE);
      }
    }
  }

  @Nullable
  private List<SurfaceView> collectSurfaceViewsToSuppress(
      @NonNull View root,
      boolean skipForegroundMounted,
      boolean requireAttached,
      @Nullable List<SurfaceView> out) {
    if (root instanceof SurfaceView) {
      if (shouldSuppressSurfaceView((SurfaceView) root, skipForegroundMounted, requireAttached)) {
        if (out == null) {
          out = new ArrayList<>();
        }
        out.add((SurfaceView) root);
      }
    } else if (root instanceof ViewGroup) {
      final ViewGroup group = (ViewGroup) root;
      for (int i = 0; i < group.getChildCount(); i++) {
        final View child = group.getChildAt(i);
        if (child != null) {
          out = collectSurfaceViewsToSuppress(child, skipForegroundMounted, requireAttached, out);
        }
      }
    }
    return out;
  }

  private boolean shouldSuppressSurfaceView(
      @NonNull SurfaceView surfaceView, boolean skipForegroundMounted, boolean requireAttached) {
    if (isDeparting(surfaceView)
        || (requireAttached && !surfaceView.isAttachedToWindow())
        || (skipForegroundMounted && foregroundMountedSurfaceViews.contains(surfaceView))) {
      return false;
    }
    final int visibility = effectiveVisibility(surfaceView);
    if (visibility == View.VISIBLE) {
      return true;
    }
    if (visibility != View.INVISIBLE) {
      untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
    }
    return false;
  }

  private int effectiveVisibility(@NonNull SurfaceView surfaceView) {
    final int actual = surfaceView.getVisibility();
    if (actual == View.INVISIBLE) {
      final Integer pending = inProgressVisibilityTargets.get(surfaceView);
      if (pending != null && pending == View.VISIBLE) {
        return View.VISIBLE;
      }
    }
    return actual;
  }

  private void applyEngineSurfaceViewVisibility(
      @NonNull SurfaceView surfaceView, int targetVisibility) {
    final Integer previous = inProgressVisibilityTargets.put(surfaceView, targetVisibility);
    if (previous != null) {
      if (targetVisibility == View.VISIBLE && previous != View.VISIBLE) {
        surfaceView.addOnAttachStateChangeListener(pendingRestoreDetachListener);
      } else if (targetVisibility != View.VISIBLE && previous == View.VISIBLE) {
        surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
      }
      return;
    }
    try {
      int desired = targetVisibility;
      int previousDesired = NO_PENDING_TARGET;
      int previousActual = NO_PENDING_TARGET;
      int iterations = 0;
      while (true) {
        final Integer cleared = inProgressVisibilityTargets.put(surfaceView, NO_PENDING_TARGET);
        if (cleared != null && cleared == View.VISIBLE) {
          surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
        }
        surfaceView.setVisibility(desired);
        iterations++;
        final Integer pending = inProgressVisibilityTargets.get(surfaceView);
        int next = pending != null ? pending : NO_PENDING_TARGET;
        final int actual = surfaceView.getVisibility();
        if (actual == View.GONE) {
          untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
          next = NO_PENDING_TARGET;
        } else if (next == View.INVISIBLE
            && (!suppressedSurfaceViews.contains(surfaceView)
                || isDeparting(surfaceView)
                || !isDescendant(surfaceView, null)
                || !isActivelyAttached()
                || !isEffectivelyHidden())) {
          untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
          next = NO_PENDING_TARGET;
        } else if (next == View.VISIBLE && suppressedSurfaceViews.contains(surfaceView)) {
          next = NO_PENDING_TARGET;
        }
        final boolean noProgress =
            next == desired && desired == previousDesired && actual == previousActual;
        if (next != NO_PENDING_TARGET
            && (next != desired || next != actual)
            && !noProgress
            && iterations < MAX_VISIBILITY_DRAIN_ITERATIONS) {
          previousDesired = desired;
          previousActual = actual;
          desired = next;
          continue;
        }
        if (next == View.VISIBLE
            && desired == View.INVISIBLE
            && actual == View.INVISIBLE
            && !suppressedSurfaceViews.contains(surfaceView)) {
          // The drain cap stopped on an engine-owned INVISIBLE with an outstanding VISIBLE restore
          // after untracking; issue one terminal non-looping restore so the view is not stranded.
          final Integer dropped = inProgressVisibilityTargets.put(surfaceView, NO_PENDING_TARGET);
          if (dropped != null && dropped == View.VISIBLE) {
            surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
          }
          surfaceView.setVisibility(View.VISIBLE);
          untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
          final int finalActual = surfaceView.getVisibility();
          if (finalActual != View.VISIBLE) {
            surfaceView.setVisibility(finalActual);
          }
          return;
        }
        if (actual != View.INVISIBLE) {
          untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
        }
        if ((desired == View.VISIBLE) != (actual == View.VISIBLE)) {
          // A plugin flipped visibility synchronously, or a detach/transfer restored the flag
          // mid-suppression, leaving SurfaceView's mViewVisibility out of sync with its flags.
          // Re-apply once without reopening the retry loop.
          untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
          final Integer dropped = inProgressVisibilityTargets.put(surfaceView, NO_PENDING_TARGET);
          if (dropped != null && dropped == View.VISIBLE) {
            surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
          }
          surfaceView.setVisibility(actual);
          if (surfaceView.getVisibility() != View.INVISIBLE) {
            untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView);
          }
        }
        return;
      }
    } finally {
      final Integer remaining = inProgressVisibilityTargets.remove(surfaceView);
      if (remaining != null && remaining == View.VISIBLE) {
        surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
      }
    }
  }

  private void restoreOnDetach(@NonNull SurfaceView surfaceView, boolean allowTransfer) {
    if (!untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView)) {
      return;
    }
    if (inProgressVisibilityTargets.containsKey(surfaceView)) {
      // Clear any queued target and restore/transfer synchronously so an immediate attach into
      // another host observes the right owner; the outer applyEngineSurfaceViewVisibility() call
      // reconciles mViewVisibility only if actual visibility still differs when it unwinds.
      inProgressVisibilityTargets.put(surfaceView, NO_PENDING_TARGET);
      surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
      if (surfaceView.getVisibility() == View.INVISIBLE
          && !(allowTransfer && transferSuppressionToContainingMutator(surfaceView))) {
        surfaceView.setVisibility(View.VISIBLE);
      }
      return;
    }
    if (surfaceView.getVisibility() != View.INVISIBLE) {
      return;
    }
    if (allowTransfer && transferSuppressionToContainingMutator(surfaceView)) {
      return;
    }
    applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
  }

  private void flushPendingRestoreOnDeparture(
      @NonNull SurfaceView surfaceView, boolean allowTransfer) {
    surfaceView.removeOnAttachStateChangeListener(pendingRestoreDetachListener);
    final Integer pending = inProgressVisibilityTargets.get(surfaceView);
    if (pending == null || pending != View.VISIBLE) {
      return;
    }
    inProgressVisibilityTargets.put(surfaceView, NO_PENDING_TARGET);
    if (surfaceView.getVisibility() != View.INVISIBLE) {
      return;
    }
    if (allowTransfer && transferSuppressionToContainingMutator(surfaceView)) {
      return;
    }
    surfaceView.setVisibility(View.VISIBLE);
  }

  private boolean transferSuppressionToContainingMutator(@NonNull SurfaceView surfaceView) {
    final FlutterMutatorView newOwner = findContainingMutator(surfaceView);
    if (newOwner == null
        || newOwner == this
        || !newOwner.isActivelyAttached()
        || !newOwner.isEffectivelyHidden()
        || isDeparting(surfaceView)) {
      return false;
    }
    untrack(
        newOwner.foregroundMountedSurfaceViews,
        newOwner.foregroundMountedDetachListener,
        surfaceView);
    track(newOwner.suppressedSurfaceViews, newOwner.suppressedDetachListener, surfaceView);
    return true;
  }

  @Nullable
  private static FlutterMutatorView findContainingMutator(@NonNull View view) {
    for (ViewParent parent = view.getParent(); parent != null; parent = parent.getParent()) {
      if (parent instanceof FlutterMutatorView) {
        return (FlutterMutatorView) parent;
      }
    }
    return null;
  }

  private static void markDeparting(@NonNull SurfaceView surfaceView) {
    if (surfaceView.isAttachedToWindow() && DEPARTING_SURFACE_VIEWS.add(surfaceView)) {
      surfaceView.addOnAttachStateChangeListener(DEPARTURE_CLEAR_LISTENER);
    }
  }

  private static boolean isDeparting(@NonNull SurfaceView surfaceView) {
    return DEPARTING_SURFACE_VIEWS.contains(surfaceView);
  }

  private void restoreAndUntrackSurfaceView(@NonNull SurfaceView surfaceView) {
    if (untrack(suppressedSurfaceViews, suppressedDetachListener, surfaceView)
        && surfaceView.getVisibility() == View.INVISIBLE) {
      applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
    }
  }

  private void clearForegroundMountedSurfaceViews() {
    if (foregroundMountedSurfaceViews == null || foregroundMountedSurfaceViews.isEmpty()) {
      return;
    }
    foregroundMountedSurfaceViews.forEach(
        view -> view.removeOnAttachStateChangeListener(foregroundMountedDetachListener));
    foregroundMountedSurfaceViews.clear();
  }

  private boolean isActivelyAttached() {
    return attachedToWindow && isAttachedToWindow();
  }

  private void syncHiddenPreDrawListener() {
    if (Build.VERSION.SDK_INT != API_LEVELS.API_26
        || !isActivelyAttached()
        || !isEffectivelyHidden()) {
      unregisterHiddenPreDrawListener();
      return;
    }
    final ViewTreeObserver observer = getViewTreeObserver();
    if (hiddenPreDrawListener != null || !observer.isAlive()) {
      return;
    }
    hiddenPreDrawObserver = observer;
    hiddenPreDrawListener =
        () -> {
          if (isEffectivelyHidden()) {
            suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ true);
          }
          return true;
        };
    observer.addOnPreDrawListener(hiddenPreDrawListener);
  }

  private void unregisterHiddenPreDrawListener() {
    if (hiddenPreDrawListener == null) {
      return;
    }
    final ViewTreeObserver.OnPreDrawListener listener = hiddenPreDrawListener;
    final ViewTreeObserver registered = hiddenPreDrawObserver;
    hiddenPreDrawListener = null;
    hiddenPreDrawObserver = null;
    final ViewTreeObserver current = getViewTreeObserver();
    if (current.isAlive()) {
      current.removeOnPreDrawListener(listener);
    }
    if (registered != null && registered != current && registered.isAlive()) {
      registered.removeOnPreDrawListener(listener);
    }
  }

  private boolean isEffectivelyHidden() {
    for (View current = this; ; ) {
      final ViewParent parent = current.getParent();
      // Exclude the window root (DecorView, parent is ViewRootImpl): stopping an Activity marks
      // DecorView INVISIBLE, which tears down surfaces via window visibility instead.
      if (current != this && parent != null && !(parent instanceof View)) {
        return false;
      }
      if (current.getVisibility() != View.VISIBLE) {
        return true;
      }
      if (!(parent instanceof View)) {
        return false;
      }
      current = (View) parent;
    }
  }

  private boolean isDescendant(@NonNull View view, @Nullable View excludedSubtree) {
    if (view == excludedSubtree) {
      return false;
    }
    for (ViewParent parent = view.getParent(); parent != null; parent = parent.getParent()) {
      if (parent == this) {
        return true;
      }
      if (parent == excludedSubtree) {
        return false;
      }
    }
    return false;
  }

  private static void track(
      @NonNull Set<SurfaceView> set,
      @NonNull View.OnAttachStateChangeListener listener,
      @NonNull SurfaceView view) {
    if (set.add(view)) {
      view.addOnAttachStateChangeListener(listener);
    }
  }

  private static boolean untrack(
      @NonNull Set<SurfaceView> set,
      @NonNull View.OnAttachStateChangeListener listener,
      @NonNull SurfaceView view) {
    if (!set.remove(view)) {
      return false;
    }
    view.removeOnAttachStateChangeListener(listener);
    return true;
  }

  @NonNull
  private static List<SurfaceView> snapshotSet(@NonNull Set<SurfaceView> set) {
    return set.isEmpty() ? Collections.emptyList() : new ArrayList<>(set);
  }
}

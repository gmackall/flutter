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
import android.graphics.Rect;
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
import androidx.annotation.RequiresApi;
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

  // Tracks descendant SurfaceViews whose visibility was suppressed to View.INVISIBLE by this view.
  // Always applying View.INVISIBLE (rather than View.GONE) prevents SurfaceView surface creation
  // identically while keeping plugin-owned View.GONE (e.g., Media3 PlayerView hiding its surface)
  // distinguishable from engine suppression. Plugin transitions through View.GONE or View.VISIBLE
  // while suppressed are pruned immediately via parent layout/invalidation/focus callbacks
  // whenever they propagate to this FlutterMutatorView; only a no-op setVisibility(View.INVISIBLE)
  // on an already-INVISIBLE SurfaceView (or a nested GONE toggle whose intermediate parent already
  // short-circuits both requestLayout() and invalidate()) cannot be observed without subclassing.
  // Weak keys avoid retaining views removed dynamically from nested ViewGroups.
  private final Set<SurfaceView> suppressedSurfaceViews =
      Collections.newSetFromMap(new WeakHashMap<>());

  // Tracks already-mounted SurfaceViews intentionally left VISIBLE on a foreground hide so late
  // requestTransparentRegion() calls (e.g., Android 13 SurfaceView#performDrawFinished() or a
  // sibling SurfaceView attaching in the same container) do not tear down their surfaces in the
  // foreground. Always kept strictly disjoint from suppressedSurfaceViews and cleared on show,
  // detach, or real suppression.
  private final Set<SurfaceView> foregroundMountedSurfaceViews =
      Collections.newSetFromMap(new WeakHashMap<>());

  // Tracks the latest desired engine visibility for SurfaceViews with an in-progress engine
  // setVisibility() call on the stack. Android's SurfaceView#setVisibility() invokes
  // super.setVisibility() (dispatching onVisibilityChanged) before updating mViewVisibility from
  // its original argument, so nested engine setVisibility() calls on the same SurfaceView update
  // this map and are drained iteratively by the outermost frame.
  private final Map<SurfaceView, Integer> inProgressVisibilityTargets = new WeakHashMap<>();

  private boolean wasEffectivelyHidden;

  private final View.OnAttachStateChangeListener suppressedDetachListener =
      new View.OnAttachStateChangeListener() {
        @Override
        public void onViewAttachedToWindow(@NonNull View view) {}

        @Override
        public void onViewDetachedFromWindow(@NonNull View view) {
          view.removeOnAttachStateChangeListener(this);
          if (view instanceof SurfaceView) {
            final SurfaceView surfaceView = (SurfaceView) view;
            if (suppressedSurfaceViews.remove(surfaceView)
                && surfaceView.getVisibility() == View.INVISIBLE) {
              // Safe on API 24+: View#dispatchDetachedFromWindow() runs
              // onWindowVisibilityChanged(GONE) and SurfaceView#onDetachedFromWindow() before
              // notifying OnAttachStateChangeListeners, so restoring VISIBLE here never allocates
              // a SurfaceControl. Immediate nested transfers (and startViewTransition ends)
              // restore VISIBLE right at detach, while whole-wrapper detach/reattach while hidden
              // re-suppresses top-down in FlutterMutatorView#onAttachedToWindow() before child
              // attach.
              applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
            }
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
            foregroundMountedSurfaceViews.remove(view);
          }
        }
      };

  @Nullable private ViewTreeObserver.OnPreDrawListener hiddenPreDrawListener;
  @Nullable private ViewTreeObserver hiddenPreDrawObserver;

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
      handleVisibilityChange(/* changedView= */ this, currentVisibility);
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
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null) {
      return;
    }
    // ViewGroup dispatches onWindowVisibilityChanged top-down before child SurfaceViews run their
    // own onWindowVisibilityChanged(VISIBLE) and before ViewRootImpl#notifySurfaceCreated().
    // Suppressing visible descendant SurfaceViews here prevents them from recreating (and on
    // Android <= 13, showing) a SurfaceControl while this FlutterMutatorView is hidden, without
    // tearing down surfaces on ordinary foreground hides.
    if (visibility == View.VISIBLE) {
      if (isEffectivelyHidden()) {
        clearForegroundMountedSurfaceViews();
        suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
      }
    } else {
      clearForegroundMountedSurfaceViews();
    }
  }

  @Override
  protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null) {
      return;
    }
    clearForegroundMountedSurfaceViews();
    final boolean currentlyHidden = isEffectivelyHidden();
    wasEffectivelyHidden = currentlyHidden;
    if (!currentlyHidden) {
      unregisterHiddenPreDrawListener();
      restoreSuppressedSurfaceViews();
    } else {
      // Suppress before ViewGroup#dispatchAttachedToWindow attaches child SurfaceViews.
      suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
      syncHiddenPreDrawListener();
    }
  }

  @Override
  protected void onDetachedFromWindow() {
    unregisterHiddenPreDrawListener();
    clearForegroundMountedSurfaceViews();
    // Attached children already detached bottom-up via suppressedDetachListener; release any
    // remaining unattached entries so a detached FlutterMutatorView never retains attach
    // listeners on SurfaceViews.
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
        if (!surfaceView.isAttachedToWindow()
            && removeSuppressedSurfaceView(surfaceView)
            && surfaceView.getVisibility() == View.INVISIBLE) {
          applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
        }
      }
    }
    wasEffectivelyHidden = getVisibility() != View.VISIBLE;
    super.onDetachedFromWindow();
  }

  @Override
  public void requestLayout() {
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      pruneOverwrittenSuppressedSurfaceViews();
    }
    super.requestLayout();
  }

  @Override
  public boolean isLayoutRequested() {
    // View#requestLayout() checks mParent.isLayoutRequested() before calling
    // mParent.requestLayout(). When this FlutterMutatorView is View.GONE, FrameLayout skips
    // laying it out so its PFLAG_FORCE_LAYOUT bit stays set; pruning here catches descendant
    // SurfaceView transitions to View.GONE or View.VISIBLE even while layout is already requested.
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      pruneOverwrittenSuppressedSurfaceViews();
    }
    return super.isLayoutRequested();
  }

  @Override
  @RequiresApi(API_LEVELS.API_26)
  public void onDescendantInvalidated(@NonNull View child, @NonNull View target) {
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      pruneOverwrittenSuppressedSurfaceViews();
    }
    super.onDescendantInvalidated(child, target);
  }

  @Override
  @SuppressWarnings("deprecation")
  public ViewParent invalidateChildInParent(int[] location, Rect dirty) {
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      pruneOverwrittenSuppressedSurfaceViews();
    }
    return super.invalidateChildInParent(location, dirty);
  }

  @Override
  public void focusableViewAvailable(View v) {
    if (suppressedSurfaceViews != null && !suppressedSurfaceViews.isEmpty()) {
      pruneOverwrittenSuppressedSurfaceViews();
    }
    super.focusableViewAvailable(v);
  }

  @Override
  public void requestTransparentRegion(@Nullable View child) {
    super.requestTransparentRegion(child);
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null || child == null) {
      return;
    }
    // SurfaceView#onAttachedToWindow calls mParent.requestTransparentRegion(this) before
    // View#dispatchAttachedToWindow invokes onWindowVisibilityChanged(VISIBLE). Intercepting it
    // here suppresses both direct and nested dynamically added SurfaceViews while hidden before
    // any SurfaceControl is created, while skipping already-mounted foreground SurfaceViews (e.g.,
    // late performDrawFinished() calls or siblings sharing a container).
    if (isEffectivelyHidden()) {
      suppressSurfaceViewsInSubtree(child, /* skipForegroundMounted= */ true);
    }
  }

  @Override
  public void onViewAdded(@Nullable View child) {
    super.onViewAdded(child);
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null || child == null) {
      return;
    }
    // Defer suppressing never-attached children until onAttachedToWindow() so detached views avoid
    // premature visibility mutations or strong attach-listener references if moved before attach.
    // While attached, this provides the direct-child API 26 fallback where
    // SurfaceView#onAttachedToWindow omits requestTransparentRegion; for nested dynamic additions
    // on API 26 (including reused previously laid-out SurfaceViews), syncHiddenPreDrawListener()
    // suppresses before SurfaceView's own OnPreDrawListener runs.
    if (isAttachedToWindow() && isEffectivelyHidden()) {
      suppressSurfaceViewsInSubtree(child, /* skipForegroundMounted= */ true);
    }
  }

  @Override
  public void onViewRemoved(@Nullable View child) {
    super.onViewRemoved(child);
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null || child == null) {
      return;
    }
    if (!foregroundMountedSurfaceViews.isEmpty()) {
      for (SurfaceView surfaceView : snapshotSet(foregroundMountedSurfaceViews)) {
        if (!surfaceView.isAttachedToWindow()
            && (isInSubtree(child, surfaceView) || !isDescendant(surfaceView))) {
          removeForegroundMountedSurfaceView(surfaceView);
        }
      }
    }
    if (suppressedSurfaceViews.isEmpty()) {
      return;
    }
    // Only untrack/restore once detached. If startViewTransition(child) deferred detachment
    // (leaving child attached as a disappearing view until endViewTransition(child)), keep
    // tracking and suppressedDetachListener active so the eventual detach restores VISIBLE.
    // Checking isInSubtree(child, surfaceView) in addition to !isDescendant(surfaceView) covers
    // ViewGroup#removeAllViewsInLayout() and removeViewsInternal(), which dispatch
    // onViewRemoved(child) before clearing child.mParent.
    for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
      if (!suppressedSurfaceViews.contains(surfaceView) || surfaceView.isAttachedToWindow()) {
        continue;
      }
      if (!isInSubtree(child, surfaceView) && isDescendant(surfaceView)) {
        continue;
      }
      removeSuppressedSurfaceView(surfaceView);
      if (surfaceView.getVisibility() == View.INVISIBLE) {
        applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
      }
    }
  }

  /**
   * Keeps descendant {@link SurfaceView} visibility synchronized when this {@code
   * FlutterMutatorView} is hidden across window resume, reattachment, or dynamic child attachment.
   *
   * <p>{@link SurfaceView} tracks only its own {@code setVisibility} state ({@code
   * mViewVisibility}), ignoring ancestor {@code View.GONE}/{@code View.INVISIBLE} changes (see also
   * {@code FlutterView#setVisibility} for {@code FlutterSurfaceView}, flutter#105203). On normal
   * foreground hides, RenderThread's {@code positionLost} hides the surface without destroying it,
   * so we intentionally avoid tearing down already-mounted surfaces in the foreground. However, on
   * window resume (or when a {@code SurfaceView} attaches while hidden), a still-{@code VISIBLE}
   * {@code SurfaceView} creates/recreates its {@code SurfaceControl} and, on Android 13 and below,
   * immediately shows it on top of Flutter UI.
   *
   * <p>See https://github.com/flutter/flutter/issues/177167.
   */
  private void handleVisibilityChange(@NonNull View changedView, int visibility) {
    // Fields may be null if called during the super constructor.
    if (suppressedSurfaceViews == null) {
      return;
    }
    final boolean previouslyHidden = wasEffectivelyHidden;
    final boolean currentlyHidden = isEffectivelyHidden();
    wasEffectivelyHidden = currentlyHidden;
    if (!currentlyHidden) {
      unregisterHiddenPreDrawListener();
      clearForegroundMountedSurfaceViews();
      restoreSuppressedSurfaceViews();
    } else if (changedView != this
        && (visibility == View.VISIBLE || getVisibility() != View.VISIBLE)) {
      // Suppress descendant SurfaceViews if an ancestor becomes visible while this mutator remains
      // hidden (e.g., FlutterActivityAndFragmentDelegate#onStart or an add-to-app container), or if
      // an ancestor hides while this mutator is already hidden (e.g., onStop hiding FlutterView
      // before API 26-29 SurfaceView#windowStopped(false) runs synchronously in performRestart).
      clearForegroundMountedSurfaceViews();
      suppressSurfaceViewsInSubtree(this, /* skipForegroundMounted= */ false);
      syncHiddenPreDrawListener();
    } else {
      pruneOverwrittenSuppressedSurfaceViews();
      if (isAttachedToWindow() && !previouslyHidden) {
        recordForegroundMountedSurfaceViews(this);
      }
      syncHiddenPreDrawListener();
    }
  }

  private void restoreSuppressedSurfaceViews() {
    if (suppressedSurfaceViews.isEmpty()) {
      return;
    }
    final List<SurfaceView> views = snapshotSet(suppressedSurfaceViews);
    for (SurfaceView surfaceView : views) {
      if (isEffectivelyHidden()) {
        return;
      }
      if (!removeSuppressedSurfaceView(surfaceView)) {
        continue;
      }
      if (isDescendant(surfaceView) || !surfaceView.isAttachedToWindow()) {
        if (surfaceView.getVisibility() == View.INVISIBLE) {
          applyEngineSurfaceViewVisibility(surfaceView, View.VISIBLE);
        }
      }
    }
  }

  private void pruneOverwrittenSuppressedSurfaceViews() {
    if (suppressedSurfaceViews.isEmpty()) {
      return;
    }
    boolean needsPrune = false;
    for (SurfaceView surfaceView : suppressedSurfaceViews) {
      if (surfaceView != null
          && !inProgressVisibilityTargets.containsKey(surfaceView)
          && (surfaceView.getVisibility() != View.INVISIBLE
              || (!isDescendant(surfaceView) && surfaceView.isAttachedToWindow()))) {
        needsPrune = true;
        break;
      }
    }
    if (!needsPrune) {
      return;
    }
    for (SurfaceView surfaceView : snapshotSet(suppressedSurfaceViews)) {
      if (!inProgressVisibilityTargets.containsKey(surfaceView)
          && (surfaceView.getVisibility() != View.INVISIBLE
              || (!isDescendant(surfaceView) && surfaceView.isAttachedToWindow()))) {
        // The plugin overwrote our View.INVISIBLE sentinel (to GONE or VISIBLE) or reparented the
        // SurfaceView into another attached window; stop tracking without mutating it.
        removeSuppressedSurfaceView(surfaceView);
      }
    }
  }

  private void suppressSurfaceViewsInSubtree(@NonNull View root, boolean skipForegroundMounted) {
    if (!isAttachedToWindow()) {
      return;
    }
    final List<SurfaceView> toUpdate =
        collectSurfaceViewsToSuppress(root, skipForegroundMounted, null);
    if (toUpdate == null) {
      return;
    }
    for (SurfaceView surfaceView : toUpdate) {
      if (!isAttachedToWindow() || !isEffectivelyHidden()) {
        return;
      }
      if (!isDescendant(surfaceView)) {
        continue;
      }
      if (shouldSuppressSurfaceView(surfaceView, skipForegroundMounted)) {
        addSuppressedSurfaceView(surfaceView);
        applyEngineSurfaceViewVisibility(surfaceView, View.INVISIBLE);
      }
    }
  }

  private void applyEngineSurfaceViewVisibility(
      @NonNull SurfaceView surfaceView, int targetVisibility) {
    if (inProgressVisibilityTargets.containsKey(surfaceView)) {
      inProgressVisibilityTargets.put(surfaceView, targetVisibility);
      return;
    }
    inProgressVisibilityTargets.put(surfaceView, targetVisibility);
    try {
      int desiredVisibility = targetVisibility;
      boolean reconciledPluginHide = false;
      while (true) {
        surfaceView.setVisibility(desiredVisibility);
        final Integer nextTarget = inProgressVisibilityTargets.get(surfaceView);
        if (nextTarget == null || nextTarget == desiredVisibility) {
          final int actualVisibility = surfaceView.getVisibility();
          if (!reconciledPluginHide
              && desiredVisibility == View.VISIBLE
              && actualVisibility != View.VISIBLE) {
            // A plugin callback synchronously hid the SurfaceView (to GONE or INVISIBLE) during
            // super.setVisibility(VISIBLE), after which Android's SurfaceView#setVisibility()
            // overwrote mViewVisibility = true from its original VISIBLE argument. Re-invoke
            // setVisibility(actualVisibility) once so mViewVisibility matches actualVisibility
            // (View#setFlags sees no flag change and does not re-dispatch onVisibilityChanged).
            reconciledPluginHide = true;
            removeSuppressedSurfaceView(surfaceView);
            inProgressVisibilityTargets.put(surfaceView, actualVisibility);
            desiredVisibility = actualVisibility;
            continue;
          }
          break;
        }
        if (surfaceView.getVisibility() == View.GONE) {
          // The plugin explicitly hid the SurfaceView to GONE while re-entrant engine visibility
          // updates were pending; preserve plugin-owned View.GONE.
          if (nextTarget == View.INVISIBLE) {
            removeSuppressedSurfaceView(surfaceView);
          }
          break;
        }
        if (nextTarget == View.INVISIBLE
            && (!suppressedSurfaceViews.contains(surfaceView)
                || !isDescendant(surfaceView)
                || !isEffectivelyHidden())) {
          // The SurfaceView was detached, untracked, or revealed again before this pending
          // suppression ran; do not strand it INVISIBLE.
          removeSuppressedSurfaceView(surfaceView);
          break;
        }
        desiredVisibility = nextTarget;
      }
    } finally {
      inProgressVisibilityTargets.remove(surfaceView);
    }
  }

  private void addSuppressedSurfaceView(@NonNull SurfaceView surfaceView) {
    removeForegroundMountedSurfaceView(surfaceView);
    if (suppressedSurfaceViews.add(surfaceView)) {
      surfaceView.addOnAttachStateChangeListener(suppressedDetachListener);
    }
  }

  private boolean removeSuppressedSurfaceView(@NonNull SurfaceView surfaceView) {
    final boolean removed = suppressedSurfaceViews.remove(surfaceView);
    if (removed) {
      surfaceView.removeOnAttachStateChangeListener(suppressedDetachListener);
    }
    return removed;
  }

  private void removeForegroundMountedSurfaceView(@NonNull SurfaceView surfaceView) {
    if (foregroundMountedSurfaceViews.remove(surfaceView)) {
      surfaceView.removeOnAttachStateChangeListener(foregroundMountedDetachListener);
    }
  }

  @Nullable
  private List<SurfaceView> collectSurfaceViewsToSuppress(
      @NonNull View root, boolean skipForegroundMounted, @Nullable List<SurfaceView> out) {
    if (root instanceof SurfaceView) {
      final SurfaceView surfaceView = (SurfaceView) root;
      if (shouldSuppressSurfaceView(surfaceView, skipForegroundMounted)) {
        if (out == null) {
          out = new ArrayList<>();
        }
        out.add(surfaceView);
      }
      return out;
    }
    if (root instanceof ViewGroup) {
      final ViewGroup viewGroup = (ViewGroup) root;
      for (int i = 0; i < viewGroup.getChildCount(); i++) {
        final View child = viewGroup.getChildAt(i);
        if (child != null) {
          out = collectSurfaceViewsToSuppress(child, skipForegroundMounted, out);
        }
      }
    }
    return out;
  }

  private boolean shouldSuppressSurfaceView(
      @NonNull SurfaceView surfaceView, boolean skipForegroundMounted) {
    if (skipForegroundMounted && foregroundMountedSurfaceViews.contains(surfaceView)) {
      return false;
    }
    final int currentVisibility = surfaceView.getVisibility();
    if (currentVisibility == View.VISIBLE) {
      return true;
    }
    if (currentVisibility != View.INVISIBLE) {
      // The plugin overwrote our suppressed visibility with View.GONE; stop tracking so a later
      // plugin change to View.INVISIBLE does not get clobbered on show.
      removeSuppressedSurfaceView(surfaceView);
    }
    return false;
  }

  private void recordForegroundMountedSurfaceViews(@NonNull View root) {
    if (root instanceof SurfaceView) {
      final SurfaceView surfaceView = (SurfaceView) root;
      if (surfaceView.isAttachedToWindow()
          && surfaceView.getVisibility() == View.VISIBLE
          && !suppressedSurfaceViews.contains(surfaceView)
          && foregroundMountedSurfaceViews.add(surfaceView)) {
        surfaceView.addOnAttachStateChangeListener(foregroundMountedDetachListener);
      }
      return;
    }
    if (root instanceof ViewGroup) {
      final ViewGroup viewGroup = (ViewGroup) root;
      for (int i = 0; i < viewGroup.getChildCount(); i++) {
        final View child = viewGroup.getChildAt(i);
        if (child != null) {
          recordForegroundMountedSurfaceViews(child);
        }
      }
    }
  }

  private void clearForegroundMountedSurfaceViews() {
    if (foregroundMountedSurfaceViews == null || foregroundMountedSurfaceViews.isEmpty()) {
      return;
    }
    for (SurfaceView surfaceView : snapshotSet(foregroundMountedSurfaceViews)) {
      surfaceView.removeOnAttachStateChangeListener(foregroundMountedDetachListener);
    }
    foregroundMountedSurfaceViews.clear();
  }

  private void syncHiddenPreDrawListener() {
    if (Build.VERSION.SDK_INT != API_LEVELS.API_26
        || !isAttachedToWindow()
        || !isEffectivelyHidden()) {
      unregisterHiddenPreDrawListener();
      return;
    }
    if (hiddenPreDrawListener != null) {
      return;
    }
    final ViewTreeObserver observer = getViewTreeObserver();
    if (!observer.isAlive()) {
      return;
    }
    hiddenPreDrawObserver = observer;
    hiddenPreDrawListener =
        () -> {
          if (isEffectivelyHidden()) {
            suppressSurfaceViewsInSubtree(
                FlutterMutatorView.this, /* skipForegroundMounted= */ true);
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
    final ViewTreeObserver registeredObserver = hiddenPreDrawObserver;
    hiddenPreDrawListener = null;
    hiddenPreDrawObserver = null;
    final ViewTreeObserver currentObserver = getViewTreeObserver();
    if (currentObserver.isAlive()) {
      currentObserver.removeOnPreDrawListener(listener);
    }
    if (registeredObserver != null
        && registeredObserver != currentObserver
        && registeredObserver.isAlive()) {
      registeredObserver.removeOnPreDrawListener(listener);
    }
  }

  @NonNull
  private static List<SurfaceView> snapshotSet(@NonNull Set<SurfaceView> set) {
    final List<SurfaceView> views = new ArrayList<>(set.size());
    for (SurfaceView surfaceView : set) {
      if (surfaceView != null) {
        views.add(surfaceView);
      }
    }
    return views;
  }

  private boolean isEffectivelyHidden() {
    View current = this;
    while (true) {
      final ViewParent parent = current.getParent();
      // Exclude the window root (DecorView, whose parent is ViewRootImpl rather than a View):
      // ActivityThread#handleStopActivity sets DecorView INVISIBLE on stop, which already tears
      // down surfaces via window visibility and should not cause visible platform views to be
      // marked suppressed.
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

  private boolean isDescendant(@NonNull View view) {
    ViewParent parent = view.getParent();
    while (parent != null) {
      if (parent == this) {
        return true;
      }
      parent = parent.getParent();
    }
    return false;
  }

  private static boolean isInSubtree(@NonNull View root, @NonNull View target) {
    View current = target;
    while (true) {
      if (current == root) {
        return true;
      }
      final ViewParent parent = current.getParent();
      if (!(parent instanceof View)) {
        return false;
      }
      current = (View) parent;
    }
  }
}

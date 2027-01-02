// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static io.flutter.Build.API_LEVELS;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Matrix;
import android.graphics.Rect;
import android.os.Build;
import android.view.ActionMode;
import android.view.Display;
import android.view.Menu;
import android.view.MenuItem;
import android.view.MotionEvent;
import android.view.SurfaceControl;
import android.view.SurfaceControlViewHost;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.accessibility.AccessibilityEvent;
import android.widget.FrameLayout;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import io.flutter.Log;
import io.flutter.embedding.android.AndroidTouchProcessor;
import io.flutter.embedding.android.FlutterSurfaceView;
import io.flutter.embedding.android.FlutterView;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.util.ViewUtils;

/**
 * EXPERIMENTAL ("Pattern U" prototype).
 *
 * <p>Hosts one platform view in its own window-less view root ({@link SurfaceControlViewHost})
 * whose surface is parented <em>underneath</em> the Flutter surface. Flutter punches a hole in its
 * own frame where the platform view shows through, and the raster thread positions this surface in
 * the same SurfaceFlinger transaction that presents that frame (see {@code
 * PlatformViewUnderlays} in the engine), so no per-frame work happens here.
 *
 * <p>Because the platform view has a real view root of its own: {@code SurfaceView} children (maps,
 * video) are parented to it and move with it; its redraws never wake the Activity's view root; and
 * the system gives it window focus (and a real input connection) when it is touched.
 */
@RequiresApi(API_LEVELS.API_34)
final class PlatformViewUnderlayHost {
  private static final String TAG = "PlatformViewUnderlayHost";

  interface Delegate {
    /** The platform view (or one of its descendants) gained or lost view focus. */
    void onFocusChanged(int viewId, boolean hasFocus);

    /** Forwards an accessibility event from the platform view to the accessibility bridge. */
    boolean requestSendAccessibilityEvent(
        @NonNull View embeddedView, @NonNull View eventOrigin, @NonNull AccessibilityEvent event);
  }

  private final int viewId;
  @NonNull private final View embeddedView;
  @NonNull private final AndroidTouchProcessor touchProcessor;
  @NonNull private final FlutterJNI flutterJNI;
  @NonNull private final Delegate delegate;
  private final PlatformViewGestureTracker gestureTracker = new PlatformViewGestureTracker();

  @Nullable private SurfaceControlViewHost viewHost;
  @Nullable private SurfaceControl surfaceControl;
  @Nullable private Root root;
  @Nullable private FlutterView flutterView;
  @Nullable private FlutterSurfaceView parentSurfaceView;
  @Nullable private View actionModeAnchor;
  private boolean registered = false;
  private boolean released = false;
  private boolean visible = false;

  // The platform view's position in FlutterView coordinates and its window size, in pixels.
  private int left;
  private int top;
  private int viewWidth;
  private int viewHeight;

  private final SurfaceHolder.Callback parentSurfaceCallback =
      new SurfaceHolder.Callback() {
        @Override
        public void surfaceCreated(@NonNull SurfaceHolder holder) {
          reparentUnderFlutterSurface();
        }

        @Override
        public void surfaceChanged(@NonNull SurfaceHolder holder, int f, int w, int h) {}

        @Override
        public void surfaceDestroyed(@NonNull SurfaceHolder holder) {}
      };

  PlatformViewUnderlayHost(
      int viewId,
      @NonNull View embeddedView,
      @NonNull AndroidTouchProcessor touchProcessor,
      @NonNull FlutterJNI flutterJNI,
      @NonNull Delegate delegate) {
    this.viewId = viewId;
    this.embeddedView = embeddedView;
    this.touchProcessor = touchProcessor;
    this.flutterJNI = flutterJNI;
    this.delegate = delegate;
  }

  /**
   * Called (on changes only) with the platform view's geometry in the latest frame.
   *
   * @param x left edge in FlutterView coordinates.
   * @param y top edge in FlutterView coordinates.
   * @param viewWidth the platform view's own (untransformed) width.
   * @param viewHeight the platform view's own (untransformed) height.
   */
  void display(@NonNull FlutterView flutterView, int x, int y, int viewWidth, int viewHeight) {
    left = x;
    top = y;
    visible = true;
    if (viewHost == null) {
      create(flutterView, viewWidth, viewHeight);
    } else if (viewWidth != this.viewWidth || viewHeight != this.viewHeight) {
      this.viewWidth = viewWidth;
      this.viewHeight = viewHeight;
      viewHost.relayout(viewWidth, viewHeight);
    }
    positionActionModeAnchor();
  }

  void hide() {
    visible = false;
  }

  /** The platform view's rectangle in FlutterView coordinates, or null while it is not shown. */
  @Nullable
  Rect getVisibleRect() {
    if (!visible || !registered) {
      return null;
    }
    return new Rect(left, top, left + viewWidth, top + viewHeight);
  }

  void onFlutterWonGesture(long gestureId) {
    gestureTracker.onFlutterWonGesture(gestureId);
  }

  /** Re-homes the platform view's surface when the FlutterView is replaced (e.g. rotation). */
  void attachToFlutterView(@NonNull FlutterView newFlutterView) {
    if (viewHost == null) {
      return;
    }
    detachFromFlutterView();
    flutterView = newFlutterView;
    parentSurfaceView = newFlutterView.getFlutterSurfaceView();
    if (parentSurfaceView != null) {
      parentSurfaceView.getHolder().addCallback(parentSurfaceCallback);
    }
    reparentUnderFlutterSurface();
  }

  void detachFromFlutterView() {
    if (parentSurfaceView != null) {
      parentSurfaceView.getHolder().removeCallback(parentSurfaceCallback);
      parentSurfaceView = null;
    }
    if (actionModeAnchor != null && flutterView != null) {
      flutterView.removeView(actionModeAnchor);
      actionModeAnchor = null;
    }
    flutterView = null;
  }

  void release() {
    if (released) {
      return;
    }
    released = true;
    if (registered) {
      flutterJNI.unregisterPlatformViewUnderlay(viewId);
      registered = false;
    }
    detachFromFlutterView();
    if (root != null) {
      root.removeAllViews();
    }
    if (viewHost != null) {
      viewHost.release();
      viewHost = null;
    }
    surfaceControl = null;
  }

  @SuppressWarnings("deprecation")
  private void create(@NonNull FlutterView flutterView, int viewWidth, int viewHeight) {
    final Display display = flutterView.getDisplay();
    final FlutterSurfaceView surfaceView = flutterView.getFlutterSurfaceView();
    if (display == null || surfaceView == null || viewWidth <= 0 || viewHeight <= 0) {
      // Not attached to a window (or not rendering to a SurfaceView) yet. The engine re-sends the
      // geometry when it changes.
      return;
    }
    this.viewWidth = viewWidth;
    this.viewHeight = viewHeight;

    // Use the Activity's context so that dialogs and popups opened by the platform view work.
    final Context context = flutterView.getContext();
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_35) {
      viewHost =
          new SurfaceControlViewHost(
              context, display, flutterView.getRootSurfaceControl().getInputTransferToken());
    } else {
      viewHost = new SurfaceControlViewHost(context, display, surfaceView.getHostToken());
    }
    root = new Root(context);
    root.addView(
        embeddedView,
        new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    viewHost.setView(root, viewWidth, viewHeight);
    surfaceControl = viewHost.getSurfacePackage().getSurfaceControl();

    attachToFlutterView(flutterView);

    // Only tell the raster thread about the surface once it has content. Until then Flutter does
    // not punch a hole for this platform view, so nothing unrendered can show through.
    root.getViewTreeObserver()
        .registerFrameCommitCallback(
            () -> {
              if (released || surfaceControl == null) {
                return;
              }
              flutterJNI.registerPlatformViewUnderlay(viewId, surfaceControl);
              registered = true;
              flutterJNI.scheduleFrame();
              Log.i(TAG, "Platform view " + viewId + " is now an underlay");
            });
  }

  private void reparentUnderFlutterSurface() {
    if (surfaceControl == null || parentSurfaceView == null) {
      return;
    }
    final SurfaceControl parent = parentSurfaceView.getSurfaceControl();
    if (parent == null || !parent.isValid() || !surfaceControl.isValid()) {
      return;
    }
    // Negative layer: below the Flutter surface's buffer. Visibility and position are owned by the
    // raster thread from here on.
    try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
      tx.reparent(surfaceControl, parent).setLayer(surfaceControl, -1);
      if (!registered) {
        tx.setVisibility(surfaceControl, false);
      }
      tx.apply();
    }
  }

  private void positionActionModeAnchor() {
    if (actionModeAnchor == null) {
      return;
    }
    final ViewGroup.LayoutParams params = actionModeAnchor.getLayoutParams();
    if (params.width != viewWidth || params.height != viewHeight) {
      params.width = viewWidth;
      params.height = viewHeight;
      actionModeAnchor.setLayoutParams(params);
    }
    actionModeAnchor.setX(left);
    actionModeAnchor.setY(top);
  }

  /**
   * The root view of the platform view's own window. Plays the role {@code FlutterMutatorView} has
   * in hybrid composition: touches are intercepted and offered to Flutter's gesture arena, which
   * re-dispatches them to the platform view if it wins.
   */
  private final class Root extends FrameLayout {
    private final ViewTreeObserver.OnGlobalFocusChangeListener focusListener =
        (oldFocus, newFocus) -> delegate.onFocusChanged(viewId, ViewUtils.childHasFocus(this));

    Root(@NonNull Context context) {
      super(context);
    }

    @Override
    protected void onAttachedToWindow() {
      super.onAttachedToWindow();
      getViewTreeObserver().addOnGlobalFocusChangeListener(focusListener);
    }

    @Override
    protected void onDetachedFromWindow() {
      getViewTreeObserver().removeOnGlobalFocusChangeListener(focusListener);
      super.onDetachedFromWindow();
    }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent event) {
      return true;
    }

    @Override
    @SuppressLint("ClickableViewAccessibility")
    public boolean onTouchEvent(MotionEvent event) {
      gestureTracker.onTouchEvent(event, this::requestUnbufferedDispatch);
      // Events arrive in this window's coordinates; Flutter wants FlutterView coordinates.
      final Matrix toFlutterView = new Matrix();
      toFlutterView.postTranslate(left, top);
      return touchProcessor.onTouchEvent(event, toFlutterView);
    }

    @Override
    public boolean requestSendAccessibilityEvent(View child, AccessibilityEvent event) {
      if (embeddedView.getImportantForAccessibility()
          == View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS) {
        return false;
      }
      return delegate.requestSendAccessibilityEvent(embeddedView, child, event);
    }

    // This window has no DecorView, so action modes (the text selection toolbar and, with it, the
    // selection handles) would otherwise be dropped at the view root. Start them on the Activity's
    // window instead, anchored to a placeholder that tracks the platform view's rectangle.
    @Override
    public ActionMode startActionModeForChild(
        View originalView, ActionMode.Callback callback, int type) {
      final FlutterView host = flutterView;
      if (host == null) {
        return super.startActionModeForChild(originalView, callback, type);
      }
      if (actionModeAnchor == null) {
        actionModeAnchor = new View(host.getContext());
        actionModeAnchor.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        host.addView(actionModeAnchor, new FrameLayout.LayoutParams(viewWidth, viewHeight));
      }
      positionActionModeAnchor();
      final ActionMode.Callback2 anchored =
          new ActionMode.Callback2() {
            @Override
            public boolean onCreateActionMode(ActionMode mode, Menu menu) {
              return callback.onCreateActionMode(mode, menu);
            }

            @Override
            public boolean onPrepareActionMode(ActionMode mode, Menu menu) {
              return callback.onPrepareActionMode(mode, menu);
            }

            @Override
            public boolean onActionItemClicked(ActionMode mode, MenuItem item) {
              return callback.onActionItemClicked(mode, item);
            }

            @Override
            public void onDestroyActionMode(ActionMode mode) {
              callback.onDestroyActionMode(mode);
            }

            @Override
            public void onGetContentRect(ActionMode mode, View view, Rect outRect) {
              if (callback instanceof ActionMode.Callback2) {
                ((ActionMode.Callback2) callback).onGetContentRect(mode, originalView, outRect);
              } else {
                outRect.set(0, 0, originalView.getWidth(), originalView.getHeight());
              }
              // The anchor coincides with this window, so window coordinates are anchor
              // coordinates.
              final int[] location = new int[2];
              originalView.getLocationInWindow(location);
              outRect.offset(location[0], location[1]);
            }
          };
      return host.startActionModeForChild(actionModeAnchor, anchored, type);
    }
  }
}

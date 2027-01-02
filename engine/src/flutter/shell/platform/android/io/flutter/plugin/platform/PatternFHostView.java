// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import android.annotation.SuppressLint;
import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.HardwareRenderer;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.RecordingCanvas;
import android.graphics.RenderNode;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.view.AttachedSurfaceControl;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.WebView;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import io.flutter.Log;
import io.flutter.embedding.android.AndroidTouchProcessor;
import io.flutter.embedding.android.FlutterSurfaceView;
import io.flutter.embedding.engine.mutatorsstack.FlutterMutatorView;
import java.util.HashMap;
import java.util.Map;

/**
 * Pattern F (Dual-Sink AHardwareBuffer) platform view host.
 *
 * <p>Keeps the real Android {@link View} attached to the Activity's {@code ViewRootImpl} (for full
 * native IME, TalkBack, WindowInsets, ActionMode, Compose, and PopupWindow fidelity), absorbs
 * descendant invalidations so PV redraws never wake the host {@code ViewRootImpl}, and renders into
 * an NDK {@code AImageReader} via {@link HardwareRenderer} with real Material theme light source
 * configuration. Descendant {@link SurfaceView}s are reparented into the per-PV container {@link
 * SurfaceControl} at z = -1.
 */
@RequiresApi(34)
public class PatternFHostView extends FlutterMutatorView {
  private static final String TAG = "PatternFHostView";
  private static final int MAX_IMAGES = 4;

  private static native boolean nativeIsEnabled();

  private static native int nativeGetModeCode();

  @Nullable
  private static native Surface nativeCreateOrResizeReader(
      long viewId, int width, int height, int maxImages);

  private static native void nativeRegisterSurfaceControls(
      long viewId,
      @Nullable SurfaceControl containerSc,
      @Nullable SurfaceControl uiSc,
      boolean hasSurfaceView,
      boolean isOpaque);

  private static native void nativeUpdateViewFlags(
      long viewId, boolean hasSurfaceView, boolean isOpaque);

  private static native void nativeUnregisterView(long viewId);

  private static native boolean nativeIsPointInVisualBounds(long viewId, float x, float y);

  public static boolean isPatternFEnabled() {
    if (Build.VERSION.SDK_INT < 34) {
      return false;
    }
    try {
      return nativeIsEnabled();
    } catch (UnsatisfiedLinkError e) {
      return false;
    }
  }

  private final int viewId;
  @Nullable private final FlutterSurfaceView flutterSurfaceView;
  private final Handler mainHandler = new Handler(Looper.getMainLooper());

  @Nullable private SurfaceControl containerSc;
  @Nullable private SurfaceControl uiSc;
  @Nullable private Surface readerSurface;
  @Nullable private HardwareRenderer hwRenderer;
  @Nullable private RenderNode rootNode;

  private int bufferWidth = 0;
  private int bufferHeight = 0;
  private boolean hasSurfaceView = false;
  private boolean isPureSurfaceView = false;
  private boolean inOffscreenDraw = false;
  private boolean disposed = false;
  private boolean renderPosted = false;
  private boolean nextVsyncPosted = false;
  private boolean surfaceControlsRegistered = false;
  private int settledLeft = 0;
  private int settledTop = 0;
  @Nullable private SurfaceHolder.Callback pendingFlutterSurfaceCallback;

  private final Map<SurfaceView, SurfaceHolder.Callback> trackedSurfaceViews = new HashMap<>();

  private final Runnable renderRunnable =
      () -> {
        renderPosted = false;
        renderOffscreenNow(System.nanoTime());
      };

  private final Choreographer.FrameCallback nextVsyncCallback =
      frameTimeNanos -> {
        nextVsyncPosted = false;
        renderOffscreenNow(frameTimeNanos);
      };

  public PatternFHostView(
      @NonNull Context context,
      float density,
      @Nullable AndroidTouchProcessor touchProcessor,
      int viewId,
      @Nullable FlutterSurfaceView flutterSurfaceView) {
    super(context, density, touchProcessor);
    this.viewId = viewId;
    this.flutterSurfaceView = flutterSurfaceView;
    setWillNotDraw(true);
  }

  public void ensureSizeAndAttach(int width, int height) {
    if (disposed) {
      return;
    }
    final int safeW = Math.max(1, width);
    final int safeH = Math.max(1, height);
    scanSurfaceViews();
    ViewGroup.LayoutParams lp = getLayoutParams();
    if (!(lp instanceof LayoutParams) || lp.width != safeW || lp.height != safeH) {
      LayoutParams flp = new LayoutParams(safeW, safeH, Gravity.LEFT | Gravity.TOP);
      flp.leftMargin = settledLeft;
      flp.topMargin = settledTop;
      setLayoutParams(flp);
    }
    View child = getChildCount() > 0 ? getChildAt(0) : null;
    if (child != null) {
      ViewGroup.LayoutParams clp = child.getLayoutParams();
      if (!(clp instanceof LayoutParams) || clp.width != safeW || clp.height != safeH) {
        child.setLayoutParams(new LayoutParams(safeW, safeH, Gravity.LEFT | Gravity.TOP));
      }
    }
    if (!surfaceControlsRegistered) {
      ensureSurfaceControls();
    }
    if (!isPureSurfaceView
        && (bufferWidth != safeW || bufferHeight != safeH || hwRenderer == null)) {
      createOrResizeRenderer(safeW, safeH);
      if (isLaidOut()) {
        scheduleRenderSameVsync();
      }
    }
  }

  public void syncSettledPosition(int targetLeft, int targetTop) {
    if (disposed) {
      return;
    }
    settledLeft = targetLeft;
    settledTop = targetTop;
    if (!isLaidOut()) {
      return;
    }
    int dx = targetLeft - getLeft();
    int dy = targetTop - getTop();
    if (dx != 0) {
      offsetLeftAndRight(dx);
    }
    if (dy != 0) {
      offsetTopAndBottom(dy);
    }
  }

  @Override
  protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    if (!disposed) {
      ensureSurfaceControls();
      if (isLaidOut() && bufferWidth > 0 && bufferHeight > 0 && !isPureSurfaceView) {
        scheduleRenderSameVsync();
      }
    }
  }

  @Override
  protected void onLayout(boolean changed, int left, int top, int right, int bottom) {
    super.onLayout(changed, left, top, right, bottom);
    if (disposed) {
      return;
    }
    final int w = right - left;
    final int h = bottom - top;
    if (w <= 0 || h <= 0) {
      return;
    }
    scanSurfaceViews();
    ensureSurfaceControls();
    if (!isPureSurfaceView) {
      if (bufferWidth != w || bufferHeight != h || hwRenderer == null) {
        createOrResizeRenderer(w, h);
      }
      renderOffscreenNow(System.nanoTime());
    }
    if (hasSurfaceView) {
      reparentTrackedSurfaceViews();
    }
  }

  @Override
  @SuppressLint("MissingSuperCall")
  public void draw(@NonNull Canvas canvas) {
    // Intentionally suppressed: child pixels are rendered offscreen into the NDK AImageReader via
    // HardwareRenderer rather than into the host ViewRootImpl.
  }

  @Override
  public void dispatchDraw(@NonNull Canvas canvas) {
    // Intentionally suppressed.
  }

  @Override
  public void onDescendantInvalidated(@NonNull View child, @NonNull View target) {
    if (!disposed && isLaidOut() && !isLayoutRequested()) {
      if (!isPureSurfaceView) {
        if (inOffscreenDraw) {
          scheduleRenderNextVsync();
        } else {
          scheduleRenderSameVsync();
        }
      }
      return;
    }
    super.onDescendantInvalidated(child, target);
  }

  @Override
  @SuppressLint("ClickableViewAccessibility")
  public boolean dispatchTouchEvent(@NonNull MotionEvent ev) {
    if (ev.getActionMasked() == MotionEvent.ACTION_DOWN && isPatternFEnabled()) {
      float fvX = ev.getX() + getLeft();
      float fvY = ev.getY() + getTop();
      if (!nativeIsPointInVisualBounds(viewId, fvX, fvY)) {
        return false;
      }
    }
    return super.dispatchTouchEvent(ev);
  }

  public void release() {
    if (disposed) {
      return;
    }
    disposed = true;
    if (pendingFlutterSurfaceCallback != null && flutterSurfaceView != null) {
      flutterSurfaceView.getHolder().removeCallback(pendingFlutterSurfaceCallback);
      pendingFlutterSurfaceCallback = null;
    }
    mainHandler.removeCallbacks(renderRunnable);
    Choreographer.getInstance().removeFrameCallback(nextVsyncCallback);
    for (Map.Entry<SurfaceView, SurfaceHolder.Callback> entry : trackedSurfaceViews.entrySet()) {
      entry.getKey().getHolder().removeCallback(entry.getValue());
    }
    trackedSurfaceViews.clear();
    if (hwRenderer != null) {
      hwRenderer.stop();
      hwRenderer.setSurface(null);
      hwRenderer.destroy();
      hwRenderer = null;
    }
    rootNode = null;
    if (readerSurface != null) {
      readerSurface.release();
      readerSurface = null;
    }
    nativeUnregisterView(viewId);
    try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
      if (uiSc != null && uiSc.isValid()) {
        tx.reparent(uiSc, null);
      }
      if (containerSc != null && containerSc.isValid()) {
        tx.reparent(containerSc, null);
      }
      tx.apply();
    } catch (Throwable ignored) {
    }
    if (uiSc != null) {
      uiSc.release();
      uiSc = null;
    }
    if (containerSc != null) {
      containerSc.release();
      containerSc = null;
    }
  }

  private void ensureSurfaceControls() {
    if (surfaceControlsRegistered) {
      nativeUpdateViewFlags(viewId, hasSurfaceView, computeOpaqueHint());
      return;
    }
    SurfaceControl parentSc =
        flutterSurfaceView != null ? flutterSurfaceView.getSurfaceControl() : null;
    if (flutterSurfaceView != null && (parentSc == null || !parentSc.isValid())) {
      if (pendingFlutterSurfaceCallback == null) {
        pendingFlutterSurfaceCallback =
            new SurfaceHolder.Callback() {
              @Override
              public void surfaceCreated(@NonNull SurfaceHolder holder) {
                if (flutterSurfaceView != null && pendingFlutterSurfaceCallback != null) {
                  flutterSurfaceView.getHolder().removeCallback(pendingFlutterSurfaceCallback);
                  pendingFlutterSurfaceCallback = null;
                }
                if (!disposed) {
                  ensureSurfaceControls();
                  if (isLaidOut() && !isPureSurfaceView) {
                    scheduleRenderSameVsync();
                  }
                }
              }

              @Override
              public void surfaceChanged(
                  @NonNull SurfaceHolder holder, int format, int width, int height) {}

              @Override
              public void surfaceDestroyed(@NonNull SurfaceHolder holder) {}
            };
        flutterSurfaceView.getHolder().addCallback(pendingFlutterSurfaceCallback);
      }
      return;
    }
    AttachedSurfaceControl rootAsc = getRootSurfaceControl();
    if ((parentSc == null || !parentSc.isValid()) && rootAsc == null) {
      return;
    }
    containerSc =
        new SurfaceControl.Builder().setName("FlutterPF_C#" + viewId).setHidden(true).build();
    uiSc =
        new SurfaceControl.Builder()
            .setName("FlutterPF_UI#" + viewId)
            .setParent(containerSc)
            .setBufferSize(Math.max(1, bufferWidth), Math.max(1, bufferHeight))
            .setFormat(PixelFormat.RGBA_8888)
            .setOpaque(computeOpaqueHint())
            .setHidden(false)
            .build();
    try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
      if (parentSc != null && parentSc.isValid()) {
        tx.reparent(containerSc, parentSc);
      } else {
        SurfaceControl.Transaction rep = rootAsc.buildReparentTransaction(containerSc);
        if (rep != null) {
          tx.merge(rep);
          rep.close();
        }
      }
      tx.setLayer(uiSc, 0);
      tx.setVisibility(uiSc, true);
      tx.setVisibility(containerSc, false);
      tx.apply();
    }
    scanSurfaceViews();
    nativeRegisterSurfaceControls(viewId, containerSc, uiSc, hasSurfaceView, computeOpaqueHint());
    surfaceControlsRegistered = true;
    if (hasSurfaceView) {
      reparentTrackedSurfaceViews();
    }
  }

  private void createOrResizeRenderer(int width, int height) {
    Surface newSurface = nativeCreateOrResizeReader(viewId, width, height, MAX_IMAGES);
    if (newSurface == null) {
      Log.e(TAG, "Failed to create native AImageReader for view " + viewId);
      return;
    }
    bufferWidth = width;
    bufferHeight = height;
    if (hwRenderer == null) {
      hwRenderer = new HardwareRenderer();
      hwRenderer.setName("FlutterPF#" + viewId);
      hwRenderer.setOpaque(false);
      configureMaterialLightSource(hwRenderer, width);
      rootNode = new RenderNode("FlutterPFRoot#" + viewId);
      rootNode.setClipToBounds(false);
      hwRenderer.setContentRoot(rootNode);
      hwRenderer.setSurface(newSurface);
      hwRenderer.start();
    } else {
      hwRenderer.setSurface(newSurface);
    }
    if (readerSurface != null) {
      readerSurface.release();
    }
    readerSurface = newSurface;
  }

  private void configureMaterialLightSource(@NonNull HardwareRenderer renderer, int widthPx) {
    float density = getResources().getDisplayMetrics().density;
    float ambientAlpha = 0.039f;
    float spotAlpha = 0.19f;
    TypedArray a =
        getContext()
            .obtainStyledAttributes(
                new int[] {android.R.attr.ambientShadowAlpha, android.R.attr.spotShadowAlpha});
    try {
      ambientAlpha = a.getFloat(0, ambientAlpha);
      spotAlpha = a.getFloat(1, spotAlpha);
    } finally {
      a.recycle();
    }
    renderer.setLightSourceAlpha(ambientAlpha, spotAlpha);
    renderer.setLightSourceGeometry(widthPx * 0.5f, 0f, 600f * density, 800f * density);
  }

  private void renderOffscreenNow(long vsyncNanos) {
    if (disposed
        || isPureSurfaceView
        || hwRenderer == null
        || rootNode == null
        || bufferWidth <= 0
        || bufferHeight <= 0) {
      return;
    }
    inOffscreenDraw = true;
    try {
      rootNode.setPosition(0, 0, bufferWidth, bufferHeight);
      RecordingCanvas rc = rootNode.beginRecording(bufferWidth, bufferHeight);
      try {
        rc.drawColor(Color.TRANSPARENT, PorterDuff.Mode.CLEAR);
        rc.enableZ();
        try {
          for (int i = 0; i < getChildCount(); i++) {
            View child = getChildAt(i);
            if (child.getVisibility() == VISIBLE && !(child instanceof SurfaceView)) {
              drawChild(rc, child, getDrawingTime());
            }
          }
        } finally {
          rc.disableZ();
        }
      } finally {
        rootNode.endRecording();
      }
    } finally {
      inOffscreenDraw = false;
    }
    int res = hwRenderer.createRenderRequest().setVsyncTime(vsyncNanos).syncAndDraw();
    if ((res & HardwareRenderer.SYNC_REDRAW_REQUESTED) != 0) {
      scheduleRenderNextVsync();
    }
    if (surfaceControlsRegistered) {
      nativeUpdateViewFlags(viewId, hasSurfaceView, computeOpaqueHint());
    }
  }

  private void scheduleRenderSameVsync() {
    if (!renderPosted && !disposed) {
      renderPosted = true;
      mainHandler.post(renderRunnable);
    }
  }

  private void scheduleRenderNextVsync() {
    if (!nextVsyncPosted && !disposed) {
      nextVsyncPosted = true;
      Choreographer.getInstance().postFrameCallback(nextVsyncCallback);
    }
  }

  private boolean computeOpaqueHint() {
    View child = getChildCount() > 0 ? getChildAt(0) : null;
    if (child == null) {
      return false;
    }
    if (child.isOpaque()) {
      return true;
    }
    Drawable bg = child.getBackground();
    if (bg instanceof ColorDrawable) {
      return ((ColorDrawable) bg).getAlpha() == 255;
    }
    // WebView.isOpaque() returns false by default on Android 15-17 even when rendering an opaque
    // document with default white base color; only treat as translucent if an explicit alpha < 255
    // ColorDrawable background is attached.
    return child instanceof WebView;
  }

  private void scanSurfaceViews() {
    int count = 0;
    count += collectSurfaceViews(this);
    hasSurfaceView = count > 0;
    isPureSurfaceView =
        (count == 1 && getChildCount() == 1 && getChildAt(0) instanceof SurfaceView);
  }

  private int collectSurfaceViews(View v) {
    if (v instanceof SurfaceView) {
      SurfaceView sv = (SurfaceView) v;
      if (!trackedSurfaceViews.containsKey(sv)) {
        SurfaceHolder.Callback cb =
            new SurfaceHolder.Callback() {
              @Override
              public void surfaceCreated(@NonNull SurfaceHolder holder) {
                reparentSingleSurfaceView(sv);
              }

              @Override
              public void surfaceChanged(
                  @NonNull SurfaceHolder holder, int format, int width, int height) {
                reparentSingleSurfaceView(sv);
              }

              @Override
              public void surfaceDestroyed(@NonNull SurfaceHolder holder) {}
            };
        sv.getHolder().addCallback(cb);
        trackedSurfaceViews.put(sv, cb);
      }
      return 1;
    }
    int total = 0;
    if (v instanceof ViewGroup) {
      ViewGroup vg = (ViewGroup) v;
      for (int i = 0; i < vg.getChildCount(); i++) {
        total += collectSurfaceViews(vg.getChildAt(i));
      }
    }
    return total;
  }

  private void reparentTrackedSurfaceViews() {
    for (SurfaceView sv : trackedSurfaceViews.keySet()) {
      reparentSingleSurfaceView(sv);
    }
  }

  private void applyReparentTransaction(@NonNull SurfaceControl svSc, boolean onDraw) {
    if (disposed || containerSc == null || !containerSc.isValid() || !svSc.isValid()) {
      return;
    }
    if (onDraw) {
      AttachedSurfaceControl rootAsc = getRootSurfaceControl();
      if (rootAsc != null) {
        SurfaceControl.Transaction tx = new SurfaceControl.Transaction();
        tx.reparent(svSc, containerSc)
            .setLayer(svSc, -1)
            .setPosition(svSc, 0f, 0f)
            .setVisibility(svSc, true);
        if (rootAsc.applyTransactionOnDraw(tx)) {
          return;
        }
        tx.close();
      }
    }
    try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
      tx.reparent(svSc, containerSc)
          .setLayer(svSc, -1)
          .setPosition(svSc, 0f, 0f)
          .setVisibility(svSc, true)
          .apply();
    }
  }

  private void reparentSingleSurfaceView(SurfaceView sv) {
    if (disposed || containerSc == null || !containerSc.isValid()) {
      return;
    }
    SurfaceControl svSc = sv.getSurfaceControl();
    if (svSc == null || !svSc.isValid()) {
      return;
    }
    // SurfaceView.updateSurface() queues updateRelativeZ(mSurfaceControl, vri, mSubLayer) via
    // applyTransactionOnVriDraw *before* invoking surfaceCreated(), so a synchronous apply() alone
    // gets overwritten on the next VRI draw. Apply immediately, queue on the same VRI draw
    // transaction after SurfaceView's update, and re-assert once posted on the UI looper.
    applyReparentTransaction(svSc, /*onDraw=*/ false);
    applyReparentTransaction(svSc, /*onDraw=*/ true);
    mainHandler.post(
        () -> {
          SurfaceControl latest = sv.getSurfaceControl();
          if (latest != null && latest.isValid()) {
            applyReparentTransaction(latest, /*onDraw=*/ true);
          }
        });
  }
}

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static io.flutter.Build.API_LEVELS;

import android.content.Context;
import android.graphics.PixelFormat;
import android.graphics.RectF;
import android.os.Build;
import android.view.BlurRegion;
import android.view.RoundedRectBlurRegion;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import androidx.annotation.ChecksSdkIntAtLeast;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.UiThread;
import androidx.annotation.VisibleForTesting;
import io.flutter.Log;
import io.flutter.embedding.android.FlutterView;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.function.Consumer;

/**
 * Applies {@code BackdropFilter} blurs over Hybrid Composition++ platform views using
 * SurfaceFlinger.
 *
 * <p>Under HCPP a platform view's pixels never reach Flutter, so Flutter cannot blur them itself.
 * SurfaceFlinger is the only place where the Flutter background, the Android view hierarchy, and
 * any child {@code SurfaceView}s are composited on the same frame, and it can blur content behind a
 * layer. Public API for that exists only on {@link SurfaceView#setBlurRegions} (API 37), so this
 * class lazily adds one full-size, transparent, buffer-less {@link SurfaceView} (the "carrier") to
 * the {@link FlutterView} once a frame actually requests at least one blur:
 *
 * <ul>
 *   <li>The carrier is composited above the window content (and therefore above platform views) via
 *       {@link SurfaceView#setCompositionOrder}. It never posts a buffer; SurfaceFlinger draws a
 *       layer that only has blur regions, so it allocates no pixel buffer.
 *   <li>{@link PlatformViewsController2} reparents the Flutter overlay {@link SurfaceControl} under
 *       {@link SurfaceView#getSurfaceControl()}, which the SurfaceView documentation describes as
 *       that method's "only well-defined usage". Children with z {@code >= 0} draw above their
 *       parent, so the filter's own children stay sharp above the blur. Blur regions are withheld
 *       until the overlay is parented to the carrier's valid {@link SurfaceControl} so the overlay
 *       itself is never blurred on frame 0.
 *   <li>{@code SurfaceView} applies blur regions on the same frame as the view hierarchy draw,
 *       which is also the frame {@link android.view.AttachedSurfaceControl#applyTransactionOnDraw}
 *       targets, keeping the blur synchronized with the overlay.
 * </ul>
 *
 * <p>Known limitations: only Gaussian-style blur is supported (color filters and shaders in a
 * backdrop filter are approximated as blur alone over the platform view), regions are axis-aligned
 * rounded rectangles (arbitrary paths and rotated/sheared clips approximate as their bounding box),
 * and Flutter content painted between a platform view and the filter is replaced with its blurred
 * copy only when the filter uses ungrouped, opaque, top-level {@code srcOver} compositing (grouped,
 * translucent, or custom-blend filters keep {@code srcOver} so they do not erase intervening draws
 * or punch through the overlay). Platform views painted above a backdrop filter are subtracted into
 * disjoint rectangular strips matching the overlay's difference clip.
 *
 * <p>All methods must be called on the platform (UI) thread.
 */
class BackdropBlurCarrier {
  private static final String TAG = "BackdropBlurCarrier";

  /**
   * Number of floats per blur sent by the engine: {@code [left, top, right, bottom, sigma, alpha,
   * topLeftX, topLeftY, topRightX, topRightY, bottomLeftX, bottomLeftY, bottomRightX,
   * bottomRightY]}. Corner order matches {@link RoundedRectBlurRegion} (bottom-left before
   * bottom-right).
   */
  static final int BLUR_FIELDS = 14;

  /**
   * Composition order of the carrier relative to the window. Platform views that use {@link
   * SurfaceView#setZOrderOnTop} sit at 1; the carrier must be above them to blur them.
   */
  @VisibleForTesting static final int CARRIER_COMPOSITION_ORDER = 1000;

  /** Z of the Flutter overlay among the carrier's children (the carrier's own buffer is at -1). */
  static final int OVERLAY_LAYER_Z = 1000;

  /**
   * SurfaceFlinger's blur "radius" maps to Gaussian sigma via RenderEngine's {@code kBlurSigmaScale
   * = 0.57735f} ({@code 1 / sqrt(3)}), so {@code blurRadius = sigma * sqrt(3)}.
   */
  private static final float SIGMA_TO_BLUR_RADIUS = 1.7320508f;

  interface Listener {
    void onCarrierSurfaceCreated();

    void onCarrierSurfaceDestroyed(@Nullable SurfaceControl destroyedSurfaceControl);

    void onCrossWindowBlurEnabledChanged(boolean enabled);
  }

  /** Minimum SDK with {@link SurfaceView#setBlurRegions}. */
  @ChecksSdkIntAtLeast(api = API_LEVELS.API_37)
  static boolean isSupported() {
    return Build.VERSION.SDK_INT >= API_LEVELS.API_37;
  }

  /**
   * Isolates API 26+/31+/34+/36+/37+ class and method references so instantiating {@link
   * BackdropBlurCarrier} on API 24–36 avoids ART soft-verification overhead.
   */
  @RequiresApi(API_LEVELS.API_37)
  private static final class Api37 {
    // Reused per frame to avoid garbage during animations; SurfaceView copies the regions.
    private final ArrayList<BlurRegion> scratchRegions = new ArrayList<>();

    static boolean isCrossWindowBlurEnabled(@NonNull WindowManager wm) {
      return wm.isCrossWindowBlurEnabled();
    }

    static void addCrossWindowBlurEnabledListener(
        @NonNull WindowManager wm, @NonNull Consumer<Boolean> listener) {
      wm.addCrossWindowBlurEnabledListener(listener);
    }

    static void removeCrossWindowBlurEnabledListener(
        @NonNull WindowManager wm, @NonNull Consumer<Boolean> listener) {
      wm.removeCrossWindowBlurEnabledListener(listener);
    }

    static void configureCarrierView(@NonNull SurfaceView view) {
      view.setCompositionOrder(CARRIER_COMPOSITION_ORDER);
      // No black background layer; the carrier never draws anything of its own.
      view.getHolder().setFormat(PixelFormat.TRANSLUCENT);
      // Keep the surface (and the overlay parented under it) across visibility changes.
      view.setSurfaceLifecycle(SurfaceView.SURFACE_LIFECYCLE_FOLLOWS_ATTACHMENT);
      // The carrier must be invisible to input, accessibility, and autofill: touches fall through
      // to the platform views and FlutterView beneath it.
      view.setClickable(false);
      view.setLongClickable(false);
      view.setContextClickable(false);
      view.setFocusable(false);
      view.setFocusableInTouchMode(false);
      view.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
      view.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
    }

    void setBlurRegions(@NonNull SurfaceView carrier, @NonNull float[] sanitizedBlurs) {
      final int count = sanitizedBlurs.length / BLUR_FIELDS;
      scratchRegions.clear();
      scratchRegions.ensureCapacity(count);
      for (int i = 0; i < count; i++) {
        final int base = i * BLUR_FIELDS;
        final float[] cornerRadii =
            new float[] {
              sanitizedBlurs[base + 6],
              sanitizedBlurs[base + 7],
              sanitizedBlurs[base + 8],
              sanitizedBlurs[base + 9],
              sanitizedBlurs[base + 10],
              sanitizedBlurs[base + 11],
              sanitizedBlurs[base + 12],
              sanitizedBlurs[base + 13],
            };
        scratchRegions.add(
            new RoundedRectBlurRegion(
                new RectF(
                    sanitizedBlurs[base],
                    sanitizedBlurs[base + 1],
                    sanitizedBlurs[base + 2],
                    sanitizedBlurs[base + 3]),
                cornerRadii,
                sanitizedBlurs[base + 5],
                sanitizedBlurs[base + 4]));
      }
      carrier.setBlurRegions(scratchRegions);
      scratchRegions.clear();
    }

    static void clearBlurRegions(@NonNull SurfaceView carrier) {
      carrier.setBlurRegions(null);
    }
  }

  private final Listener listener;
  @Nullable private Api37 api37;
  @Nullable private FlutterView flutterView;
  @Nullable private WindowManager windowManager;
  @Nullable private Consumer<Boolean> blurEnabledListener;
  @Nullable private SurfaceView carrier;
  @Nullable private SurfaceHolder.Callback surfaceCallback;
  private boolean crossWindowBlurEnabled = true;
  // True only when blur regions were explicitly applied to the carrier's *current* surface while
  // the overlay was parented to it. Reset on surfaceCreated/surfaceDestroyed.
  private boolean hasBlurRegions = false;
  // True whenever the SurfaceView instance itself may still hold non-empty blur regions.
  // SurfaceView.releaseSurfaces() does not clear its retained blur regions and updateSurface()
  // re-applies them before invoking surfaceCreated(), so this stays true across
  // surfaceDestroyed/surfaceCreated until setBlurRegions(null) runs or the carrier is dropped.
  private boolean carrierHasBlurRegions = false;
  // Sanitized blurs currently requested by the latest committed frame, with slot 4 already
  // converted from sigma to SurfaceFlinger blur radius. Null when no blurs are desired.
  @Nullable private float[] desiredBlurs;
  // The exact sanitized array currently applied to `carrier`, used to skip redundant calls.
  @Nullable private float[] lastAppliedBlurs;
  private boolean loggedBlurDisabled = false;
  private boolean loggedMalformedBlurs = false;

  BackdropBlurCarrier(@NonNull Listener listener) {
    this.listener = listener;
  }

  @RequiresApi(API_LEVELS.API_37)
  private Api37 getApi37() {
    if (api37 == null) {
      api37 = new Api37();
    }
    return api37;
  }

  boolean hasCarrier() {
    return carrier != null;
  }

  boolean hasDesiredBlurs() {
    return desiredBlurs != null && desiredBlurs.length > 0;
  }

  boolean hasAppliedBlurRegions() {
    return hasBlurRegions;
  }

  /**
   * Returns whether cross-window blur is currently enabled without creating the carrier view or
   * registering a listener when none is attached yet.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  boolean isNativeBlurAvailable(@NonNull FlutterView view, boolean logIfDisabled) {
    final boolean enabled;
    if (flutterView == view) {
      enabled = crossWindowBlurEnabled;
    } else {
      final Context viewContext = view.getContext();
      if (viewContext == null) {
        return false;
      }
      final WindowManager wm = viewContext.getSystemService(WindowManager.class);
      enabled = wm == null || Api37.isCrossWindowBlurEnabled(wm);
    }
    if (!enabled && logIfDisabled && !loggedBlurDisabled) {
      Log.w(
          TAG,
          "A BackdropFilter blur covers a platform view, but cross-window blur is disabled on this"
              + " device. The platform view will not be blurred.");
      loggedBlurDisabled = true;
    }
    return enabled;
  }

  /**
   * Attaches the {@link WindowManager} cross-window blur listener to {@code view} without yet
   * creating the carrier {@link SurfaceView}.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  void ensureListenerAttached(@NonNull FlutterView view) {
    final Context viewContext = view.getContext();
    if (viewContext == null) {
      return;
    }
    if (flutterView == view) {
      return;
    }
    if (flutterView != null) {
      detachFromView();
    }
    flutterView = view;
    windowManager = viewContext.getSystemService(WindowManager.class);
    if (windowManager != null) {
      crossWindowBlurEnabled = Api37.isCrossWindowBlurEnabled(windowManager);
      // WindowManager dispatches asynchronously on the main executor and removing a listener does
      // not cancel already-queued callbacks; guard against stale callbacks by instance identity.
      final Consumer<Boolean> callback =
          new Consumer<Boolean>() {
            @Override
            public void accept(Boolean enabled) {
              if (blurEnabledListener != this || flutterView == null) {
                return;
              }
              onCrossWindowBlurEnabledChanged(Boolean.TRUE.equals(enabled));
            }
          };
      blurEnabledListener = callback;
      Api37.addCrossWindowBlurEnabledListener(windowManager, callback);
    } else {
      crossWindowBlurEnabled = true;
    }
  }

  /**
   * Records the latest frame's sanitized blurs (produced by {@link #sanitizeBlurs}) and lazily
   * creates the carrier {@link SurfaceView} when at least one blur is requested and cross-window
   * blur is enabled. Call {@link #syncBlurRegions(boolean)} once overlay parenting is resolved.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  void prepareSanitizedBlurs(@NonNull FlutterView view, @Nullable float[] sanitizedBlurs) {
    if (sanitizedBlurs == null || sanitizedBlurs.length == 0) {
      clearBlurRegions();
      return;
    }
    ensureListenerAttached(view);
    if (flutterView != view || !crossWindowBlurEnabled) {
      clearBlurRegions();
      return;
    }
    desiredBlurs = sanitizedBlurs;
    ensureCarrier();
  }

  @Nullable
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  SurfaceControl getValidSurfaceControl() {
    if (carrier == null) {
      return null;
    }
    final SurfaceControl sc = carrier.getSurfaceControl();
    return (sc != null && sc.isValid()) ? sc : null;
  }

  /**
   * Pushes {@code desiredBlurs} to the carrier when {@code overlayParentedToCarrier} is true and
   * cross-window blur is enabled, skipping redundant calls when unchanged. Otherwise clears any
   * blur regions held by the carrier while keeping {@code desiredBlurs} queued so {@link
   * SurfaceHolder.Callback#surfaceCreated} or the next commit can apply them safely.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  void syncBlurRegions(boolean overlayParentedToCarrier) {
    if (carrier == null) {
      return;
    }
    if (desiredBlurs == null || !crossWindowBlurEnabled || !overlayParentedToCarrier) {
      clearCarrierBlurRegions();
      return;
    }
    if (hasBlurRegions && Arrays.equals(desiredBlurs, lastAppliedBlurs)) {
      return;
    }
    getApi37().setBlurRegions(carrier, desiredBlurs);
    lastAppliedBlurs = desiredBlurs;
    hasBlurRegions = true;
    carrierHasBlurRegions = true;
  }

  /** Clears both desired blurs and any blur regions currently retained by the carrier. */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  void clearBlurRegions() {
    desiredBlurs = null;
    clearCarrierBlurRegions();
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  private void clearCarrierBlurRegions() {
    if (carrier != null && (carrierHasBlurRegions || hasBlurRegions)) {
      Api37.clearBlurRegions(carrier);
    }
    carrierHasBlurRegions = false;
    hasBlurRegions = false;
    lastAppliedBlurs = null;
  }

  /**
   * Detaches from the {@link FlutterView}, removing the carrier and its listeners without invoking
   * {@link Listener#onCarrierSurfaceDestroyed}. Callers must release or reparent the overlay away
   * from the carrier before calling this method.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  void detachFromView() {
    desiredBlurs = null;
    if (flutterView == null) {
      return;
    }
    if (blurEnabledListener != null) {
      if (windowManager != null) {
        Api37.removeCrossWindowBlurEnabledListener(windowManager, blurEnabledListener);
      }
      blurEnabledListener = null;
    }
    windowManager = null;
    if (carrier != null) {
      clearCarrierBlurRegions();
      if (surfaceCallback != null) {
        carrier.getHolder().removeCallback(surfaceCallback);
        surfaceCallback = null;
      }
      final ViewGroup parent = (ViewGroup) carrier.getParent();
      if (parent != null) {
        parent.removeView(carrier);
      }
      carrier = null;
    }
    hasBlurRegions = false;
    carrierHasBlurRegions = false;
    lastAppliedBlurs = null;
    loggedBlurDisabled = false;
    crossWindowBlurEnabled = true;
    flutterView = null;
  }

  /**
   * Validates and normalizes a flattened blur array, dropping malformed, empty, non-finite,
   * zero-radius, or zero-alpha entries, converting {@code sigma} to a SurfaceFlinger blur radius,
   * normalizing {@code -0.0f} to {@code 0.0f}, and proportionally clamping corner radii to each
   * region's bounds. Returns {@code null} when no valid regions remain.
   */
  @Nullable
  float[] sanitizeBlurs(@NonNull float[] blurs) {
    if (blurs.length == 0) {
      return null;
    }
    if (blurs.length % BLUR_FIELDS != 0) {
      if (!loggedMalformedBlurs) {
        Log.w(
            TAG,
            "Ignoring malformed backdrop blur payload of length "
                + blurs.length
                + " (expected a multiple of "
                + BLUR_FIELDS
                + ").");
        loggedMalformedBlurs = true;
      }
      return null;
    }
    final int count = blurs.length / BLUR_FIELDS;
    final float[] out = new float[blurs.length];
    int outOffset = 0;
    for (int i = 0; i < count; i++) {
      final int base = i * BLUR_FIELDS;
      final float left = normalizeZero(blurs[base]);
      final float top = normalizeZero(blurs[base + 1]);
      final float right = normalizeZero(blurs[base + 2]);
      final float bottom = normalizeZero(blurs[base + 3]);
      if (!Float.isFinite(left)
          || !Float.isFinite(top)
          || !Float.isFinite(right)
          || !Float.isFinite(bottom)
          || !(right > left)
          || !(bottom > top)) {
        continue;
      }
      final float width = right - left;
      final float height = bottom - top;
      if (!Float.isFinite(width) || !Float.isFinite(height)) {
        continue;
      }
      final float blurRadius = normalizeZero(sigmaToBlurRadius(blurs[base + 4]));
      if (!Float.isFinite(blurRadius) || !(blurRadius > 0f)) {
        continue;
      }
      final float rawAlpha = blurs[base + 5];
      if (!Float.isFinite(rawAlpha)) {
        continue;
      }
      final float alpha = normalizeZero(Math.max(0f, Math.min(1f, rawAlpha)));
      if (!(alpha > 0f)) {
        continue;
      }
      // Accumulate sums in double precision so huge finite radii clamp proportionally instead of
      // overflowing float to infinity.
      double tlX = sanitizeRadius(blurs[base + 6]);
      double tlY = sanitizeRadius(blurs[base + 7]);
      double trX = sanitizeRadius(blurs[base + 8]);
      double trY = sanitizeRadius(blurs[base + 9]);
      double blX = sanitizeRadius(blurs[base + 10]);
      double blY = sanitizeRadius(blurs[base + 11]);
      double brX = sanitizeRadius(blurs[base + 12]);
      double brY = sanitizeRadius(blurs[base + 13]);
      double scale = 1.0;
      if (tlX + trX > width) {
        scale = Math.min(scale, width / (tlX + trX));
      }
      if (blX + brX > width) {
        scale = Math.min(scale, width / (blX + brX));
      }
      if (tlY + blY > height) {
        scale = Math.min(scale, height / (tlY + blY));
      }
      if (trY + brY > height) {
        scale = Math.min(scale, height / (trY + brY));
      }
      out[outOffset] = left;
      out[outOffset + 1] = top;
      out[outOffset + 2] = right;
      out[outOffset + 3] = bottom;
      out[outOffset + 4] = blurRadius;
      out[outOffset + 5] = alpha;
      out[outOffset + 6] = sanitizeRadius((float) (tlX * scale));
      out[outOffset + 7] = sanitizeRadius((float) (tlY * scale));
      out[outOffset + 8] = sanitizeRadius((float) (trX * scale));
      out[outOffset + 9] = sanitizeRadius((float) (trY * scale));
      out[outOffset + 10] = sanitizeRadius((float) (blX * scale));
      out[outOffset + 11] = sanitizeRadius((float) (blY * scale));
      out[outOffset + 12] = sanitizeRadius((float) (brX * scale));
      out[outOffset + 13] = sanitizeRadius((float) (brY * scale));
      outOffset += BLUR_FIELDS;
    }
    if (outOffset == 0) {
      return null;
    }
    return outOffset == out.length ? out : Arrays.copyOf(out, outOffset);
  }

  private static float normalizeZero(float value) {
    return value == 0f ? 0f : value;
  }

  private static float sanitizeRadius(float value) {
    return (Float.isFinite(value) && value > 0f) ? value : 0f;
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  private void onCrossWindowBlurEnabledChanged(boolean enabled) {
    final boolean changed = crossWindowBlurEnabled != enabled;
    crossWindowBlurEnabled = enabled;
    if (!enabled) {
      clearCarrierBlurRegions();
    }
    if (changed) {
      listener.onCrossWindowBlurEnabledChanged(enabled);
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  private void ensureCarrier() {
    if (carrier != null || flutterView == null || flutterView.getContext() == null) {
      return;
    }
    final SurfaceView view = createSurfaceView(flutterView.getContext());
    Api37.configureCarrierView(view);
    final SurfaceHolder.Callback callback =
        new SurfaceHolder.Callback() {
          @Override
          public void surfaceCreated(@NonNull SurfaceHolder holder) {
            if (carrier != view) {
              return;
            }
            // Keep carrierHasBlurRegions untouched: SurfaceView retains blur regions across
            // surface destruction and re-applies them before surfaceCreated(), so the listener's
            // syncBlurRegions() call must clear or update them explicitly.
            hasBlurRegions = false;
            lastAppliedBlurs = null;
            listener.onCarrierSurfaceCreated();
          }

          @Override
          public void surfaceChanged(
              @NonNull SurfaceHolder holder, int format, int width, int height) {
            if (carrier != view) {
              return;
            }
            // Per SurfaceView#setBlurRegions, regions should be re-applied when dimensions change.
            lastAppliedBlurs = null;
            if (hasBlurRegions && crossWindowBlurEnabled && desiredBlurs != null) {
              syncBlurRegions(/*overlayParentedToCarrier=*/ true);
            }
          }

          @Override
          public void surfaceDestroyed(@NonNull SurfaceHolder holder) {
            if (carrier != view) {
              return;
            }
            final SurfaceControl destroyedSc = view.getSurfaceControl();
            // Do not call setBlurRegions(null) synchronously here: when ViewRootImpl's surface is
            // invalid, SurfaceView.updateSurface() dispatches surfaceDestroyed() before
            // releaseSurfaces(), and setBlurRegions() re-enters updateSurface(). Leave
            // carrierHasBlurRegions intact so subsequent clear/sync calls clear the retained list.
            hasBlurRegions = false;
            lastAppliedBlurs = null;
            listener.onCarrierSurfaceDestroyed(destroyedSc);
          }
        };
    view.getHolder().addCallback(callback);
    carrier = view;
    surfaceCallback = callback;
    flutterView.addView(
        view,
        new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
  }

  @VisibleForTesting
  @NonNull
  SurfaceView createSurfaceView(@NonNull Context context) {
    return new SurfaceView(context);
  }

  @VisibleForTesting
  static float sigmaToBlurRadius(float sigma) {
    if (!Float.isFinite(sigma) || !(sigma > 0f)) {
      return 0f;
    }
    return sigma * SIGMA_TO_BLUR_RADIUS;
  }

  @VisibleForTesting
  @Nullable
  SurfaceView getCarrierViewForTest() {
    return carrier;
  }

  /** Simulates the system toggling cross-window blur (e.g. battery saver). */
  @VisibleForTesting
  @RequiresApi(API_LEVELS.API_37)
  void setCrossWindowBlurEnabledForTest(boolean enabled) {
    onCrossWindowBlurEnabledChanged(enabled);
  }
}

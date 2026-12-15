// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static io.flutter.Build.API_LEVELS;
import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.clearInvocations;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.spy;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.content.Context;
import android.content.ContextWrapper;
import android.os.Build;
import android.view.BlurRegion;
import android.view.RoundedRectBlurRegion;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import androidx.annotation.NonNull;
import androidx.annotation.RequiresApi;
import androidx.test.core.app.ApplicationProvider;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.android.FlutterSurfaceView;
import io.flutter.embedding.android.FlutterView;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Consumer;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.Shadows;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowLooper;
import org.robolectric.shadows.ShadowSurfaceView;

@RunWith(AndroidJUnit4.class)
public class BackdropBlurCarrierTest {
  private static final float[] ONE_BLUR = {
    10f,
    20f,
    110f,
    220f,
    /*sigma=*/ 6f,
    /*alpha=*/ 0.75f,
    /*tl=*/ 1f,
    2f,
    /*tr=*/ 3f,
    4f,
    /*bl=*/ 5f,
    6f,
    /*br=*/ 7f,
    8f,
  };

  private FlutterView newFlutterView() {
    final Context context = ApplicationProvider.getApplicationContext();
    return new FlutterView(context, new FlutterSurfaceView(context));
  }

  private FlutterView newFlutterViewWithWindowManager(WindowManager windowManager) {
    final Context base = ApplicationProvider.getApplicationContext();
    final AtomicReference<WindowManager> wmRef = new AtomicReference<>(null);
    final Context wrapped =
        new ContextWrapper(base) {
          @Override
          public Object getSystemService(String name) {
            if (Context.WINDOW_SERVICE.equals(name) && wmRef.get() != null) {
              return wmRef.get();
            }
            return super.getSystemService(name);
          }
        };
    final FlutterView view = new FlutterView(wrapped, new FlutterSurfaceView(base));
    wmRef.set(windowManager);
    return view;
  }

  @RequiresApi(API_LEVELS.API_37)
  private static void attachAndEnable(BackdropBlurCarrier carrier, FlutterView flutterView) {
    carrier.ensureListenerAttached(flutterView);
    // Drain the initial async callback queued by WindowManager.addCrossWindowBlurEnabledListener.
    ShadowLooper.idleMainLooper();
    carrier.setCrossWindowBlurEnabledForTest(true);
  }

  private static BackdropBlurCarrier newSpyCarrier(BackdropBlurCarrier.Listener listener) {
    return new BackdropBlurCarrier(listener) {
      @Override
      @NonNull
      SurfaceView createSurfaceView(@NonNull Context context) {
        return spy(new SurfaceView(context));
      }
    };
  }

  private static SurfaceView requireCarrier(BackdropBlurCarrier carrier) {
    final SurfaceView view = carrier.getCarrierViewForTest();
    assertNotNull(view);
    return view;
  }

  private static ShadowSurfaceView.FakeSurfaceHolder getFakeHolder(SurfaceView view) {
    return ((ShadowSurfaceView) Shadows.shadowOf(view)).getFakeSurfaceHolder();
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void listenerAttachmentIsLazyAndCarrierIsInputA11yAutofillTransparent() {
    final FlutterView flutterView = newFlutterView();
    final BackdropBlurCarrier carrier = newSpyCarrier(mock(BackdropBlurCarrier.Listener.class));

    carrier.ensureListenerAttached(flutterView);
    ShadowLooper.idleMainLooper();
    assertNull(carrier.getCarrierViewForTest());

    carrier.setCrossWindowBlurEnabledForTest(true);
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));

    final SurfaceView view = requireCarrier(carrier);
    assertEquals(flutterView, view.getParent());
    assertEquals(BackdropBlurCarrier.CARRIER_COMPOSITION_ORDER, view.getCompositionOrder());
    assertFalse(view.isClickable());
    assertFalse(view.isLongClickable());
    assertFalse(view.isContextClickable());
    assertFalse(view.isFocusable());
    assertFalse(view.isFocusableInTouchMode());
    assertEquals(View.IMPORTANT_FOR_ACCESSIBILITY_NO, view.getImportantForAccessibility());
    assertEquals(View.IMPORTANT_FOR_AUTOFILL_NO, view.getImportantForAutofill());
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void defersSetBlurRegionsUntilOverlayParentedAndMapsAll14Fields() {
    final FlutterView flutterView = newFlutterView();
    final BackdropBlurCarrier carrier = newSpyCarrier(mock(BackdropBlurCarrier.Listener.class));
    attachAndEnable(carrier, flutterView);

    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(/*overlayParentedToCarrier=*/ false);

    final SurfaceView view = requireCarrier(carrier);
    assertTrue(carrier.hasDesiredBlurs());
    assertFalse(carrier.hasAppliedBlurRegions());
    verify(view, never()).setBlurRegions(any());

    carrier.syncBlurRegions(/*overlayParentedToCarrier=*/ true);
    assertTrue(carrier.hasAppliedBlurRegions());
    verify(view, times(1)).setBlurRegions(any());

    final List<BlurRegion> regions = view.getBlurRegions();
    assertEquals(1, regions.size());
    final RoundedRectBlurRegion region = (RoundedRectBlurRegion) regions.get(0);
    assertEquals(10f, region.getBounds().left, 0f);
    assertEquals(20f, region.getBounds().top, 0f);
    assertEquals(110f, region.getBounds().right, 0f);
    assertEquals(220f, region.getBounds().bottom, 0f);
    assertEquals(0.75f, region.getAlpha(), 0f);
    assertEquals(BackdropBlurCarrier.sigmaToBlurRadius(6f), region.getBlurRadius(), 0f);
    assertArrayEquals(new float[] {1f, 2f, 3f, 4f, 5f, 6f, 7f, 8f}, region.getCornerRadii(), 0f);
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void dedupesUnchangedBlursIncludingNegativeZeroAndReappliesOnSurfaceChanged() {
    final FlutterView flutterView = newFlutterView();
    final BackdropBlurCarrier carrier = newSpyCarrier(mock(BackdropBlurCarrier.Listener.class));
    attachAndEnable(carrier, flutterView);

    final float[] withZero = ONE_BLUR.clone();
    withZero[6] = 0.0f;
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(withZero));
    carrier.syncBlurRegions(true);

    final float[] withNegZero = ONE_BLUR.clone();
    withNegZero[6] = -0.0f;
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(withNegZero));
    carrier.syncBlurRegions(true);

    final SurfaceView view = requireCarrier(carrier);
    verify(view, times(1)).setBlurRegions(any());

    // Dimension change forces re-application per SurfaceView#setBlurRegions contract.
    final ShadowSurfaceView.FakeSurfaceHolder holder = getFakeHolder(view);
    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceChanged(holder, 0, 500, 800);
    }
    verify(view, times(2)).setBlurRegions(any());
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void clearAndSurfaceLifecycleAndDetachBehaveCleanly() {
    final BackdropBlurCarrier.Listener listener = mock(BackdropBlurCarrier.Listener.class);
    final FlutterView flutterView = newFlutterView();
    final int childrenBefore = flutterView.getChildCount();
    final BackdropBlurCarrier carrier = newSpyCarrier(listener);
    attachAndEnable(carrier, flutterView);

    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(true);
    final SurfaceView view = requireCarrier(carrier);
    final ShadowSurfaceView.FakeSurfaceHolder holder = getFakeHolder(view);

    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceDestroyed(holder);
    }
    assertFalse(carrier.hasAppliedBlurRegions());
    assertTrue(carrier.hasDesiredBlurs());
    verify(listener, times(1)).onCarrierSurfaceDestroyed(any());

    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceCreated(holder);
    }
    verify(listener, times(1)).onCarrierSurfaceCreated();
    carrier.syncBlurRegions(true);

    carrier.clearBlurRegions();
    carrier.clearBlurRegions();
    assertFalse(carrier.hasDesiredBlurs());
    assertFalse(carrier.hasAppliedBlurRegions());
    verify(view, times(1)).setBlurRegions(null);

    carrier.detachFromView();
    assertNull(carrier.getCarrierViewForTest());
    assertEquals(childrenBefore, flutterView.getChildCount());
    assertTrue(holder.getCallbacks().isEmpty());
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void surfaceDestroyedRetainsCarrierDirtyFlagWithoutReenteringSetBlurRegions() {
    final FlutterView flutterView = newFlutterView();
    final BackdropBlurCarrier carrier = newSpyCarrier(mock(BackdropBlurCarrier.Listener.class));
    attachAndEnable(carrier, flutterView);

    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(true);
    final SurfaceView view = requireCarrier(carrier);
    final ShadowSurfaceView.FakeSurfaceHolder holder = getFakeHolder(view);
    clearInvocations(view);

    // surfaceDestroyed must not synchronously invoke setBlurRegions(null) (avoids re-entering
    // SurfaceView.updateSurface), yet must keep carrierHasBlurRegions set so clearing while
    // destroyed still clears retained regions.
    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceDestroyed(holder);
    }
    verify(view, never()).setBlurRegions(any());

    carrier.clearBlurRegions();
    verify(view, times(1)).setBlurRegions(null);
    assertTrue(view.getBlurRegions().isEmpty());

    // After recreating the surface, syncBlurRegions(false) is a no-op since already cleared.
    clearInvocations(view);
    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceCreated(holder);
    }
    carrier.syncBlurRegions(false);
    verify(view, never()).setBlurRegions(any());

    // Without clearing while destroyed, SurfaceView may re-apply retained mBlurRegions before
    // surfaceCreated; syncBlurRegions(false) must clear them explicitly.
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(true);
    clearInvocations(view);
    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceDestroyed(holder);
    }
    for (SurfaceHolder.Callback cb : holder.getCallbacks()) {
      cb.surfaceCreated(holder);
    }
    assertFalse(carrier.hasAppliedBlurRegions());
    carrier.syncBlurRegions(false);
    verify(view, times(1)).setBlurRegions(null);
    assertTrue(view.getBlurRegions().isEmpty());
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  @SuppressWarnings("unchecked")
  public void staleQueuedWindowManagerCallbackIsIgnoredAfterDetachOrViewSwap() {
    final BackdropBlurCarrier.Listener listener = mock(BackdropBlurCarrier.Listener.class);
    final BackdropBlurCarrier carrier = newSpyCarrier(listener);
    final WindowManager wm1 = mock(WindowManager.class);
    when(wm1.isCrossWindowBlurEnabled()).thenReturn(true);
    final FlutterView view1 = newFlutterViewWithWindowManager(wm1);

    carrier.ensureListenerAttached(view1);
    final ArgumentCaptor<Consumer<Boolean>> captor = ArgumentCaptor.forClass(Consumer.class);
    verify(wm1).addCrossWindowBlurEnabledListener(captor.capture());
    final Consumer<Boolean> staleCallback = captor.getValue();

    // Firing after detachFromView is ignored.
    carrier.detachFromView();
    staleCallback.accept(false);
    verify(listener, never()).onCrossWindowBlurEnabledChanged(false);

    // Firing after swapping to a second view is also ignored.
    final WindowManager wm2 = mock(WindowManager.class);
    when(wm2.isCrossWindowBlurEnabled()).thenReturn(true);
    final FlutterView view2 = newFlutterViewWithWindowManager(wm2);
    carrier.ensureListenerAttached(view2);
    carrier.prepareSanitizedBlurs(view2, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(true);
    staleCallback.accept(false);
    assertTrue(carrier.isNativeBlurAvailable(view2, false));
    assertTrue(carrier.hasAppliedBlurRegions());
    verify(listener, never()).onCrossWindowBlurEnabledChanged(false);

    // Null-boxed Boolean from the active callback does not throw.
    final ArgumentCaptor<Consumer<Boolean>> captor2 = ArgumentCaptor.forClass(Consumer.class);
    verify(wm2).addCrossWindowBlurEnabledListener(captor2.capture());
    captor2.getValue().accept(null);
    assertFalse(carrier.isNativeBlurAvailable(view2, false));
    verify(listener, times(1)).onCrossWindowBlurEnabledChanged(false);
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void crossWindowBlurToggleClearsImmediatelyAndNotifiesOnlyOnChange() {
    final BackdropBlurCarrier.Listener listener = mock(BackdropBlurCarrier.Listener.class);
    final FlutterView flutterView = newFlutterView();
    final BackdropBlurCarrier carrier = newSpyCarrier(listener);
    attachAndEnable(carrier, flutterView);
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    carrier.syncBlurRegions(true);
    assertTrue(carrier.hasAppliedBlurRegions());
    clearInvocations(listener);

    carrier.setCrossWindowBlurEnabledForTest(false);
    carrier.setCrossWindowBlurEnabledForTest(false);
    assertFalse(carrier.hasAppliedBlurRegions());
    assertFalse(carrier.isNativeBlurAvailable(flutterView, false));
    verify(listener, times(1)).onCrossWindowBlurEnabledChanged(false);

    carrier.setCrossWindowBlurEnabledForTest(true);
    assertTrue(carrier.isNativeBlurAvailable(flutterView, false));
    verify(listener, times(1)).onCrossWindowBlurEnabledChanged(true);
  }

  @Test
  public void sanitizeBlursFiltersInvalidEntriesAndClampsAlphaAndRadii() {
    final BackdropBlurCarrier carrier =
        new BackdropBlurCarrier(mock(BackdropBlurCarrier.Listener.class));
    assertNull(carrier.sanitizeBlurs(new float[0]));
    assertNull(carrier.sanitizeBlurs(new float[] {1f, 2f, 3f}));

    final float[] nanSigma = ONE_BLUR.clone();
    nanSigma[4] = Float.NaN;
    assertNull(carrier.sanitizeBlurs(nanSigma));

    final float[] zeroSigma = ONE_BLUR.clone();
    zeroSigma[4] = 0f;
    assertNull(carrier.sanitizeBlurs(zeroSigma));

    final float[] emptyRect = ONE_BLUR.clone();
    emptyRect[2] = emptyRect[0];
    assertNull(carrier.sanitizeBlurs(emptyRect));

    final float[] zeroAlpha = ONE_BLUR.clone();
    zeroAlpha[5] = 0f;
    assertNull(carrier.sanitizeBlurs(zeroAlpha));

    // Oversized alpha (>1) and oversized radii (80 + 80 > width 100), plus NaN radius.
    final float[] oversized = {
      0f, 0f, 100f, 200f, 5f, 2.5f, 80f, 80f, 80f, 80f, Float.NaN, -5f, 0f, 0f,
    };
    final float[] sanitized = carrier.sanitizeBlurs(oversized);
    assertNotNull(sanitized);
    assertEquals(BackdropBlurCarrier.sigmaToBlurRadius(5f), sanitized[4], 0f);
    assertEquals(1.0f, sanitized[5], 0f);
    assertEquals(50f, sanitized[6], 0.01f);
    assertEquals(50f, sanitized[7], 0.01f);
    assertEquals(50f, sanitized[8], 0.01f);
    assertEquals(50f, sanitized[9], 0.01f);
    assertEquals(0f, sanitized[10], 0f);
    assertEquals(0f, sanitized[11], 0f);

    // Huge finite radii whose float sum overflows to +Infinity still clamp proportionally.
    final float[] hugeRadii = {
      0f, 0f, 100f, 200f, 5f, 1f, 2e38f, 2e38f, 2e38f, 2e38f, 0f, 0f, 0f, 0f,
    };
    final float[] clampedHuge = carrier.sanitizeBlurs(hugeRadii);
    assertNotNull(clampedHuge);
    assertEquals(50f, clampedHuge[6], 0.01f);
    assertEquals(50f, clampedHuge[7], 0.01f);
    assertEquals(50f, clampedHuge[8], 0.01f);
    assertEquals(50f, clampedHuge[9], 0.01f);

    // Opposite-sign finite coordinates whose difference overflows width to +Infinity are dropped.
    final float[] overflowWidth = ONE_BLUR.clone();
    overflowWidth[0] = -3e38f;
    overflowWidth[2] = 3e38f;
    assertNull(carrier.sanitizeBlurs(overflowWidth));
  }

  @Test
  @Config(sdk = API_LEVELS.API_37)
  public void nullContextFlutterViewIsANoop() {
    final BackdropBlurCarrier carrier = newSpyCarrier(mock(BackdropBlurCarrier.Listener.class));
    final FlutterView flutterView = mock(FlutterView.class);
    carrier.prepareSanitizedBlurs(flutterView, carrier.sanitizeBlurs(ONE_BLUR));
    assertFalse(carrier.isNativeBlurAvailable(flutterView, false));
    assertNull(carrier.getCarrierViewForTest());
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.VANILLA_ICE_CREAM)
  public void unsupportedBelowApi37() {
    assertFalse(BackdropBlurCarrier.isSupported());
  }

  @Test
  public void sigmaToBlurRadiusIsSafeAndMonotonic() {
    assertEquals(0f, BackdropBlurCarrier.sigmaToBlurRadius(0f), 0f);
    assertEquals(0f, BackdropBlurCarrier.sigmaToBlurRadius(-1f), 0f);
    assertEquals(0f, BackdropBlurCarrier.sigmaToBlurRadius(Float.NaN), 0f);
    assertEquals(0f, BackdropBlurCarrier.sigmaToBlurRadius(Float.POSITIVE_INFINITY), 0f);
    assertEquals(17.320508f, BackdropBlurCarrier.sigmaToBlurRadius(10f), 1e-4f);
    assertTrue(
        BackdropBlurCarrier.sigmaToBlurRadius(20f) > BackdropBlurCarrier.sigmaToBlurRadius(10f));
  }
}

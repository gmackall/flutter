// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.when;

import android.app.Activity;
import android.content.Context;
import android.graphics.Rect;
import android.view.WindowManager;
import android.view.WindowMetrics;
import androidx.core.util.Consumer;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.window.layout.FoldingFeature;
import androidx.window.layout.WindowLayoutInfo;
import io.flutter.embedding.android.WindowInfoRepositoryCallbackAdapterWrapper.DirectExtensionBackend;
import io.flutter.embedding.android.WindowInfoRepositoryCallbackAdapterWrapper.DirectFoldingFeature;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.Test;
import org.junit.runner.RunWith;

@RunWith(AndroidJUnit4.class)
public class WindowInfoRepositoryCallbackAdapterWrapperTest {

  public interface FakeExtConsumer {
    void accept(Object value);
  }

  public static final class FakeExtFoldingFeature {
    private final Rect bounds;
    private final int type;
    private final int state;

    FakeExtFoldingFeature(Rect bounds, int type, int state) {
      this.bounds = bounds;
      this.type = type;
      this.state = state;
    }

    public Rect getBounds() {
      return bounds;
    }

    public int getType() {
      return type;
    }

    public int getState() {
      return state;
    }
  }

  public static final class FakeExtWindowLayoutInfo {
    private final List<Object> features;

    FakeExtWindowLayoutInfo(List<Object> features) {
      this.features = features;
    }

    public List<Object> getDisplayFeatures() {
      return features;
    }
  }

  public static final class FakeWindowLayoutComponent {
    FakeExtConsumer registeredConsumer;
    int registerCount = 0;
    int unregisterCount = 0;

    public void addWindowLayoutInfoListener(Context context, FakeExtConsumer consumer) {
      registerCount++;
      registeredConsumer = consumer;
    }

    public void removeWindowLayoutInfoListener(FakeExtConsumer consumer) {
      unregisterCount++;
      if (registeredConsumer == consumer) {
        registeredConsumer = null;
      }
    }
  }

  @Test
  public void directFoldingFeaturePropertiesMatchJetpackSemantics() {
    DirectFoldingFeature flatFold =
        new DirectFoldingFeature(new Rect(0, 500, 1080, 500), 1, FoldingFeature.State.FLAT);
    assertEquals(FoldingFeature.OcclusionType.NONE, flatFold.getOcclusionType());
    assertEquals(FoldingFeature.Orientation.HORIZONTAL, flatFold.getOrientation());
    assertEquals(FoldingFeature.State.FLAT, flatFold.getState());
    assertFalse(flatFold.isSeparating());

    DirectFoldingFeature halfOpenedFold =
        new DirectFoldingFeature(new Rect(0, 500, 1080, 500), 1, FoldingFeature.State.HALF_OPENED);
    assertEquals(FoldingFeature.OcclusionType.NONE, halfOpenedFold.getOcclusionType());
    assertTrue(halfOpenedFold.isSeparating());

    DirectFoldingFeature flatHinge =
        new DirectFoldingFeature(new Rect(520, 0, 560, 2000), 2, FoldingFeature.State.FLAT);
    assertEquals(FoldingFeature.OcclusionType.FULL, flatHinge.getOcclusionType());
    assertEquals(FoldingFeature.Orientation.VERTICAL, flatHinge.getOrientation());
    assertTrue(flatHinge.isSeparating());
  }

  @Test
  public void validBoundsFiltersMatchesJetpackAdapter() {
    Rect window = new Rect(0, 0, 1080, 2200);
    assertFalse(
        WindowInfoRepositoryCallbackAdapterWrapper.isValidFoldingFeatureBounds(
            window, new Rect(0, 0, 0, 0)));
    assertFalse(
        WindowInfoRepositoryCallbackAdapterWrapper.isValidFoldingFeatureBounds(
            window, new Rect(0, 0, 1080, 2200)));
    assertFalse(
        WindowInfoRepositoryCallbackAdapterWrapper.isValidFoldingFeatureBounds(
            window, new Rect(100, 100, 200, 200)));
    assertTrue(
        WindowInfoRepositoryCallbackAdapterWrapper.isValidFoldingFeatureBounds(
            window, new Rect(0, 1100, 1080, 1100)));
    assertTrue(
        WindowInfoRepositoryCallbackAdapterWrapper.isValidFoldingFeatureBounds(
            window, new Rect(520, 0, 560, 2200)));
  }

  @Test
  public void noHardwareFoldFeaturesSkipsRegistrationAndUnregistration() {
    DirectExtensionBackend noFoldBackend = DirectExtensionBackend.noFoldFeatures();
    WindowInfoRepositoryCallbackAdapterWrapper wrapper =
        new WindowInfoRepositoryCallbackAdapterWrapper(noFoldBackend);
    Activity activity = mock(Activity.class);
    List<WindowLayoutInfo> received = new ArrayList<>();
    Consumer<WindowLayoutInfo> consumer = received::add;

    wrapper.addWindowLayoutInfoListener(activity, Runnable::run, consumer);
    wrapper.removeWindowLayoutInfoListener(consumer);

    assertTrue(received.isEmpty());
  }

  @Test
  public void directExtensionBackendRegistersTranslatesAndUnregisters() throws Exception {
    FakeWindowLayoutComponent component = new FakeWindowLayoutComponent();
    DirectExtensionBackend backend =
        new DirectExtensionBackend(
            /* noHardwareFoldFeatures= */ false,
            component,
            FakeExtConsumer.class,
            FakeWindowLayoutComponent.class.getMethod(
                "addWindowLayoutInfoListener", Context.class, FakeExtConsumer.class),
            FakeWindowLayoutComponent.class.getMethod(
                "removeWindowLayoutInfoListener", FakeExtConsumer.class),
            FakeExtWindowLayoutInfo.class.getMethod("getDisplayFeatures"),
            FakeExtFoldingFeature.class,
            FakeExtFoldingFeature.class.getMethod("getBounds"),
            FakeExtFoldingFeature.class.getMethod("getType"),
            FakeExtFoldingFeature.class.getMethod("getState"));

    WindowInfoRepositoryCallbackAdapterWrapper wrapper =
        new WindowInfoRepositoryCallbackAdapterWrapper(backend);

    Activity activity = mock(Activity.class);
    WindowManager wm = mock(WindowManager.class);
    WindowMetrics metrics = mock(WindowMetrics.class);
    when(activity.getWindowManager()).thenReturn(wm);
    when(wm.getCurrentWindowMetrics()).thenReturn(metrics);
    when(metrics.getBounds()).thenReturn(new Rect(0, 0, 1080, 2200));

    AtomicReference<WindowLayoutInfo> received = new AtomicReference<>();
    Consumer<WindowLayoutInfo> consumer = received::set;

    wrapper.addWindowLayoutInfoListener(activity, Runnable::run, consumer);
    assertEquals(1, component.registerCount);
    assertNotNull(component.registeredConsumer);

    FakeExtFoldingFeature hinge = new FakeExtFoldingFeature(new Rect(520, 0, 560, 2200), 2, 2);
    component.registeredConsumer.accept(
        new FakeExtWindowLayoutInfo(Collections.singletonList(hinge)));

    WindowLayoutInfo info = received.get();
    assertNotNull(info);
    assertEquals(1, info.getDisplayFeatures().size());
    FoldingFeature feature = (FoldingFeature) info.getDisplayFeatures().get(0);
    assertEquals(new Rect(520, 0, 560, 2200), feature.getBounds());
    assertEquals(FoldingFeature.OcclusionType.FULL, feature.getOcclusionType());
    assertEquals(FoldingFeature.State.HALF_OPENED, feature.getState());
    assertTrue(feature.isSeparating());

    wrapper.removeWindowLayoutInfoListener(consumer);
    assertEquals(1, component.unregisterCount);
    assertNull(component.registeredConsumer);
  }
}

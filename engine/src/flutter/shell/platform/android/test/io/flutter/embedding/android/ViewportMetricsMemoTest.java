// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.ArgumentMatchers.anyFloat;
import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;

import android.app.Activity;
import android.graphics.Rect;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeature;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureState;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureType;
import io.flutter.embedding.engine.renderer.FlutterRenderer.ViewportMetrics;
import java.io.File;
import java.io.FileOutputStream;
import java.util.Collections;
import java.util.concurrent.Executor;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;
import org.junit.runner.RunWith;

@RunWith(AndroidJUnit4.class)
public class ViewportMetricsMemoTest {
  @Rule public TemporaryFolder temporaryFolder = new TemporaryFolder();

  private static final Executor DIRECT_EXECUTOR = Runnable::run;

  private static ViewportMetrics sampleMetrics(int width, int height, int topPadding) {
    ViewportMetrics metrics = new ViewportMetrics();
    metrics.devicePixelRatio = 2.625f;
    metrics.width = width;
    metrics.height = height;
    metrics.viewPaddingTop = topPadding;
    metrics.viewPaddingBottom = 63;
    metrics.physicalTouchSlop = 21;
    metrics.displayCornerRadiusTopLeft = 96;
    metrics.setDisplayCutouts(
        Collections.singletonList(
            new DisplayFeature(
                new Rect(490, 0, 590, 120),
                DisplayFeatureType.CUTOUT,
                DisplayFeatureState.UNKNOWN)));
    return metrics;
  }

  @Test
  public void storeAndReloadRoundTripsMetricsAndFeatures() throws Exception {
    File file = new File(temporaryFolder.getRoot(), ViewportMetricsMemo.FILE_NAME);
    ViewportMetricsMemo writer = new ViewportMetricsMemo(file);
    ViewportMetricsMemo.Key key =
        new ViewportMetricsMemo.Key("com.example.MainActivity", 1080, 2424, 420, 0);
    ViewportMetrics stored = sampleMetrics(1080, 2424, 132);

    writer.store(key, stored, DIRECT_EXECUTOR);
    assertTrue(file.exists());

    ViewportMetricsMemo reader = new ViewportMetricsMemo(file);
    ViewportMetrics loaded = reader.lookup(key);
    assertNotNull(loaded);
    assertTrue(loaded.sameAs(stored));
    assertEquals(1, loaded.getDisplayCutouts().size());
    assertEquals(new Rect(490, 0, 590, 120), loaded.getDisplayCutouts().get(0).bounds);
  }

  @Test
  public void corruptFileIsIgnoredCleanly() throws Exception {
    File file = new File(temporaryFolder.getRoot(), ViewportMetricsMemo.FILE_NAME);
    try (FileOutputStream out = new FileOutputStream(file)) {
      out.write(new byte[] {0x01, 0x02, 0x03, 0x04, 0x05});
    }
    ViewportMetricsMemo memo = new ViewportMetricsMemo(file);
    ViewportMetricsMemo.Key key =
        new ViewportMetricsMemo.Key("com.example.MainActivity", 1080, 2424, 420, 0);
    assertNull(memo.lookup(key));
  }

  @Test
  public void evictsOldestEntryPastMaxEntries() throws Exception {
    File file = new File(temporaryFolder.getRoot(), ViewportMetricsMemo.FILE_NAME);
    ViewportMetricsMemo memo = new ViewportMetricsMemo(file);
    for (int i = 0; i < 10; i++) {
      ViewportMetricsMemo.Key key =
          new ViewportMetricsMemo.Key("com.example.Activity" + i, 1080, 2424, 420, 0);
      memo.store(key, sampleMetrics(1080, 2424, 100 + i), DIRECT_EXECUTOR);
    }

    ViewportMetricsMemo reloaded = new ViewportMetricsMemo(file);
    assertNull(
        reloaded.lookup(
            new ViewportMetricsMemo.Key("com.example.Activity0", 1080, 2424, 420, 0)));
    assertNull(
        reloaded.lookup(
            new ViewportMetricsMemo.Key("com.example.Activity1", 1080, 2424, 420, 0)));
    assertNotNull(
        reloaded.lookup(
            new ViewportMetricsMemo.Key("com.example.Activity9", 1080, 2424, 420, 0)));
  }

  @Test
  public void keyForActivityReturnsNullWhenWindowManagerIsMissing() {
    Activity mockActivity = mock(Activity.class);
    assertNull(ViewportMetricsMemo.Key.forActivity(mockActivity));
  }

  @Test
  public void rendererDeduplicatesIdenticalViewportMetrics() {
    FlutterJNI mockJni = mock(FlutterJNI.class);
    FlutterRenderer renderer = new FlutterRenderer(mockJni);
    assertFalse(renderer.hasViewportMetrics());

    ViewportMetrics first = sampleMetrics(1080, 2424, 132);
    ViewportMetrics identical = sampleMetrics(1080, 2424, 132);
    ViewportMetrics changed = sampleMetrics(1080, 2424, 140);

    renderer.setViewportMetrics(first);
    assertTrue(renderer.hasViewportMetrics());
    renderer.setViewportMetrics(identical);
    renderer.setViewportMetrics(changed);

    verify(mockJni, times(2))
        .setViewportMetrics(
            anyFloat(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            any(int[].class),
            any(int[].class),
            any(int[].class),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt());
  }

  @Test
  public void loadAsyncIsIdempotentAndSkipsExecutorAfterLoad() throws Exception {
    File file = new File(temporaryFolder.getRoot(), ViewportMetricsMemo.FILE_NAME);
    ViewportMetricsMemo writer = new ViewportMetricsMemo(file);
    ViewportMetricsMemo.Key key =
        new ViewportMetricsMemo.Key("com.example.MainActivity", 1080, 2424, 420, 0);
    writer.store(key, sampleMetrics(1080, 2424, 132), DIRECT_EXECUTOR);

    ViewportMetricsMemo reader = new ViewportMetricsMemo(file);
    int[] submitted = {0};
    Executor countingExecutor =
        r -> {
          submitted[0]++;
          r.run();
        };
    reader.loadAsync(countingExecutor);
    reader.loadAsync(countingExecutor);
    assertEquals(1, submitted[0]);
    assertNotNull(reader.lookup(key));
  }
}

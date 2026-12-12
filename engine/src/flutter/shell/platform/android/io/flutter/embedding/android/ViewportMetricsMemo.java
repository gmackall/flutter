// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import android.app.Activity;
import android.content.Context;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Rect;
import android.os.Build;
import android.view.Display;
import android.view.WindowManager;
import android.view.WindowMetrics;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import io.flutter.Build.API_LEVELS;
import io.flutter.Log;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeature;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureState;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureType;
import io.flutter.embedding.engine.renderer.FlutterRenderer.ViewportMetrics;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Remembers the viewport metrics that a {@link FlutterView} had when it first displayed Flutter UI,
 * so that they can be predicted the next time the application is launched.
 *
 * <p>Android only reports the size and the insets of a view once it lays the view out, which
 * happens after the {@code Activity} is resumed. Flutter cannot lay out its first frame without
 * them. A view is almost always laid out the same way as it was the last time the application was
 * launched on the same display in the same configuration, so the metrics it had then are a good
 * prediction. See {@link FlutterView#applyPredictedViewportMetrics}.
 *
 * <p>The metrics are stored in the application's code cache directory, which Android clears when
 * the application is updated.
 */
public final class ViewportMetricsMemo {
  private static final String TAG = "ViewportMetricsMemo";

  @VisibleForTesting static final String FILE_NAME = "flutter_viewport_metrics_memo";

  private static final int MAGIC = 0x464C564D;
  private static final int VERSION = 1;

  /** The number of hosts whose metrics are remembered. */
  private static final int MAX_ENTRIES = 8;

  /** Guards against reading a corrupt file as a huge list. */
  private static final int MAX_DISPLAY_FEATURES = 64;

  /** The conditions that remembered metrics are a prediction for. */
  static final class Key {
    @NonNull final String host;
    final int windowWidth;
    final int windowHeight;
    final int densityDpi;
    final int rotation;

    Key(@NonNull String host, int windowWidth, int windowHeight, int densityDpi, int rotation) {
      this.host = host;
      this.windowWidth = windowWidth;
      this.windowHeight = windowHeight;
      this.densityDpi = densityDpi;
      this.rotation = rotation;
    }

    /**
     * Returns the key for a {@link FlutterView} in the given {@code Activity}, or null if metrics
     * cannot be predicted on this version of Android.
     */
    @Nullable
    static Key forActivity(@NonNull Activity activity) {
      // Predicted metrics are only useful to an engine that can render before Android has created
      // the surface. See FlutterJNI#prewarmSurface.
      if (Build.VERSION.SDK_INT < API_LEVELS.API_34) {
        return null;
      }
      final WindowManager windowManager = activity.getWindowManager();
      if (windowManager == null) {
        return null;
      }
      final WindowMetrics windowMetrics = windowManager.getCurrentWindowMetrics();
      if (windowMetrics == null) {
        return null;
      }
      final Rect bounds = windowMetrics.getBounds();
      final Resources resources = activity.getResources();
      final Configuration configuration = resources != null ? resources.getConfiguration() : null;
      if (bounds == null || configuration == null) {
        return null;
      }
      int rotation = -1;
      try {
        final Display display = activity.getDisplay();
        if (display != null) {
          rotation = display.getRotation();
        }
      } catch (UnsupportedOperationException e) {
        // The activity is not associated with a display.
      }
      return new Key(
          activity.getClass().getName(),
          bounds.width(),
          bounds.height(),
          configuration.densityDpi,
          rotation);
    }

    @Override
    public boolean equals(@Nullable Object other) {
      if (!(other instanceof Key)) {
        return false;
      }
      final Key key = (Key) other;
      return host.equals(key.host)
          && windowWidth == key.windowWidth
          && windowHeight == key.windowHeight
          && densityDpi == key.densityDpi
          && rotation == key.rotation;
    }

    @Override
    public int hashCode() {
      return Objects.hash(host, windowWidth, windowHeight, densityDpi, rotation);
    }
  }

  @Nullable private static ViewportMetricsMemo instance;

  /**
   * Synchronously reads the remembered metrics from disk on a background pre-warm thread during
   * application birth so {@link #lookup(Key)} hits RAM without spawning an extra thread or
   * contending on a monitor lock during {@code Activity.onCreate}.
   */
  public static void preloadSync(@NonNull Context context) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_34) {
      return;
    }
    final ViewportMetricsMemo memo = getInstance(context);
    if (memo != null && memo.loadStarted.compareAndSet(false, true)) {
      memo.ensureLoaded();
    }
  }

  /** Returns the memo of the application, or null if no code cache directory is available. */
  @Nullable
  static synchronized ViewportMetricsMemo getInstance(@NonNull Context context) {
    if (instance == null) {
      final Context appContext =
          context.getApplicationContext() != null ? context.getApplicationContext() : context;
      final File codeCacheDir = appContext.getCodeCacheDir();
      if (codeCacheDir == null) {
        return null;
      }
      instance = new ViewportMetricsMemo(new File(codeCacheDir, FILE_NAME));
    }
    return instance;
  }

  @NonNull private final File file;

  // The most recently stored entry is last. Guarded by this.
  @NonNull private final LinkedHashMap<Key, ViewportMetrics> entries = new LinkedHashMap<>();
  // Guarded by this for writes; volatile for lock-free fast-path checks in loadAsync.
  private volatile boolean isLoaded;
  private final AtomicBoolean loadStarted = new AtomicBoolean(false);

  @VisibleForTesting
  ViewportMetricsMemo(@NonNull File file) {
    this.file = file;
  }

  /** Reads the remembered metrics from disk on the given executor. */
  void loadAsync(@NonNull Executor executor) {
    if (isLoaded || !loadStarted.compareAndSet(false, true)) {
      return;
    }
    executor.execute(this::ensureLoaded);
  }

  /**
   * Returns a copy of the metrics remembered for the given key, or null if there are none.
   *
   * <p>If the metrics are still being read from disk, this waits for that to complete.
   */
  @Nullable
  synchronized ViewportMetrics lookup(@NonNull Key key) {
    ensureLoaded();
    final ViewportMetrics metrics = entries.get(key);
    if (metrics == null) {
      return null;
    }
    final ViewportMetrics copy = new ViewportMetrics();
    copy.copyFrom(metrics);
    return copy;
  }

  /** Remembers the given metrics for the given key, and writes them to disk on the executor. */
  void store(@NonNull Key key, @NonNull ViewportMetrics metrics, @NonNull Executor executor) {
    final ViewportMetrics copy = new ViewportMetrics();
    copy.copyFrom(metrics);
    executor.execute(
        () -> {
          synchronized (ViewportMetricsMemo.this) {
            ensureLoaded();
            if (copy.sameAs(entries.get(key))) {
              return;
            }
            entries.remove(key);
            entries.put(key, copy);
            while (entries.size() > MAX_ENTRIES) {
              entries.remove(entries.keySet().iterator().next());
            }
            write();
          }
        });
  }

  private synchronized void ensureLoaded() {
    if (isLoaded) {
      return;
    }
    try {
      if (!file.exists()) {
        return;
      }
      try (DataInputStream in =
          new DataInputStream(new BufferedInputStream(new FileInputStream(file)))) {
        if (in.readInt() != MAGIC || in.readInt() != VERSION) {
          return;
        }
        final int count = in.readInt();
        if (count < 0 || count > MAX_ENTRIES) {
          return;
        }
        final Map<Key, ViewportMetrics> read = new LinkedHashMap<>();
        for (int i = 0; i < count; i++) {
          final Key key =
              new Key(in.readUTF(), in.readInt(), in.readInt(), in.readInt(), in.readInt());
          read.put(key, readMetrics(in));
        }
        entries.putAll(read);
      } catch (IOException | RuntimeException e) {
        // The file is unreadable. There is nothing to predict from until metrics are stored again.
        Log.w(TAG, "Could not read the remembered viewport metrics: " + e);
      }
    } finally {
      isLoaded = true;
    }
  }

  // Must be called while holding the lock on this.
  private void write() {
    final File temporaryFile = new File(file.getPath() + ".tmp");
    try {
      try (DataOutputStream out =
          new DataOutputStream(new BufferedOutputStream(new FileOutputStream(temporaryFile)))) {
        out.writeInt(MAGIC);
        out.writeInt(VERSION);
        out.writeInt(entries.size());
        for (Map.Entry<Key, ViewportMetrics> entry : entries.entrySet()) {
          final Key key = entry.getKey();
          out.writeUTF(key.host);
          out.writeInt(key.windowWidth);
          out.writeInt(key.windowHeight);
          out.writeInt(key.densityDpi);
          out.writeInt(key.rotation);
          writeMetrics(out, entry.getValue());
        }
      }
      if (!temporaryFile.renameTo(file)) {
        temporaryFile.delete();
      }
    } catch (IOException | RuntimeException e) {
      Log.w(TAG, "Could not write the remembered viewport metrics: " + e);
      temporaryFile.delete();
    }
  }

  private static void writeMetrics(@NonNull DataOutputStream out, @NonNull ViewportMetrics metrics)
      throws IOException {
    out.writeFloat(metrics.devicePixelRatio);
    out.writeInt(metrics.width);
    out.writeInt(metrics.height);
    out.writeInt(metrics.minWidth);
    out.writeInt(metrics.maxWidth);
    out.writeInt(metrics.minHeight);
    out.writeInt(metrics.maxHeight);
    out.writeInt(metrics.viewPaddingTop);
    out.writeInt(metrics.viewPaddingRight);
    out.writeInt(metrics.viewPaddingBottom);
    out.writeInt(metrics.viewPaddingLeft);
    out.writeInt(metrics.viewInsetTop);
    out.writeInt(metrics.viewInsetRight);
    out.writeInt(metrics.viewInsetBottom);
    out.writeInt(metrics.viewInsetLeft);
    out.writeInt(metrics.systemGestureInsetTop);
    out.writeInt(metrics.systemGestureInsetRight);
    out.writeInt(metrics.systemGestureInsetBottom);
    out.writeInt(metrics.systemGestureInsetLeft);
    out.writeInt(metrics.physicalTouchSlop);
    out.writeInt(metrics.displayCornerRadiusTopLeft);
    out.writeInt(metrics.displayCornerRadiusTopRight);
    out.writeInt(metrics.displayCornerRadiusBottomRight);
    out.writeInt(metrics.displayCornerRadiusBottomLeft);
    writeFeatures(out, metrics.getDisplayFeatures());
    writeFeatures(out, metrics.getDisplayCutouts());
  }

  @NonNull
  private static ViewportMetrics readMetrics(@NonNull DataInputStream in) throws IOException {
    final ViewportMetrics metrics = new ViewportMetrics();
    metrics.devicePixelRatio = in.readFloat();
    metrics.width = in.readInt();
    metrics.height = in.readInt();
    metrics.minWidth = in.readInt();
    metrics.maxWidth = in.readInt();
    metrics.minHeight = in.readInt();
    metrics.maxHeight = in.readInt();
    metrics.viewPaddingTop = in.readInt();
    metrics.viewPaddingRight = in.readInt();
    metrics.viewPaddingBottom = in.readInt();
    metrics.viewPaddingLeft = in.readInt();
    metrics.viewInsetTop = in.readInt();
    metrics.viewInsetRight = in.readInt();
    metrics.viewInsetBottom = in.readInt();
    metrics.viewInsetLeft = in.readInt();
    metrics.systemGestureInsetTop = in.readInt();
    metrics.systemGestureInsetRight = in.readInt();
    metrics.systemGestureInsetBottom = in.readInt();
    metrics.systemGestureInsetLeft = in.readInt();
    metrics.physicalTouchSlop = in.readInt();
    metrics.displayCornerRadiusTopLeft = in.readInt();
    metrics.displayCornerRadiusTopRight = in.readInt();
    metrics.displayCornerRadiusBottomRight = in.readInt();
    metrics.displayCornerRadiusBottomLeft = in.readInt();
    metrics.setDisplayFeatures(readFeatures(in));
    metrics.setDisplayCutouts(readFeatures(in));
    return metrics;
  }

  private static void writeFeatures(
      @NonNull DataOutputStream out, @NonNull List<DisplayFeature> features) throws IOException {
    out.writeInt(features.size());
    for (DisplayFeature feature : features) {
      out.writeInt(feature.bounds.left);
      out.writeInt(feature.bounds.top);
      out.writeInt(feature.bounds.right);
      out.writeInt(feature.bounds.bottom);
      out.writeInt(feature.type.encodedValue);
      out.writeInt(feature.state.encodedValue);
    }
  }

  @NonNull
  private static List<DisplayFeature> readFeatures(@NonNull DataInputStream in)
      throws IOException {
    final int count = in.readInt();
    if (count < 0 || count > MAX_DISPLAY_FEATURES) {
      throw new IOException("Invalid display feature count: " + count);
    }
    final List<DisplayFeature> features = new ArrayList<>(count);
    for (int i = 0; i < count; i++) {
      final Rect bounds = new Rect(in.readInt(), in.readInt(), in.readInt(), in.readInt());
      final int encodedType = in.readInt();
      final int encodedState = in.readInt();
      DisplayFeatureType type = DisplayFeatureType.UNKNOWN;
      for (DisplayFeatureType value : DisplayFeatureType.values()) {
        if (value.encodedValue == encodedType) {
          type = value;
        }
      }
      DisplayFeatureState state = DisplayFeatureState.UNKNOWN;
      for (DisplayFeatureState value : DisplayFeatureState.values()) {
        if (value.encodedValue == encodedState) {
          state = value;
        }
      }
      features.add(new DisplayFeature(bounds, type, state));
    }
    return features;
  }
}

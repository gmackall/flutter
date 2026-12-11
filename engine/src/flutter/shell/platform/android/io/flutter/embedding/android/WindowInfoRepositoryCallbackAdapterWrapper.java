// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.app.Activity;
import android.content.Context;
import android.os.Build;
import androidx.annotation.NonNull;
import androidx.core.util.Consumer;
import androidx.window.java.layout.WindowInfoTrackerCallbackAdapter;
import androidx.window.layout.WindowInfoTracker;
import androidx.window.layout.WindowLayoutInfo;
import io.flutter.FlutterInjector;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicBoolean;
import kotlinx.coroutines.Dispatchers;

/** Wraps {@link WindowInfoTrackerCallbackAdapter} in order to be able to mock it during testing. */
public class WindowInfoRepositoryCallbackAdapterWrapper {

  private static final AtomicBoolean preloadStarted = new AtomicBoolean(false);

  @NonNull final WindowInfoTrackerCallbackAdapter adapter;

  /**
   * Initializes the process-wide state of Jetpack WindowManager on a background thread.
   *
   * <p>The first {@link WindowInfoTracker} that is created in a process loads the platform's window
   * extensions, validates them reflectively, and initializes the Kotlin coroutine dispatchers that
   * deliver {@link WindowLayoutInfo}. Left to happen on demand, this runs on the main thread when a
   * {@link FlutterView} registers for window layout information, and takes several milliseconds.
   * Doing it ahead of time on a background thread leaves only the cheap per-activity work for the
   * main thread.
   *
   * <p>This is only done on Android 12L and newer, where window layout information is provided by
   * the window extensions shared library, whose initialization is thread-safe. Older devices keep
   * initializing on demand on the main thread.
   *
   * <p>Calling this more than once has no effect.
   */
  public static void preload(@NonNull Context context) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_32 || !preloadStarted.compareAndSet(false, true)) {
      return;
    }
    final Context applicationContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    FlutterInjector.instance()
        .executorService()
        .execute(
            () -> {
              try {
                // The tracker is discarded. Creating it is what initializes the window extensions
                // backend that every later tracker in this process shares.
                new WindowInfoTrackerCallbackAdapter(
                    WindowInfoTracker.Companion.getOrCreate(applicationContext));
                Dispatchers.getMain();
              } catch (Throwable throwable) {
                // Preloading is an optimization. Whatever failed here fails again, and is handled,
                // where the tracker is created for real.
              }
            });
  }

  public WindowInfoRepositoryCallbackAdapterWrapper(
      @NonNull WindowInfoTrackerCallbackAdapter adapter) {
    this.adapter = adapter;
  }

  public void addWindowLayoutInfoListener(
      @NonNull Activity activity,
      @NonNull Executor executor,
      @NonNull Consumer<WindowLayoutInfo> consumer) {
    adapter.addWindowLayoutInfoListener(activity, executor, consumer);
  }

  public void removeWindowLayoutInfoListener(@NonNull Consumer<WindowLayoutInfo> consumer) {
    adapter.removeWindowLayoutInfoListener(consumer);
  }
}

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.dart;

import android.os.Handler;
import android.os.Looper;
import androidx.annotation.NonNull;
import io.flutter.util.HandlerCompat;
import java.util.concurrent.ConcurrentLinkedQueue;

/** A BinaryMessenger.TaskQueue that posts to the platform thread (aka main thread). */
public class PlatformTaskQueue implements DartMessenger.DartMessengerTaskQueue {
  private static final int MAX_DRAIN_PER_PASS = 16;

  // Use an async handler because the default is subject to vsync synchronization and can result
  // in delays when dispatching tasks.
  @NonNull private final Handler handler = HandlerCompat.createAsyncHandler(Looper.getMainLooper());

  // Strict FIFO backing queue so FlutterJNI.ensureFrameSubmitted() can drain
  // pending pre-first-frame platform messages synchronously on the main thread
  // without losing ordering or double-executing posted Handler runnables.
  @NonNull private final ConcurrentLinkedQueue<Runnable> pendingRunnables =
      new ConcurrentLinkedQueue<>();
  @NonNull private final Runnable drainOne = this::runNextPending;
  private boolean draining = false;

  @Override
  public void dispatch(@NonNull Runnable runnable) {
    pendingRunnables.add(runnable);
    handler.post(drainOne);
  }

  private void runNextPending() {
    final Runnable next = pendingRunnables.poll();
    if (next != null) {
      next.run();
    }
  }

  /**
   * Synchronously drains up to {@link #MAX_DRAIN_PER_PASS} pending main-thread tasks in FIFO order.
   * Guarded against re-entrancy and non-main-thread callers; intended strictly for pre-first-frame
   * completion inside {@code FlutterJNI.ensureFrameSubmitted()}.
   */
  /* package */ boolean drainPendingOnMainThread() {
    if (Looper.myLooper() != Looper.getMainLooper() || draining) {
      return false;
    }
    draining = true;
    boolean ranAny = false;
    try {
      for (int i = 0; i < MAX_DRAIN_PER_PASS; i++) {
        final Runnable next = pendingRunnables.poll();
        if (next == null) {
          break;
        }
        ranAny = true;
        next.run();
      }
    } finally {
      draining = false;
    }
    return ranAny;
  }
}

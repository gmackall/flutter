// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.dart;

import android.os.Handler;
import android.os.Looper;
import android.os.Message;
import android.os.SystemClock;
import androidx.annotation.NonNull;
import androidx.annotation.VisibleForTesting;
import io.flutter.util.HandlerCompat;
import java.util.concurrent.atomic.AtomicInteger;

/** A BinaryMessenger.TaskQueue that posts to the platform thread (aka main thread). */
public class PlatformTaskQueue implements DartMessenger.DartMessengerTaskQueue {
  // Fixed uptime timestamp strictly behind postAtFrontOfQueue (0L) and strictly ahead of
  // Choreographer#doFrame (SystemClock.uptimeMillis() >> 1L), preserving FIFO order among
  // pre-first-frame platform-channel dispatches and flush kicks.
  private static final long STARTUP_DISPATCH_UPTIME_MILLIS = 1L;
  // Bounded wall-clock and dispatch-count guardrails so a headless engine (no F1) or a chatty
  // pre-F1 EventChannel cannot sort ahead of Choreographer#doFrame / input indefinitely.
  @VisibleForTesting static final long STARTUP_PRIORITY_MAX_DURATION_MS = 2000L;
  @VisibleForTesting static final int MAX_STARTUP_PRIORITIZED_DISPATCHES = 64;

  // Use an async handler because the default is subject to vsync synchronization and can result
  // in delays when dispatching tasks.
  @NonNull private final Handler handler = HandlerCompat.createAsyncHandler(Looper.getMainLooper());
  private volatile long startupPriorityDeadlineUptimeMs = 0L;
  @NonNull private final AtomicInteger startupPrioritizedDispatches = new AtomicInteger(0);

  void setPrioritizeForStartup(boolean prioritize) {
    if (prioritize) {
      if (startupPriorityDeadlineUptimeMs == 0L) {
        startupPrioritizedDispatches.set(0);
        startupPriorityDeadlineUptimeMs =
            SystemClock.uptimeMillis() + STARTUP_PRIORITY_MAX_DURATION_MS;
      }
    } else {
      startupPriorityDeadlineUptimeMs = 0L;
    }
  }

  @VisibleForTesting
  boolean isPrioritizingForStartup() {
    final long deadline = startupPriorityDeadlineUptimeMs;
    if (deadline == 0L) {
      return false;
    }
    if (SystemClock.uptimeMillis() > deadline
        || startupPrioritizedDispatches.get() >= MAX_STARTUP_PRIORITIZED_DISPATCHES) {
      startupPriorityDeadlineUptimeMs = 0L;
      return false;
    }
    return true;
  }

  private boolean consumeStartupPriorityBudget() {
    final long deadline = startupPriorityDeadlineUptimeMs;
    if (deadline == 0L) {
      return false;
    }
    if (SystemClock.uptimeMillis() > deadline
        || startupPrioritizedDispatches.incrementAndGet() > MAX_STARTUP_PRIORITIZED_DISPATCHES) {
      startupPriorityDeadlineUptimeMs = 0L;
      return false;
    }
    return true;
  }

  void dispatchAtStartupPriority(@NonNull Runnable runnable) {
    if (consumeStartupPriorityBudget()) {
      handler.sendMessageAtTime(Message.obtain(handler, runnable), STARTUP_DISPATCH_UPTIME_MILLIS);
      return;
    }
    handler.post(runnable);
  }

  @Override
  public void dispatch(@NonNull Runnable runnable) {
    if (consumeStartupPriorityBudget()) {
      handler.sendMessageAtTime(Message.obtain(handler, runnable), STARTUP_DISPATCH_UPTIME_MILLIS);
      return;
    }
    handler.post(runnable);
  }
}

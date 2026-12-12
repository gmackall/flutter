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
import java.util.ArrayDeque;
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
  private static final int MAX_DRAIN_PER_MESSAGE = 16;
  private static final long YIELD_SAFETY_TIMEOUT_MS = 50L;

  // Use an async handler because the default is subject to vsync synchronization and can result
  // in delays when dispatching tasks.
  @NonNull private final Handler handler = HandlerCompat.createAsyncHandler(Looper.getMainLooper());
  private volatile long startupPriorityDeadlineUptimeMs = 0L;
  @NonNull private final AtomicInteger startupPrioritizedDispatches = new AtomicInteger(0);
  // Sync handler used only during the narrow prewarm Frame-1 present window so non-critical
  // post-F1 platform channel messages (e.g. SystemChrome Binder IPCs) yield to ViewRootImpl's
  // sync barrier and let the first Choreographer#doFrame attach the surface first, while keeping
  // strict FIFO delivery relative to subsequent messages.
  @NonNull private final Handler syncHandler = new Handler(Looper.getMainLooper());
  private final Object queueLock = new Object();
  private final ArrayDeque<Runnable> deferredWhileYielding = new ArrayDeque<>();
  private boolean deferredFlushPosted = false;
  private boolean yieldToSyncBarrier = false;
  private final Runnable yieldSafetyTimeout = () -> setYieldToSyncBarrier(false);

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

  public void setYieldToSyncBarrier(boolean yield) {
    final boolean shouldKickAsyncDrain;
    synchronized (queueLock) {
      yieldToSyncBarrier = yield;
      shouldKickAsyncDrain = !yield && !deferredWhileYielding.isEmpty();
      if (shouldKickAsyncDrain) {
        deferredFlushPosted = true;
      }
    }
    handler.removeCallbacks(yieldSafetyTimeout);
    if (yield) {
      // Async safety fallback ensures deferred messages can never hang if a sync barrier stalls.
      handler.postDelayed(yieldSafetyTimeout, YIELD_SAFETY_TIMEOUT_MS);
    } else if (shouldKickAsyncDrain) {
      if (consumeStartupPriorityBudget()) {
        handler.sendMessageAtTime(
            Message.obtain(handler, this::flushDeferred), STARTUP_DISPATCH_UPTIME_MILLIS);
      } else {
        handler.post(this::flushDeferred);
      }
    }
  }

  private boolean enqueueIfYielding(@NonNull Runnable runnable) {
    synchronized (queueLock) {
      if (yieldToSyncBarrier || deferredFlushPosted) {
        deferredWhileYielding.addLast(runnable);
        if (!deferredFlushPosted) {
          deferredFlushPosted = true;
          if (yieldToSyncBarrier) {
            syncHandler.post(this::flushDeferred);
          } else {
            handler.post(this::flushDeferred);
          }
        }
        return true;
      }
    }
    return false;
  }

  private void flushDeferred() {
    for (int i = 0; i < MAX_DRAIN_PER_MESSAGE; i++) {
      final Runnable next;
      synchronized (queueLock) {
        next = deferredWhileYielding.pollFirst();
        if (next == null) {
          deferredFlushPosted = false;
          return;
        }
      }
      next.run();
    }
    final boolean stillYielding;
    synchronized (queueLock) {
      if (deferredWhileYielding.isEmpty()) {
        deferredFlushPosted = false;
        return;
      }
      stillYielding = yieldToSyncBarrier;
    }
    if (stillYielding) {
      syncHandler.post(this::flushDeferred);
    } else {
      handler.post(this::flushDeferred);
    }
  }

  void dispatchAtStartupPriority(@NonNull Runnable runnable) {
    if (enqueueIfYielding(runnable)) {
      return;
    }
    if (consumeStartupPriorityBudget()) {
      handler.sendMessageAtTime(Message.obtain(handler, runnable), STARTUP_DISPATCH_UPTIME_MILLIS);
      return;
    }
    handler.post(runnable);
  }

  @Override
  public void dispatch(@NonNull Runnable runnable) {
    if (enqueueIfYielding(runnable)) {
      return;
    }
    if (consumeStartupPriorityBudget()) {
      handler.sendMessageAtTime(Message.obtain(handler, runnable), STARTUP_DISPATCH_UPTIME_MILLIS);
      return;
    }
    handler.post(runnable);
  }
}

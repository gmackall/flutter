// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.loader;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;
import static org.robolectric.Shadows.shadowOf;
import static org.robolectric.shadows.ShadowLooper.shadowMainLooper;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationStartInfo;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.test.core.app.ApplicationProvider;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.FlutterInjector;
import io.flutter.embedding.android.FlutterActivity;
import io.flutter.embedding.android.FlutterEngineProvider;
import io.flutter.embedding.android.FlutterFragmentActivity;
import io.flutter.embedding.engine.FlutterEngine;
import io.flutter.embedding.engine.FlutterJNI;
import java.util.Collections;
import java.util.concurrent.AbstractExecutorService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.TimeUnit;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowActivityManager;

@RunWith(AndroidJUnit4.class)
public class FlutterStartupPrewarmerTest {
  private static final int GATE_ALLOW = 1;
  private static final int GATE_DENY = -1;
  private static final int GATE_UNKNOWN = 0;

  private Context ctx;

  public static class TestFlutterActivity extends FlutterActivity {}

  public static class TestFlutterFragmentActivity extends FlutterFragmentActivity {}

  public static class TestCustomFlutterHostActivity extends Activity
      implements FlutterEngineProvider {
    @Nullable
    @Override
    public FlutterEngine provideFlutterEngine(@NonNull Context context) {
      return null;
    }
  }

  public static class TestNativeActivity extends Activity {}

  private static ExecutorService directExecutor() {
    return new AbstractExecutorService() {
      private volatile boolean shutdown;

      @Override
      public void shutdown() {
        shutdown = true;
      }

      @Override
      public java.util.List<Runnable> shutdownNow() {
        shutdown = true;
        return java.util.Collections.emptyList();
      }

      @Override
      public boolean isShutdown() {
        return shutdown;
      }

      @Override
      public boolean isTerminated() {
        return shutdown;
      }

      @Override
      public boolean awaitTermination(long timeout, TimeUnit unit) {
        return true;
      }

      @Override
      public void execute(Runnable command) {
        command.run();
      }
    };
  }

  @Before
  public void setUp() {
    ctx = ApplicationProvider.getApplicationContext();
    FlutterInjector.reset();
    FlutterStartupPrewarmer.resetForTesting();
  }

  @After
  public void tearDown() {
    FlutterStartupPrewarmer.resetForTesting();
    FlutterInjector.reset();
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.VANILLA_ICE_CREAM)
  public void evaluateStartInfo_api35_nullOrStalePidReturnsUnknown() {
    final String proc = ctx.getPackageName();
    assertEquals(
        GATE_UNKNOWN, FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(null, 1234, proc, ctx));

    ApplicationStartInfo stale = mock(ApplicationStartInfo.class);
    when(stale.getPid()).thenReturn(9999);
    when(stale.getReason()).thenReturn(ApplicationStartInfo.START_REASON_LAUNCHER);
    assertEquals(
        GATE_UNKNOWN, FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(stale, 1234, proc, ctx));

    // Unassigned pid == 0 with STARTUP_STATE_ERROR (failed prior launch) -> GATE_UNKNOWN.
    ApplicationStartInfo failed = mock(ApplicationStartInfo.class);
    when(failed.getPid()).thenReturn(0);
    when(failed.getStartupState()).thenReturn(ApplicationStartInfo.STARTUP_STATE_ERROR);
    when(failed.getProcessName()).thenReturn(proc);
    when(failed.getReason()).thenReturn(ApplicationStartInfo.START_REASON_LAUNCHER);
    assertEquals(
        GATE_UNKNOWN, FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(failed, 1234, proc, ctx));

    // Unassigned pid == 0 for a different sibling process -> GATE_UNKNOWN.
    ApplicationStartInfo otherProc = mock(ApplicationStartInfo.class);
    when(otherProc.getPid()).thenReturn(0);
    when(otherProc.getStartupState()).thenReturn(ApplicationStartInfo.STARTUP_STATE_STARTED);
    when(otherProc.getProcessName()).thenReturn(proc + ":remote");
    when(otherProc.getReason()).thenReturn(ApplicationStartInfo.START_REASON_BROADCAST);
    assertEquals(
        GATE_UNKNOWN,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(otherProc, 1234, proc, ctx));

    // Unassigned pid == 0 with matching processName and STARTUP_STATE_STARTED (real Android 15/16
    // behavior during early attachBaseContext before AppStartInfoTracker writes pid) -> matches!
    ApplicationStartInfo unassignedNative = mock(ApplicationStartInfo.class);
    when(unassignedNative.getPid()).thenReturn(0);
    when(unassignedNative.getStartupState()).thenReturn(ApplicationStartInfo.STARTUP_STATE_STARTED);
    when(unassignedNative.getProcessName()).thenReturn(proc);
    when(unassignedNative.getReason()).thenReturn(ApplicationStartInfo.START_REASON_START_ACTIVITY);
    when(unassignedNative.getIntent()).thenReturn(new Intent(ctx, TestNativeActivity.class));
    assertEquals(
        GATE_DENY,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(unassignedNative, 1234, proc, ctx));

    ApplicationStartInfo unassignedFlutter = mock(ApplicationStartInfo.class);
    when(unassignedFlutter.getPid()).thenReturn(0);
    when(unassignedFlutter.getStartupState())
        .thenReturn(ApplicationStartInfo.STARTUP_STATE_STARTED);
    when(unassignedFlutter.getProcessName()).thenReturn(proc);
    when(unassignedFlutter.getReason())
        .thenReturn(ApplicationStartInfo.START_REASON_START_ACTIVITY);
    when(unassignedFlutter.getIntent()).thenReturn(new Intent(ctx, TestFlutterActivity.class));
    assertEquals(
        GATE_ALLOW,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(unassignedFlutter, 1234, proc, ctx));
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.VANILLA_ICE_CREAM)
  public void evaluateStartInfo_api35_deniesBackgroundReasonsAndNativeActivity() {
    final String proc = ctx.getPackageName();
    int[] deniedReasons = {
      ApplicationStartInfo.START_REASON_ALARM,
      ApplicationStartInfo.START_REASON_BACKUP,
      ApplicationStartInfo.START_REASON_BOOT_COMPLETE,
      ApplicationStartInfo.START_REASON_BROADCAST,
      ApplicationStartInfo.START_REASON_CONTENT_PROVIDER,
      ApplicationStartInfo.START_REASON_JOB,
      ApplicationStartInfo.START_REASON_OTHER,
      ApplicationStartInfo.START_REASON_PUSH,
      ApplicationStartInfo.START_REASON_SERVICE,
    };
    for (int reason : deniedReasons) {
      ApplicationStartInfo info = mock(ApplicationStartInfo.class);
      when(info.getPid()).thenReturn(42);
      when(info.getReason()).thenReturn(reason);
      assertEquals(
          "Expected DENY on API 35 for reason=" + reason,
          GATE_DENY,
          FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(info, 42, proc, ctx));
    }

    ApplicationStartInfo nativeLaunch = mock(ApplicationStartInfo.class);
    when(nativeLaunch.getPid()).thenReturn(42);
    when(nativeLaunch.getReason()).thenReturn(ApplicationStartInfo.START_REASON_START_ACTIVITY);
    when(nativeLaunch.getIntent()).thenReturn(new Intent(ctx, TestNativeActivity.class));
    assertEquals(
        GATE_DENY,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(nativeLaunch, 42, proc, ctx));
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.VANILLA_ICE_CREAM)
  public void evaluateStartInfo_api35_allowsFlutterActivitiesAndRecents() {
    final String proc = ctx.getPackageName();
    int[] allowedReasons = {
      ApplicationStartInfo.START_REASON_LAUNCHER,
      ApplicationStartInfo.START_REASON_LAUNCHER_RECENTS,
      ApplicationStartInfo.START_REASON_START_ACTIVITY,
    };
    Class<?>[] allowedClasses = {
      FlutterActivity.class,
      TestFlutterActivity.class,
      TestFlutterFragmentActivity.class,
      TestCustomFlutterHostActivity.class,
    };
    for (int reason : allowedReasons) {
      for (Class<?> cls : allowedClasses) {
        ApplicationStartInfo info = mock(ApplicationStartInfo.class);
        when(info.getPid()).thenReturn(42);
        when(info.getReason()).thenReturn(reason);
        when(info.getIntent()).thenReturn(new Intent(ctx, cls));
        assertEquals(
            "Expected ALLOW on API 35 for reason=" + reason + " cls=" + cls.getName(),
            GATE_ALLOW,
            FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(info, 42, proc, ctx));
      }
    }
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.BAKLAVA)
  public void evaluateStartInfo_api36_usesStartComponentAndFiltersAddToApp() {
    final String proc = ctx.getPackageName();
    int[] deniedComponents = {
      ApplicationStartInfo.START_COMPONENT_BROADCAST,
      ApplicationStartInfo.START_COMPONENT_CONTENT_PROVIDER,
      ApplicationStartInfo.START_COMPONENT_SERVICE,
    };
    for (int comp : deniedComponents) {
      ApplicationStartInfo info = mock(ApplicationStartInfo.class);
      when(info.getPid()).thenReturn(42);
      when(info.getStartComponent()).thenReturn(comp);
      assertEquals(
          "Expected DENY on API 36 for startComponent=" + comp,
          GATE_DENY,
          FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(info, 42, proc, ctx));
    }

    // Confirmed START_COMPONENT_ACTIVITY with FlutterActivity (even with START_REASON_PUSH from
    // notification tap launching an Activity) -> ALLOW.
    ApplicationStartInfo notifActivity = mock(ApplicationStartInfo.class);
    when(notifActivity.getPid()).thenReturn(42);
    when(notifActivity.getStartComponent())
        .thenReturn(ApplicationStartInfo.START_COMPONENT_ACTIVITY);
    when(notifActivity.getReason()).thenReturn(ApplicationStartInfo.START_REASON_PUSH);
    when(notifActivity.getIntent()).thenReturn(new Intent(ctx, TestFlutterActivity.class));
    assertEquals(
        GATE_ALLOW,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(notifActivity, 42, proc, ctx));

    // Recents launch with START_COMPONENT_OTHER and null intent -> ALLOW.
    ApplicationStartInfo recents = mock(ApplicationStartInfo.class);
    when(recents.getPid()).thenReturn(42);
    when(recents.getStartComponent()).thenReturn(ApplicationStartInfo.START_COMPONENT_OTHER);
    when(recents.getReason()).thenReturn(ApplicationStartInfo.START_REASON_LAUNCHER_RECENTS);
    when(recents.getIntent()).thenReturn(null);
    assertEquals(
        GATE_ALLOW, FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(recents, 42, proc, ctx));

    // Native-only Activity (add-to-app) with pid == 0 (unassigned) -> DENY.
    ApplicationStartInfo nativeLaunch = mock(ApplicationStartInfo.class);
    when(nativeLaunch.getPid()).thenReturn(0);
    when(nativeLaunch.getStartupState()).thenReturn(ApplicationStartInfo.STARTUP_STATE_STARTED);
    when(nativeLaunch.getProcessName()).thenReturn(proc);
    when(nativeLaunch.getStartComponent()).thenReturn(ApplicationStartInfo.START_COMPONENT_ACTIVITY);
    when(nativeLaunch.getIntent()).thenReturn(new Intent(ctx, TestNativeActivity.class));
    assertEquals(
        GATE_DENY,
        FlutterStartupPrewarmer.Api35Impl.evaluateStartInfo(nativeLaunch, 42, proc, ctx));
  }

  @Test
  public void isFlutterActivityComponent_resolvesActivityAliases() throws Exception {
    Context mockCtx = mock(Context.class);
    PackageManager mockPm = mock(PackageManager.class);
    when(mockCtx.getClassLoader()).thenReturn(getClass().getClassLoader());
    when(mockCtx.getPackageManager()).thenReturn(mockPm);

    ComponentName flutterAlias = new ComponentName("com.example.app", "com.example.FlutterAlias");
    ActivityInfo flutterTarget = new ActivityInfo();
    flutterTarget.targetActivity = TestFlutterActivity.class.getName();
    when(mockPm.getActivityInfo(flutterAlias, 0)).thenReturn(flutterTarget);
    assertTrue(FlutterStartupPrewarmer.isFlutterActivityComponent(mockCtx, flutterAlias));

    ComponentName nativeAlias = new ComponentName("com.example.app", "com.example.NativeAlias");
    ActivityInfo nativeTarget = new ActivityInfo();
    nativeTarget.targetActivity = TestNativeActivity.class.getName();
    when(mockPm.getActivityInfo(nativeAlias, 0)).thenReturn(nativeTarget);
    assertFalse(FlutterStartupPrewarmer.isFlutterActivityComponent(mockCtx, nativeAlias));
  }

  private void setCurrentProcessImportance(int importance) {
    ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
    ActivityManager.RunningAppProcessInfo info = new ActivityManager.RunningAppProcessInfo();
    info.pid = Process.myPid();
    info.importance = importance;
    shadowOf(am).setProcesses(Collections.singletonList(info));
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.UPSIDE_DOWN_CAKE)
  public void isForegroundMemoryState_requiresStrictImportanceForeground() {
    setCurrentProcessImportance(ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND);
    assertTrue(FlutterStartupPrewarmer.isForegroundMemoryState());

    int[] nonForegroundImportances = {
      ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND_SERVICE,
      ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE,
      ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE,
      ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED,
    };
    for (int importance : nonForegroundImportances) {
      setCurrentProcessImportance(importance);
      assertFalse(
          "Expected false for importance=" + importance,
          FlutterStartupPrewarmer.isForegroundMemoryState());
    }

    // PROCESS_STATE_BOUND_TOP maps to IMPORTANCE_FOREGROUND (100) with REASON_SERVICE_IN_USE (2)
    // or REASON_PROVIDER_IN_USE (1) — must be rejected so bound background services/providers
    // never pre-boot Flutter.
    ActivityManager.RunningAppProcessInfo fgOwn = new ActivityManager.RunningAppProcessInfo();
    fgOwn.importance = ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
    fgOwn.importanceReasonCode = ActivityManager.RunningAppProcessInfo.REASON_UNKNOWN;
    assertTrue(FlutterStartupPrewarmer.isForegroundProcessInfo(fgOwn));

    ActivityManager.RunningAppProcessInfo boundService =
        new ActivityManager.RunningAppProcessInfo();
    boundService.importance = ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
    boundService.importanceReasonCode =
        ActivityManager.RunningAppProcessInfo.REASON_SERVICE_IN_USE;
    assertFalse(FlutterStartupPrewarmer.isForegroundProcessInfo(boundService));

    ActivityManager.RunningAppProcessInfo boundProvider =
        new ActivityManager.RunningAppProcessInfo();
    boundProvider.importance = ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
    boundProvider.importanceReasonCode =
        ActivityManager.RunningAppProcessInfo.REASON_PROVIDER_IN_USE;
    assertFalse(FlutterStartupPrewarmer.isForegroundProcessInfo(boundProvider));
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.UPSIDE_DOWN_CAKE)
  public void runGatedPrewarm_skipsBackgroundLaunchAndAllowsLaterLazyInit() {
    setCurrentProcessImportance(ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED);

    FlutterJNI mockFlutterJNI = mock(FlutterJNI.class);
    ExecutorService executor = directExecutor();
    FlutterLoader loader = new FlutterLoader(mockFlutterJNI, executor);
    FlutterInjector.setInstance(
        new FlutterInjector.Builder()
            .setFlutterLoader(loader)
            .setExecutorService(executor)
            .build());

    FlutterStartupPrewarmer.runGatedPrewarm(ctx, executor);

    assertFalse(FlutterStartupPrewarmer.isStarted());
    assertNull(FlutterStartupPrewarmer.consumeSettingsSnapshot(ctx));
    verify(mockFlutterJNI, never()).loadLibrary(ctx);

    // Later foreground activity launch in the same process falls back cleanly to stock lazy init.
    loader.startInitialization(ctx);
    loader.ensureInitializationComplete(ctx, null);
    shadowMainLooper().idle();
    assertTrue(loader.initialized());
    verify(mockFlutterJNI, times(1)).loadLibrary(ctx);
  }

  @Test
  public void flutterLoader_preloadSyncIfUnstarted_neverDuplicatesAfterStartInitialization() {
    FlutterJNI mockFlutterJNI = mock(FlutterJNI.class);
    ExecutorService executor = directExecutor();
    FlutterLoader loader = new FlutterLoader(mockFlutterJNI, executor);

    loader.startInitialization(ctx);
    // Simulate a late worker gate passing right after startInitialization() already began.
    loader.preloadSyncIfUnstarted(ctx);
    loader.ensureInitializationComplete(ctx, null);
    shadowMainLooper().idle();

    assertTrue(loader.initialized());
    verify(mockFlutterJNI, times(1)).loadLibrary(ctx);
  }

  @Test
  public void flutterLoader_startInitialization_adoptsPreloadSyncIfUnstarted() {
    FlutterJNI mockFlutterJNI = mock(FlutterJNI.class);
    ExecutorService executor = directExecutor();
    FlutterLoader loader = new FlutterLoader(mockFlutterJNI, executor);

    loader.preloadSyncIfUnstarted(ctx);
    loader.startInitialization(ctx);
    loader.ensureInitializationComplete(ctx, null);
    shadowMainLooper().idle();

    assertTrue(loader.initialized());
    verify(mockFlutterJNI, times(1)).loadLibrary(ctx);
  }
}

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.app.Activity;
import android.content.Context;
import android.graphics.Rect;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.view.WindowManager;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import androidx.core.util.Consumer;
import androidx.window.java.layout.WindowInfoTrackerCallbackAdapter;
import androidx.window.layout.DisplayFeature;
import androidx.window.layout.FoldingFeature;
import androidx.window.layout.WindowInfoTracker;
import androidx.window.layout.WindowLayoutInfo;
import io.flutter.FlutterInjector;
import io.flutter.embedding.engine.loader.FlutterStartupPrewarmer;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Wraps window layout information tracking for {@link FlutterView} in order to be able to mock it
 * during testing and bypass Kotlin Coroutines overhead on Android 12+ where platform window
 * extensions expose a direct Java callback API.
 */
public class WindowInfoRepositoryCallbackAdapterWrapper {

  private static final int EXT_FOLDING_TYPE_FOLD = 1;
  private static final int EXT_FOLDING_TYPE_HINGE = 2;
  private static final int EXT_FOLDING_STATE_FLAT = 1;
  private static final int EXT_FOLDING_STATE_HALF_OPENED = 2;

  private static final WindowLayoutInfo EMPTY_WINDOW_LAYOUT_INFO =
      new WindowLayoutInfo(Collections.emptyList());

  private static final AtomicBoolean preloadStarted = new AtomicBoolean(false);
  private static final Object probeLock = new Object();
  private static volatile boolean directProbeDone = false;
  @Nullable private static volatile DirectExtensionBackend directBackend = null;

  @Nullable final WindowInfoTrackerCallbackAdapter adapter;
  @Nullable private final DirectExtensionBackend backend;
  @Nullable private Map<Consumer<WindowLayoutInfo>, Object> activeDirectListeners;

  /**
   * Initializes the process-wide platform window extensions backend on a background thread.
   *
   * <p>Resolving {@code WindowExtensionsProvider.getWindowExtensions().getWindowLayoutComponent()}
   * loads the platform's window extensions shared library and initializes its device-state
   * producer (which performs a synchronous Binder IPC). Doing this off-thread during startup keeps
   * it off the main thread during {@link FlutterView#onAttachedToWindow()}, without initializing
   * Kotlin Coroutines or {@code Dispatchers.Main}.
   *
   * <p>Calling this more than once has no effect.
   */
  public static void preload(@NonNull Context context) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_31
        || !FlutterStartupPrewarmer.hasHardwareHingeSensor(context)
        || !preloadStarted.compareAndSet(false, true)) {
      return;
    }
    FlutterInjector.instance()
        .executorService()
        .execute(
            () -> {
              try {
                resolveDirectBackend();
              } catch (Throwable ignored) {
                // Preloading is strictly best-effort; create() resolves cleanly on demand.
              }
            });
  }

  /**
   * Probes platform window extensions off the main thread and invokes {@code onReadyOnMainThread}
   * on the main Looper only if fold features may be present (or fallback is needed). When the
   * platform reports zero hardware fold features, skips main-thread registration work completely.
   */
  static void preloadAndThen(
      @NonNull Context context, @NonNull Runnable onReadyOnMainThread) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_31) {
      onReadyOnMainThread.run();
      return;
    }
    if (directProbeDone) {
      final DirectExtensionBackend cached = directBackend;
      if (cached == null || !cached.noHardwareFoldFeatures) {
        onReadyOnMainThread.run();
      }
      return;
    }
    preloadStarted.set(true);
    final Handler mainHandler = new Handler(Looper.getMainLooper());
    FlutterInjector.instance()
        .executorService()
        .execute(
            () -> {
              final int prevPriority = Process.getThreadPriority(Process.myTid());
              DirectExtensionBackend resolved = null;
              try {
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
                resolved = resolveDirectBackend();
              } catch (Throwable ignored) {
                resolved = null;
              } finally {
                try {
                  Process.setThreadPriority(prevPriority);
                } catch (Throwable ignored) {
                }
              }
              if (resolved == null || !resolved.noHardwareFoldFeatures) {
                mainHandler.post(onReadyOnMainThread);
              }
            });
  }

  /**
   * Creates a {@link WindowInfoRepositoryCallbackAdapterWrapper}, preferring the direct pure-Java
   * Android Window Extensions backend on API 31+ to avoid Kotlin Coroutines initialization and
   * redundant listener registration on non-foldable devices, and falling back to Jetpack {@link
   * WindowInfoTrackerCallbackAdapter} on older devices or when platform extensions are absent.
   */
  @NonNull
  static WindowInfoRepositoryCallbackAdapterWrapper create(@NonNull Context context) {
    DirectExtensionBackend resolved = resolveDirectBackend();
    if (resolved != null) {
      return new WindowInfoRepositoryCallbackAdapterWrapper(resolved);
    }
    return new WindowInfoRepositoryCallbackAdapterWrapper(
        new WindowInfoTrackerCallbackAdapter(WindowInfoTracker.Companion.getOrCreate(context)));
  }

  public WindowInfoRepositoryCallbackAdapterWrapper(
      @NonNull WindowInfoTrackerCallbackAdapter adapter) {
    this.adapter = adapter;
    this.backend = null;
  }

  @VisibleForTesting
  WindowInfoRepositoryCallbackAdapterWrapper(@NonNull DirectExtensionBackend backend) {
    this.adapter = null;
    this.backend = backend;
  }

  public void addWindowLayoutInfoListener(
      @NonNull Activity activity,
      @NonNull Executor executor,
      @NonNull Consumer<WindowLayoutInfo> consumer) {
    if (backend != null) {
      if (backend.noHardwareFoldFeatures) {
        return;
      }
      Object proxy = backend.register(activity, executor, consumer);
      if (proxy != null) {
        if (activeDirectListeners == null) {
          activeDirectListeners = new HashMap<>(2);
        }
        activeDirectListeners.put(consumer, proxy);
        return;
      }
    }
    if (adapter != null) {
      adapter.addWindowLayoutInfoListener(activity, executor, consumer);
    }
  }

  public void removeWindowLayoutInfoListener(@NonNull Consumer<WindowLayoutInfo> consumer) {
    if (backend != null) {
      if (backend.noHardwareFoldFeatures) {
        return;
      }
      if (activeDirectListeners != null) {
        Object proxy = activeDirectListeners.remove(consumer);
        if (proxy != null) {
          backend.unregister(proxy);
        }
      }
      return;
    }
    if (adapter != null) {
      adapter.removeWindowLayoutInfoListener(consumer);
    }
  }

  @Nullable
  private static DirectExtensionBackend resolveDirectBackend() {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_31) {
      return null;
    }
    if (directProbeDone) {
      return directBackend;
    }
    synchronized (probeLock) {
      if (directProbeDone) {
        return directBackend;
      }
      DirectExtensionBackend probed = null;
      try {
        probed = probePlatformWindowExtensions();
      } catch (Throwable ignored) {
        probed = null;
      }
      directBackend = probed;
      directProbeDone = true;
      return probed;
    }
  }

  @Nullable
  private static DirectExtensionBackend probePlatformWindowExtensions() throws Exception {
    Class<?> providerClass =
        Class.forName("androidx.window.extensions.WindowExtensionsProvider");
    Method getExtensions = providerClass.getDeclaredMethod("getWindowExtensions");
    Object extensions = getExtensions.invoke(null);
    if (extensions == null) {
      return null;
    }
    int vendorApiLevel =
        (Integer) extensions.getClass().getMethod("getVendorApiLevel").invoke(extensions);
    if (vendorApiLevel < 1) {
      return null;
    }
    Object component =
        extensions.getClass().getMethod("getWindowLayoutComponent").invoke(extensions);
    if (component == null) {
      return null;
    }

    // Vendor API level 6+ (Android 15+) exposes SupportedWindowFeatures.getDisplayFoldFeatures().
    // When empty, the OS guarantees this device has no physical fold/hinge features, so registering
    // a per-activity WindowLayoutInfo listener would only allocate resources and emit empty lists.
    if (vendorApiLevel >= 6) {
      try {
        Method getSupportedFeatures = component.getClass().getMethod("getSupportedWindowFeatures");
        Object supportedFeatures = getSupportedFeatures.invoke(component);
        if (supportedFeatures != null) {
          Method getFoldFeatures =
              supportedFeatures.getClass().getMethod("getDisplayFoldFeatures");
          Object foldFeatures = getFoldFeatures.invoke(supportedFeatures);
          if (foldFeatures instanceof List && ((List<?>) foldFeatures).isEmpty()) {
            return DirectExtensionBackend.noFoldFeatures();
          }
        }
      } catch (Throwable ignored) {
        // Fall through to direct listener registration if OEM implementation omits/throws here.
      }
    }

    Class<?> consumerInterface;
    Method addListenerMethod;
    Method removeListenerMethod;
    if (vendorApiLevel >= 2) {
      consumerInterface =
          Class.forName("androidx.window.extensions.core.util.function.Consumer");
      addListenerMethod =
          component
              .getClass()
              .getMethod("addWindowLayoutInfoListener", Context.class, consumerInterface);
      removeListenerMethod =
          component.getClass().getMethod("removeWindowLayoutInfoListener", consumerInterface);
    } else {
      consumerInterface = java.util.function.Consumer.class;
      addListenerMethod =
          component
              .getClass()
              .getMethod("addWindowLayoutInfoListener", Activity.class, consumerInterface);
      removeListenerMethod =
          component.getClass().getMethod("removeWindowLayoutInfoListener", consumerInterface);
    }

    Class<?> extWindowLayoutInfoClass =
        Class.forName("androidx.window.extensions.layout.WindowLayoutInfo");
    Method getDisplayFeaturesMethod = extWindowLayoutInfoClass.getMethod("getDisplayFeatures");

    Class<?> extFoldingFeatureClass =
        Class.forName("androidx.window.extensions.layout.FoldingFeature");
    Method getBoundsMethod = extFoldingFeatureClass.getMethod("getBounds");
    Method getTypeMethod = extFoldingFeatureClass.getMethod("getType");
    Method getStateMethod = extFoldingFeatureClass.getMethod("getState");

    return new DirectExtensionBackend(
        /* noHardwareFoldFeatures= */ false,
        component,
        consumerInterface,
        addListenerMethod,
        removeListenerMethod,
        getDisplayFeaturesMethod,
        extFoldingFeatureClass,
        getBoundsMethod,
        getTypeMethod,
        getStateMethod);
  }

  /**
   * Mirrors {@code androidx.window.layout.adapter.extensions.ExtensionsWindowLayoutInfoAdapter}'s
   * {@code validBounds} check to ensure identical filtering of OEM folding feature bounds.
   */
  @VisibleForTesting
  static boolean isValidFoldingFeatureBounds(@NonNull Rect windowBounds, @NonNull Rect bounds) {
    final int width = bounds.width();
    final int height = bounds.height();
    if (width == 0 && height == 0) {
      return false;
    }
    final int windowWidth = windowBounds.width();
    final int windowHeight = windowBounds.height();
    if (width != windowWidth && height != windowHeight) {
      return false;
    }
    if (width < windowWidth && height < windowHeight) {
      return false;
    }
    if (width == windowWidth && height == windowHeight) {
      return false;
    }
    return true;
  }

  @VisibleForTesting
  static final class DirectFoldingFeature implements FoldingFeature {
    private final Rect bounds;
    private final int type;
    private final State state;

    DirectFoldingFeature(@NonNull Rect bounds, int type, @NonNull State state) {
      this.bounds = new Rect(bounds);
      this.type = type;
      this.state = state;
    }

    @NonNull
    @Override
    public Rect getBounds() {
      return new Rect(bounds);
    }

    @Override
    public boolean isSeparating() {
      if (type == EXT_FOLDING_TYPE_HINGE) {
        return true;
      }
      return type == EXT_FOLDING_TYPE_FOLD && state == State.HALF_OPENED;
    }

    @NonNull
    @Override
    public OcclusionType getOcclusionType() {
      if (bounds.width() == 0 || bounds.height() == 0) {
        return OcclusionType.NONE;
      }
      return OcclusionType.FULL;
    }

    @NonNull
    @Override
    public Orientation getOrientation() {
      if (bounds.width() > bounds.height()) {
        return Orientation.HORIZONTAL;
      }
      return Orientation.VERTICAL;
    }

    @NonNull
    @Override
    public State getState() {
      return state;
    }
  }

  @VisibleForTesting
  static final class DirectExtensionBackend {
    final boolean noHardwareFoldFeatures;
    @Nullable private final Object component;
    @Nullable private final Class<?> consumerInterface;
    @Nullable private final Method addListenerMethod;
    @Nullable private final Method removeListenerMethod;
    @Nullable private final Method getDisplayFeaturesMethod;
    @Nullable private final Class<?> extFoldingFeatureClass;
    @Nullable private final Method getBoundsMethod;
    @Nullable private final Method getTypeMethod;
    @Nullable private final Method getStateMethod;

    static DirectExtensionBackend noFoldFeatures() {
      return new DirectExtensionBackend(true, null, null, null, null, null, null, null, null, null);
    }

    DirectExtensionBackend(
        boolean noHardwareFoldFeatures,
        @Nullable Object component,
        @Nullable Class<?> consumerInterface,
        @Nullable Method addListenerMethod,
        @Nullable Method removeListenerMethod,
        @Nullable Method getDisplayFeaturesMethod,
        @Nullable Class<?> extFoldingFeatureClass,
        @Nullable Method getBoundsMethod,
        @Nullable Method getTypeMethod,
        @Nullable Method getStateMethod) {
      this.noHardwareFoldFeatures = noHardwareFoldFeatures;
      this.component = component;
      this.consumerInterface = consumerInterface;
      this.addListenerMethod = addListenerMethod;
      this.removeListenerMethod = removeListenerMethod;
      this.getDisplayFeaturesMethod = getDisplayFeaturesMethod;
      this.extFoldingFeatureClass = extFoldingFeatureClass;
      this.getBoundsMethod = getBoundsMethod;
      this.getTypeMethod = getTypeMethod;
      this.getStateMethod = getStateMethod;
    }

    @Nullable
    Object register(
        @NonNull Activity activity,
        @NonNull Executor executor,
        @NonNull Consumer<WindowLayoutInfo> consumer) {
      if (component == null || consumerInterface == null || addListenerMethod == null) {
        return null;
      }
      try {
        final InvocationHandler handler =
            (proxy, method, args) -> {
              final String name = method.getName();
              if ("accept".equals(name) && args != null && args.length == 1 && args[0] != null) {
                WindowLayoutInfo translated = translateLayoutInfo(activity, args[0]);
                executor.execute(() -> consumer.accept(translated));
                return null;
              }
              if ("equals".equals(name) && args != null && args.length == 1) {
                return proxy == args[0];
              }
              if ("hashCode".equals(name)) {
                return System.identityHashCode(proxy);
              }
              if ("toString".equals(name)) {
                return "FlutterDirectWindowLayoutConsumer";
              }
              return null;
            };
        Object proxy =
            Proxy.newProxyInstance(
                consumerInterface.getClassLoader(), new Class<?>[] {consumerInterface}, handler);
        addListenerMethod.invoke(component, activity, proxy);
        return proxy;
      } catch (Throwable ignored) {
        return null;
      }
    }

    void unregister(@NonNull Object proxy) {
      if (component == null || removeListenerMethod == null) {
        return;
      }
      try {
        removeListenerMethod.invoke(component, proxy);
      } catch (Throwable ignored) {
        // Best-effort unregister on teardown.
      }
    }

    @NonNull
    WindowLayoutInfo translateLayoutInfo(
        @NonNull Activity activity, @NonNull Object extWindowLayoutInfo) {
      try {
        @SuppressWarnings("unchecked")
        List<?> extFeatures = (List<?>) getDisplayFeaturesMethod.invoke(extWindowLayoutInfo);
        if (extFeatures == null || extFeatures.isEmpty()) {
          return EMPTY_WINDOW_LAYOUT_INFO;
        }
        Rect windowBounds = computeCurrentWindowBounds(activity);
        List<DisplayFeature> translated = new ArrayList<>(extFeatures.size());
        for (Object extFeature : extFeatures) {
          if (extFeature == null || !extFoldingFeatureClass.isInstance(extFeature)) {
            continue;
          }
          Rect bounds = (Rect) getBoundsMethod.invoke(extFeature);
          int type = (Integer) getTypeMethod.invoke(extFeature);
          int extState = (Integer) getStateMethod.invoke(extFeature);
          if (bounds == null
              || (type != EXT_FOLDING_TYPE_FOLD && type != EXT_FOLDING_TYPE_HINGE)) {
            continue;
          }
          final FoldingFeature.State state;
          if (extState == EXT_FOLDING_STATE_FLAT) {
            state = FoldingFeature.State.FLAT;
          } else if (extState == EXT_FOLDING_STATE_HALF_OPENED) {
            state = FoldingFeature.State.HALF_OPENED;
          } else {
            continue;
          }
          if (windowBounds == null || isValidFoldingFeatureBounds(windowBounds, bounds)) {
            translated.add(new DirectFoldingFeature(bounds, type, state));
          }
        }
        return translated.isEmpty()
            ? EMPTY_WINDOW_LAYOUT_INFO
            : new WindowLayoutInfo(translated);
      } catch (Throwable ignored) {
        return EMPTY_WINDOW_LAYOUT_INFO;
      }
    }

    @Nullable
    private static Rect computeCurrentWindowBounds(@NonNull Activity activity) {
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_30) {
        WindowManager wm = activity.getWindowManager();
        if (wm != null) {
          return wm.getCurrentWindowMetrics().getBounds();
        }
      }
      return null;
    }
  }
}

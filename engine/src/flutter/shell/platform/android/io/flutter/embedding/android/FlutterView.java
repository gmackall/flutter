// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.Context;
import android.content.res.Configuration;
import android.database.ContentObserver;
import android.graphics.Insets;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.MessageQueue;
import android.provider.Settings;
import android.text.format.DateFormat;
import android.util.AttributeSet;
import android.util.SparseArray;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.RoundedCorner;
import android.view.Surface;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.ViewStructure;
import android.view.WindowInsets;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeProvider;
import android.view.autofill.AutofillValue;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.textservice.SpellCheckerInfo;
import android.view.textservice.TextServicesManager;
import android.widget.FrameLayout;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.VisibleForTesting;
import androidx.core.content.ContextCompat;
import androidx.core.util.Consumer;
import androidx.window.java.layout.WindowInfoTrackerCallbackAdapter;
import androidx.window.layout.DisplayFeature;
import androidx.window.layout.FoldingFeature;
import androidx.window.layout.FoldingFeature.OcclusionType;
import androidx.window.layout.FoldingFeature.State;
import androidx.window.layout.WindowInfoTracker;
import androidx.window.layout.WindowLayoutInfo;
import io.flutter.Log;
import io.flutter.embedding.engine.FlutterEngine;
import io.flutter.embedding.engine.dart.DartExecutor;
import io.flutter.embedding.engine.loader.FlutterStartupPrewarmer;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureState;
import io.flutter.embedding.engine.renderer.FlutterRenderer.DisplayFeatureType;
import io.flutter.embedding.engine.renderer.FlutterUiDisplayListener;
import io.flutter.embedding.engine.renderer.FlutterUiResizeListener;
import io.flutter.embedding.engine.renderer.RenderSurface;
import io.flutter.embedding.engine.systemchannels.SettingsChannel;
import io.flutter.plugin.common.BinaryMessenger;
import io.flutter.plugin.editing.ScribePlugin;
import io.flutter.plugin.editing.SpellCheckPlugin;
import io.flutter.plugin.editing.TextInputPlugin;
import io.flutter.plugin.localization.LocalizationPlugin;
import io.flutter.plugin.mouse.MouseCursorPlugin;
import io.flutter.plugin.platform.PlatformViewsController;
import io.flutter.util.ViewUtils;
import io.flutter.view.AccessibilityBridge;
import io.flutter.view.VsyncWaiter;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Displays a Flutter UI on an Android device.
 *
 * <p>A {@code FlutterView}'s UI is painted by a corresponding {@link
 * io.flutter.embedding.engine.FlutterEngine}.
 *
 * <p>A {@code FlutterView} can operate in 2 different {@link
 * io.flutter.embedding.android.RenderMode}s:
 *
 * <ol>
 *   <li>{@link io.flutter.embedding.android.RenderMode#surface}, which paints a Flutter UI to a
 *       {@link android.view.SurfaceView}. This mode has the best performance, but a {@code
 *       FlutterView} in this mode cannot be positioned between 2 other Android {@code View}s in the
 *       z-index, nor can it be animated/transformed. Unless the special capabilities of a {@link
 *       android.graphics.SurfaceTexture} are required, developers should strongly prefer this
 *       render mode.
 *   <li>{@link io.flutter.embedding.android.RenderMode#texture}, which paints a Flutter UI to a
 *       {@link android.graphics.SurfaceTexture}. This mode is not as performant as {@link
 *       io.flutter.embedding.android.RenderMode#surface}, but a {@code FlutterView} in this mode
 *       can be animated and transformed, as well as positioned in the z-index between 2+ other
 *       Android {@code Views}. Unless the special capabilities of a {@link
 *       android.graphics.SurfaceTexture} are required, developers should strongly prefer the {@link
 *       io.flutter.embedding.android.RenderMode#surface} render mode.
 * </ol>
 *
 * See <a
 * href="https://source.android.com/devices/graphics/arch-tv#surface_or_texture">https://source.android.com/devices/graphics/arch-tv#surface_or_texture</a>
 * for more information comparing {@link android.view.SurfaceView} and {@link
 * android.view.TextureView}.
 */
public class FlutterView extends FrameLayout
    implements MouseCursorPlugin.MouseCursorViewDelegate, KeyboardManager.ViewDelegate {
  private static final String TAG = "FlutterView";
  private static final String GBOARD_PACKAGE_NAME = "com.google.android.inputmethod.latin";

  // Maximum size allowed for a content sized view.
  @VisibleForTesting static final int CONTENT_SIZING_MAX = 2 << 12;

  // Flag to enable content sizing.
  @VisibleForTesting boolean isContentSizingEnabled = false;

  // Internal view hierarchy references.
  @Nullable private FlutterSurfaceView flutterSurfaceView;
  @Nullable private FlutterTextureView flutterTextureView;
  @Nullable private FlutterImageView flutterImageView;

  @Nullable @VisibleForTesting /* package */ RenderSurface renderSurface;
  @Nullable private RenderSurface previousRenderSurface;
  private final Set<FlutterUiDisplayListener> flutterUiDisplayListeners = new HashSet<>();
  private boolean isFlutterUiDisplayed;

  // Connections to a Flutter execution context.
  @Nullable private FlutterEngine flutterEngine;

  @NonNull
  private final Set<FlutterEngineAttachmentListener> flutterEngineAttachmentListeners =
      new HashSet<>();

  // Components that process various types of Android View input and events,
  // possibly storing intermediate state, and communicating those events to Flutter.
  //
  // These components essentially add some additional behavioral logic on top of
  // existing, stateless system channels, e.g., MouseCursorChannel, TextInputChannel, etc.
  @Nullable private MouseCursorPlugin mouseCursorPlugin;
  @Nullable private TextInputPlugin textInputPlugin;
  @Nullable private SpellCheckPlugin spellCheckPlugin;
  @Nullable private ScribePlugin scribePlugin;
  @Nullable private LocalizationPlugin localizationPlugin;
  @Nullable private KeyboardManager keyboardManager;
  @Nullable private AndroidTouchProcessor androidTouchProcessor;
  @Nullable private AccessibilityBridge accessibilityBridge;
  @Nullable private TextServicesManager textServicesManager;
  private boolean systemSettingsObserverRegistered = false;
  @Nullable private FlutterStartupPrewarmer.SettingsSnapshot deferredStartupSettings;
  @Nullable private DartExecutor.LazyChannelHandler viewLazyChannelHandler;
  @Nullable private MessageQueue.IdleHandler deferredSubsystemsIdleHandler;
  private boolean deferredSubsystemsPending = false;

  // Provides access to foldable/hinge information
  @Nullable private WindowInfoRepositoryCallbackAdapterWrapper windowInfoRepo;
  private boolean windowInfoListenerDeferred = false;
  // Directly implemented View behavior that communicates with Flutter.
  // Whether Flutter was sent predicted viewport metrics, and Android has not given this view its
  // size since. See applyPredictedViewportMetrics.
  private boolean isWaitingForSizeAfterPrediction;

  private final FlutterRenderer.ViewportMetrics viewportMetrics =
      new FlutterRenderer.ViewportMetrics();

  private final AccessibilityBridge.OnAccessibilityChangeListener onAccessibilityChangeListener =
      new AccessibilityBridge.OnAccessibilityChangeListener() {
        @Override
        public void onAccessibilityChanged(
            boolean isAccessibilityEnabled, boolean isTouchExplorationEnabled) {
          resetWillNotDraw(isAccessibilityEnabled, isTouchExplorationEnabled);
        }
      };

  private final ContentObserver systemSettingsObserver =
      new ContentObserver(new Handler(Looper.getMainLooper())) {
        @Override
        public void onChange(boolean selfChange) {
          super.onChange(selfChange);
          if (flutterEngine == null) {
            return;
          }
          Log.v(TAG, "System settings changed. Sending user settings to Flutter.");
          sendUserSettingsToFlutter();
        }

        @Override
        public boolean deliverSelfNotifications() {
          // The Flutter app may change system settings.
          return true;
        }
      };

  @VisibleForTesting
  final FlutterUiResizeListener flutterUiResizeListener =
      new FlutterUiResizeListener() {
        @Override
        public void resizeEngineView(int width, int height) {
          boolean changed = false;
          if (renderSurface != null) {
            View flutterEngineView = ((View) renderSurface);
            ViewGroup.LayoutParams surfaceParams = flutterEngineView.getLayoutParams();
            if (flutterEngineView.getHeight() != height) {
              changed = true;
              surfaceParams.height = height;
            }
            if (flutterEngineView.getWidth() != width) {
              changed = true;
              surfaceParams.width = width;
            }
            if (changed) {
              flutterEngineView.setLayoutParams(surfaceParams);
            }
          } else {
            Log.e(TAG, "Flutter engine view not set.");
          }
        }
      };

  private final FlutterUiDisplayListener flutterUiDisplayListener =
      new FlutterUiDisplayListener() {
        @Override
        public void onFlutterUiDisplayed() {
          isFlutterUiDisplayed = true;

          for (FlutterUiDisplayListener listener : flutterUiDisplayListeners) {
            listener.onFlutterUiDisplayed();
          }
          // Register deferred system/accessibility change observers on the next
          // Looper tick so their synchronous Binder IPCs run after
          // reportFullyDrawn() and ViewRootImpl.reportDrawFinished().
          new Handler(Looper.getMainLooper()).post(FlutterView.this::registerDeferredObservers);
        }

        @Override
        public void onFlutterUiNoLongerDisplayed() {
          isFlutterUiDisplayed = false;

          for (FlutterUiDisplayListener listener : flutterUiDisplayListeners) {
            listener.onFlutterUiNoLongerDisplayed();
          }
        }
      };

  private Consumer<WindowLayoutInfo> windowInfoListener;
  private int widthMode;
  private int heightMode;

  /**
   * Constructs a {@code FlutterView} programmatically, without any XML attributes.
   *
   * <p>
   *
   * <ul>
   *   <li>A {@link FlutterSurfaceView} is used to render the Flutter UI.
   *   <li>{@code transparencyMode} defaults to {@link TransparencyMode#opaque}.
   * </ul>
   *
   * {@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  public FlutterView(@NonNull Context context) {
    this(context, null, new FlutterSurfaceView(context));
  }

  /**
   * Deprecated - use {@link #FlutterView(Context, FlutterSurfaceView)} or {@link
   * #FlutterView(Context, FlutterTextureView)} or {@link #FlutterView(Context, FlutterImageView)}
   * instead.
   */
  @Deprecated
  public FlutterView(@NonNull Context context, @NonNull RenderMode renderMode) {
    super(context, null);

    if (renderMode == RenderMode.surface) {
      flutterSurfaceView = new FlutterSurfaceView(context);
      renderSurface = flutterSurfaceView;
    } else if (renderMode == RenderMode.texture) {
      flutterTextureView = new FlutterTextureView(context);
      renderSurface = flutterTextureView;
    } else {
      throw new IllegalArgumentException(
          "RenderMode not supported with this constructor: " + renderMode);
    }

    init();
  }

  /**
   * Deprecated - use {@link #FlutterView(Context, FlutterSurfaceView)} or {@link
   * #FlutterView(Context, FlutterTextureView)} instead, and configure the incoming {@code
   * FlutterSurfaceView} or {@code FlutterTextureView} for transparency as desired.
   *
   * <p>Constructs a {@code FlutterView} programmatically, without any XML attributes, uses a {@link
   * FlutterSurfaceView} to render the Flutter UI, and allows selection of a {@code
   * transparencyMode}.
   *
   * <p>{@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  @Deprecated
  public FlutterView(@NonNull Context context, @NonNull TransparencyMode transparencyMode) {
    this(
        context,
        null,
        new FlutterSurfaceView(context, transparencyMode == TransparencyMode.transparent));
  }

  /**
   * Constructs a {@code FlutterView} programmatically, without any XML attributes, uses the given
   * {@link FlutterSurfaceView} to render the Flutter UI, and allows selection of a {@code
   * transparencyMode}.
   *
   * <p>{@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  public FlutterView(@NonNull Context context, @NonNull FlutterSurfaceView flutterSurfaceView) {
    this(context, null, flutterSurfaceView);
  }

  /**
   * Constructs a {@code FlutterView} programmatically, without any XML attributes, uses the given
   * {@link FlutterTextureView} to render the Flutter UI, and allows selection of a {@code
   * transparencyMode}.
   *
   * <p>{@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  public FlutterView(@NonNull Context context, @NonNull FlutterTextureView flutterTextureView) {
    this(context, null, flutterTextureView);
  }

  /**
   * Constructs a {@code FlutterView} programmatically, without any XML attributes, uses the given
   * {@link FlutterImageView} to render the Flutter UI.
   *
   * <p>{@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  public FlutterView(@NonNull Context context, @NonNull FlutterImageView flutterImageView) {
    this(context, null, flutterImageView);
  }

  /**
   * Constructs a {@code FlutterView} in an XML-inflation-compliant manner.
   *
   * <p>{@code FlutterView} requires an {@code Activity} instead of a generic {@code Context} to be
   * compatible with {@link PlatformViewsController}.
   */
  // TODO(mattcarroll): expose renderMode in XML when build system supports R.attr
  public FlutterView(@NonNull Context context, @Nullable AttributeSet attrs) {
    this(context, attrs, new FlutterSurfaceView(context));
  }

  /**
   * Deprecated - use {@link #FlutterView(Context, FlutterSurfaceView)} or {@link
   * #FlutterView(Context, FlutterTextureView)} instead, and configure the incoming {@code
   * FlutterSurfaceView} or {@code FlutterTextureView} for transparency as desired.
   */
  @Deprecated
  public FlutterView(
      @NonNull Context context,
      @NonNull RenderMode renderMode,
      @NonNull TransparencyMode transparencyMode) {
    super(context, null);

    if (renderMode == RenderMode.surface) {
      flutterSurfaceView =
          new FlutterSurfaceView(context, transparencyMode == TransparencyMode.transparent);
      renderSurface = flutterSurfaceView;
    } else if (renderMode == RenderMode.texture) {
      flutterTextureView = new FlutterTextureView(context);
      renderSurface = flutterTextureView;
    } else {
      throw new IllegalArgumentException(
          "RenderMode not supported with this constructor: " + renderMode);
    }

    init();
  }

  private FlutterView(
      @NonNull Context context,
      @Nullable AttributeSet attrs,
      @NonNull FlutterSurfaceView flutterSurfaceView) {
    super(context, attrs);

    this.flutterSurfaceView = flutterSurfaceView;
    this.renderSurface = flutterSurfaceView;

    init();
  }

  private FlutterView(
      @NonNull Context context,
      @Nullable AttributeSet attrs,
      @NonNull FlutterTextureView flutterTextureView) {
    super(context, attrs);

    this.flutterTextureView = flutterTextureView;
    this.renderSurface = flutterTextureView;

    init();
  }

  private FlutterView(
      @NonNull Context context,
      @Nullable AttributeSet attrs,
      @NonNull FlutterImageView flutterImageView) {
    super(context, attrs);

    this.flutterImageView = flutterImageView;
    this.renderSurface = flutterImageView;

    init();
  }

  private void init() {
    Log.v(TAG, "Initializing FlutterView");

    if (flutterSurfaceView != null) {
      Log.v(TAG, "Internally using a FlutterSurfaceView.");
      addView(flutterSurfaceView);
    } else if (flutterTextureView != null) {
      Log.v(TAG, "Internally using a FlutterTextureView.");
      addView(flutterTextureView);
    } else {
      Log.v(TAG, "Internally using a FlutterImageView.");
      addView(flutterImageView);
    }

    isContentSizingEnabled = ContentSizingFlag.isEnabled(getContext());

    // This view registers for window layout information when it is attached to its window, which
    // happens during the first layout pass of that window, and that same pass creates the surface
    // that Flutter renders to. Getting the expensive, process-wide part of that out of the way on
    // a background thread now keeps it from delaying Flutter's first frame then.
    WindowInfoRepositoryCallbackAdapterWrapper.preload(getContext());

    // FlutterView needs to be focusable so that the InputMethodManager can interact with it.
    setFocusable(true);
    setFocusableInTouchMode(true);
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_26) {
      setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_YES);
    }
  }

  /**
   * Returns true if an attached {@link io.flutter.embedding.engine.FlutterEngine} has rendered at
   * least 1 frame to this {@code FlutterView}.
   *
   * <p>Returns false if no {@link io.flutter.embedding.engine.FlutterEngine} is attached.
   *
   * <p>This flag is specific to a given {@link io.flutter.embedding.engine.FlutterEngine}. The
   * following hypothetical timeline demonstrates how this flag changes over time.
   *
   * <ol>
   *   <li>{@code flutterEngineA} is attached to this {@code FlutterView}: returns false
   *   <li>{@code flutterEngineA} renders its first frame to this {@code FlutterView}: returns true
   *   <li>{@code flutterEngineA} is detached from this {@code FlutterView}: returns false
   *   <li>{@code flutterEngineB} is attached to this {@code FlutterView}: returns false
   *   <li>{@code flutterEngineB} renders its first frame to this {@code FlutterView}: returns true
   * </ol>
   */
  public boolean hasRenderedFirstFrame() {
    return isFlutterUiDisplayed;
  }

  /**
   * Returns true if Flutter's first frame is on its way to the screen and the Android framework
   * waits for it before presenting the window that contains this {@code FlutterView}.
   *
   * <p>The frame has been built and handed to the raster thread, but {@link
   * #hasRenderedFirstFrame()} is still false. Nothing on the main thread stands between the frame
   * and the screen, so the Android view hierarchy may draw in the meantime.
   *
   * <p>If Flutter has a frame scheduled but not built yet, this builds it first.
   */
  /* package */ boolean ensureFirstFrameInFlight() {
    return flutterSurfaceView != null
        && renderSurface == flutterSurfaceView
        && flutterSurfaceView.ensureFirstFrameInFlight();
  }

  /**
   * Adds the given {@code listener} to this {@code FlutterView}, to be notified upon Flutter's
   * first rendered frame.
   */
  public void addOnFirstFrameRenderedListener(@NonNull FlutterUiDisplayListener listener) {
    flutterUiDisplayListeners.add(listener);
  }

  /**
   * Removes the given {@code listener}, which was previously added with {@link
   * #addOnFirstFrameRenderedListener(FlutterUiDisplayListener)}.
   */
  public void removeOnFirstFrameRenderedListener(@NonNull FlutterUiDisplayListener listener) {
    flutterUiDisplayListeners.remove(listener);
  }

  // ------- Start: Process View configuration that Flutter cares about. ------
  /**
   * Sends relevant configuration data from Android to Flutter when the Android {@link
   * Configuration} changes.
   *
   * <p>The Android {@link Configuration} might change as a result of device orientation change,
   * device language change, device text scale factor change, etc.
   */
  @Override
  protected void onConfigurationChanged(@NonNull Configuration newConfig) {
    super.onConfigurationChanged(newConfig);
    // We've observed on Android Q that going to the background, changing
    // orientation, and bringing the app back to foreground results in a sequence
    // of detached from flutterEngine, onConfigurationChanged, followed by attach
    // to flutterEngine.
    // No-op here so that we avoid NPE; these channels will get notified once
    // the activity or fragment tell the view to attach to the Flutter engine
    // again (e.g. in onStart).
    if (flutterEngine != null) {
      Log.v(TAG, "Configuration changed. Sending locales and user settings to Flutter.");
      localizationPlugin.sendLocalesToFlutter(newConfig);
      sendUserSettingsToFlutter();

      ViewUtils.calculateMaximumDisplayMetrics(getContext(), flutterEngine);
    }
  }

  /**
   * Invoked when this {@code FlutterView} changes size, including upon initial measure.
   *
   * <p>The initial measure reports an {@code oldWidth} and {@code oldHeight} of zero.
   *
   * <p>Flutter cares about the width and height of the view that displays it on the host platform.
   * Therefore, when this method is invoked, the new width and height are communicated to Flutter as
   * the "physical size" of the view that displays Flutter's UI.
   */
  @Override
  protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
    super.onSizeChanged(width, height, oldWidth, oldHeight);
    Log.v(
        TAG,
        "Size changed. Sending Flutter new viewport metrics. FlutterView was "
            + oldWidth
            + " x "
            + oldHeight
            + ", it is now "
            + width
            + " x "
            + height);
    viewportMetrics.width = width;
    viewportMetrics.height = height;
    isWaitingForSizeAfterPrediction = false;

    if (isContentSizingEnabled && heightMode == MeasureSpec.UNSPECIFIED) {
      Log.d(TAG, "FlutterView height is set to wrap content - updating viewport metrics to max");
      viewportMetrics.minHeight = 0;
      viewportMetrics.maxHeight = CONTENT_SIZING_MAX;
    } else {
      viewportMetrics.minHeight = viewportMetrics.height;
      viewportMetrics.maxHeight = viewportMetrics.height;
    }
    if (isContentSizingEnabled && widthMode == MeasureSpec.UNSPECIFIED) {
      Log.d(TAG, "FlutterView width is set to wrap content - updating viewport metrics to max");
      viewportMetrics.minWidth = 0;
      viewportMetrics.maxWidth = CONTENT_SIZING_MAX;
    } else {
      viewportMetrics.minWidth = viewportMetrics.width;
      viewportMetrics.maxWidth = viewportMetrics.width;
    }

    sendViewportMetricsToFlutter();
  }

  @VisibleForTesting()
  protected WindowInfoRepositoryCallbackAdapterWrapper createWindowInfoRepo() {
    try {
      return WindowInfoRepositoryCallbackAdapterWrapper.create(getContext());
    } catch (NoClassDefFoundError noClassDefFoundError) {
      // Testing environment uses gn/javac, which does not work with aar files. This is why aar
      // are converted to jar files, losing resources and other android-specific files.
      // androidx.window does contain resources, which causes it to fail during testing, since the
      // class androidx.window.R is not found.
      // This method is mocked in the tests involving androidx.window, but this catch block is
      // needed for other tests, which would otherwise fail during onAttachedToWindow().
      return null;
    }
  }

  @RequiresApi(API_LEVELS.API_28)
  private void registerWindowInfoListener() {
    this.windowInfoRepo = createWindowInfoRepo();
    Activity activity = ViewUtils.getActivity(getContext());
    if (windowInfoRepo != null && activity != null) {
      // Creating windowInfoListener on-demand instead of at initialization is necessary in order to
      // prevent it from capturing the wrong instance of `this` when spying for testing.
      // See https://github.com/mockito/mockito/issues/3479
      windowInfoListener = this::setWindowInfoListenerDisplayFeatures;
      windowInfoRepo.addWindowLayoutInfoListener(
          activity, ContextCompat.getMainExecutor(getContext()), windowInfoListener);
    }
  }

  /**
   * Invoked when this is attached to the window.
   *
   * <p>We register for {@link androidx.window.layout.WindowInfoTracker} updates.
   */
  @Override
  @RequiresApi(API_LEVELS.API_28)
  protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    if (!isFlutterUiDisplayed
        && Build.VERSION.SDK_INT >= API_LEVELS.API_31
        && FlutterStartupPrewarmer.isStarted()
        && !FlutterStartupPrewarmer.hasHardwareHingeSensor(getContext())) {
      windowInfoListenerDeferred = true;
    } else {
      windowInfoListenerDeferred = false;
      registerWindowInfoListener();
    }
  }

  /**
   * Invoked when this is detached from the window.
   *
   * <p>We unregister from {@link androidx.window.layout.WindowInfoTracker} updates.
   */
  @Override
  protected void onDetachedFromWindow() {
    windowInfoListenerDeferred = false;
    if (windowInfoRepo != null && windowInfoListener != null) {
      windowInfoRepo.removeWindowLayoutInfoListener(windowInfoListener);
    }
    windowInfoListener = null;
    this.windowInfoRepo = null;
    super.onDetachedFromWindow();
  }

  /**
   * Refresh {@link androidx.window.layout.WindowInfoTracker} and {@link android.view.DisplayCutout}
   * display features. Fold, hinge and cutout areas are populated here.
   */
  @RequiresApi(API_LEVELS.API_28)
  protected void setWindowInfoListenerDisplayFeatures(WindowLayoutInfo layoutInfo) {
    List<DisplayFeature> newDisplayFeatures = layoutInfo.getDisplayFeatures();
    List<FlutterRenderer.DisplayFeature> flutterDisplayFeatures = new ArrayList<>();

    // Data from WindowInfoTracker display features. Fold and hinge areas are
    // populated here.
    for (DisplayFeature displayFeature : newDisplayFeatures) {
      Log.v(
          TAG,
          "WindowInfoTracker Display Feature reported with bounds = "
              + displayFeature.getBounds()
              + " and type = "
              + displayFeature.getClass().getSimpleName());
      if (displayFeature instanceof FoldingFeature) {
        DisplayFeatureType type;
        DisplayFeatureState state;
        final FoldingFeature feature = (FoldingFeature) displayFeature;
        if (feature.getOcclusionType() == OcclusionType.FULL) {
          type = DisplayFeatureType.HINGE;
        } else {
          type = DisplayFeatureType.FOLD;
        }
        if (feature.getState() == State.FLAT) {
          state = DisplayFeatureState.POSTURE_FLAT;
        } else if (feature.getState() == State.HALF_OPENED) {
          state = DisplayFeatureState.POSTURE_HALF_OPENED;
        } else {
          state = DisplayFeatureState.UNKNOWN;
        }
        flutterDisplayFeatures.add(
            new FlutterRenderer.DisplayFeature(displayFeature.getBounds(), type, state));
      } else {
        flutterDisplayFeatures.add(
            new FlutterRenderer.DisplayFeature(
                displayFeature.getBounds(),
                DisplayFeatureType.UNKNOWN,
                DisplayFeatureState.UNKNOWN));
      }
    }
    if (flutterDisplayFeatures.isEmpty() && viewportMetrics.getDisplayFeatures().isEmpty()) {
      return;
    }
    viewportMetrics.setDisplayFeatures(flutterDisplayFeatures);
    sendViewportMetricsToFlutter();
  }

  // TODO(garyq): Add support for notch cutout API: https://github.com/flutter/flutter/issues/56592
  // Decide if we want to zero the padding of the sides. When in Landscape orientation,
  // android may decide to place the software navigation bars on the side. When the nav
  // bar is hidden, the reported insets should be removed to prevent extra useless space
  // on the sides.
  @VisibleForTesting
  public enum ZeroSides {
    NONE,
    LEFT,
    RIGHT,
    BOTH
  }

  /**
   * This method can be run on APIs 30 and above but its intended use is for 30 and below.
   *
   * @return some ZeroSides enum
   */
  @androidx.annotation.DeprecatedSinceApi(api = API_LEVELS.API_30)
  @VisibleForTesting
  public ZeroSides calculateShouldZeroSides() {
    // We get both orientation and rotation because rotation is all 4
    // rotations relative to default rotation while orientation is portrait
    // or landscape. By combining both, we can obtain a more precise measure
    // of the rotation.
    Context context = getContext();
    int orientation = context.getResources().getConfiguration().orientation;

    if (orientation == Configuration.ORIENTATION_LANDSCAPE) {
      int rotation =
          ((DisplayManager) context.getSystemService(Context.DISPLAY_SERVICE))
              .getDisplay(Display.DEFAULT_DISPLAY)
              .getRotation();

      if (rotation == Surface.ROTATION_90) {
        return ZeroSides.RIGHT;
      } else if (rotation == Surface.ROTATION_270) {
        // In android API >= 23, the nav bar always appears on the "bottom" (USB) side.
        return ZeroSides.LEFT;
      }
      // Ambiguous orientation due to landscape left/right default. Zero both sides.
      else if (rotation == Surface.ROTATION_0 || rotation == Surface.ROTATION_180) {
        return ZeroSides.BOTH;
      }
    }
    // Square orientation deprecated in API 16, we will not check for it and return false
    // to be safe and not remove any unique padding for the devices that do use it.
    return ZeroSides.NONE;
  }

  // TODO(garyq): The keyboard detection may interact strangely with
  //   https://github.com/flutter/flutter/issues/22061

  // Uses inset heights and screen heights as a heuristic to determine if the insets should
  // be padded. When the on-screen keyboard is detected, we want to include the full inset
  // but when the inset is just the hidden nav bar, we want to provide a zero inset so the space
  // can be used.
  //
  // This method is replaced by Android API 30 (R/11) getInsets() method which can take the
  // android.view.WindowInsets.Type.ime() flag to find the keyboard inset.

  private int guessBottomKeyboardInset(WindowInsets insets) {
    int screenHeight = getRootView().getHeight();
    // Magic number due to this being a heuristic. This should be replaced, but we have not
    // found a clean way to do it yet (Sept. 2018)
    final double keyboardHeightRatioHeuristic = 0.18;
    if (insets.getSystemWindowInsetBottom() < screenHeight * keyboardHeightRatioHeuristic) {
      // Is not a keyboard, so return zero as inset.
      return 0;
    } else {
      // Is a keyboard, so return the full inset.
      return insets.getSystemWindowInsetBottom();
    }
  }

  /**
   * Invoked when Android's desired window insets change, i.e., padding.
   *
   * <p>Flutter does not use a standard {@code View} hierarchy and therefore Flutter is unaware of
   * these insets. Therefore, this method calculates the viewport metrics that Flutter should use
   * and then sends those metrics to Flutter.
   *
   * <p>This callback is not present in API &lt; 20, which means lower API devices will see the
   * wider than expected padding when the status and navigation bars are hidden.
   */
  @Override

  // The annotations to suppress "InlinedApi" and "NewApi" lints prevent lint warnings
  // caused by usage of Android Q APIs. These calls are safe because they are
  // guarded.
  @SuppressLint({"InlinedApi", "NewApi", "DeprecatedSinceApi"})
  @NonNull
  public final WindowInsets onApplyWindowInsets(@NonNull WindowInsets insets) {
    WindowInsets newInsets = super.onApplyWindowInsets(insets);

    // getSystemGestureInsets() was introduced in API 29 and immediately deprecated in 30.
    if (Build.VERSION.SDK_INT == API_LEVELS.API_29) {
      Insets systemGestureInsets = insets.getSystemGestureInsets();
      viewportMetrics.systemGestureInsetTop = systemGestureInsets.top;
      viewportMetrics.systemGestureInsetRight = systemGestureInsets.right;
      viewportMetrics.systemGestureInsetBottom = systemGestureInsets.bottom;
      viewportMetrics.systemGestureInsetLeft = systemGestureInsets.left;
    }

    boolean statusBarVisible = (SYSTEM_UI_FLAG_FULLSCREEN & getWindowSystemUiVisibility()) == 0;
    boolean navigationBarVisible =
        (SYSTEM_UI_FLAG_HIDE_NAVIGATION & getWindowSystemUiVisibility()) == 0;

    if (Build.VERSION.SDK_INT >= API_LEVELS.API_30) {
      Insets uiInsets = insets.getInsets(android.view.WindowInsets.Type.systemBars());
      viewportMetrics.viewPaddingTop = uiInsets.top;
      viewportMetrics.viewPaddingRight = uiInsets.right;
      viewportMetrics.viewPaddingBottom = uiInsets.bottom;
      viewportMetrics.viewPaddingLeft = uiInsets.left;

      Insets imeInsets = insets.getInsets(android.view.WindowInsets.Type.ime());
      viewportMetrics.viewInsetTop = imeInsets.top;
      viewportMetrics.viewInsetRight = imeInsets.right;
      viewportMetrics.viewInsetBottom = imeInsets.bottom; // Typically, only bottom is non-zero
      viewportMetrics.viewInsetLeft = imeInsets.left;

      Insets systemGestureInsets =
          insets.getInsets(android.view.WindowInsets.Type.systemGestures());
      viewportMetrics.systemGestureInsetTop = systemGestureInsets.top;
      viewportMetrics.systemGestureInsetRight = systemGestureInsets.right;
      viewportMetrics.systemGestureInsetBottom = systemGestureInsets.bottom;
      viewportMetrics.systemGestureInsetLeft = systemGestureInsets.left;

      // TODO(garyq): Expose the full rects of the display cutout.

      // Take the max of the display cutout insets and existing padding to merge them
      DisplayCutout cutout = insets.getDisplayCutout();
      if (cutout != null) {
        Insets waterfallInsets = cutout.getWaterfallInsets();
        viewportMetrics.viewPaddingTop =
            Math.max(
                Math.max(viewportMetrics.viewPaddingTop, waterfallInsets.top),
                cutout.getSafeInsetTop());
        viewportMetrics.viewPaddingRight =
            Math.max(
                Math.max(viewportMetrics.viewPaddingRight, waterfallInsets.right),
                cutout.getSafeInsetRight());
        viewportMetrics.viewPaddingBottom =
            Math.max(
                Math.max(viewportMetrics.viewPaddingBottom, waterfallInsets.bottom),
                cutout.getSafeInsetBottom());
        viewportMetrics.viewPaddingLeft =
            Math.max(
                Math.max(viewportMetrics.viewPaddingLeft, waterfallInsets.left),
                cutout.getSafeInsetLeft());
      }
    } else {
      // We zero the left and/or right sides to prevent the padding the
      // navigation bar would have caused.
      ZeroSides zeroSides = ZeroSides.NONE;
      if (!navigationBarVisible) {
        zeroSides = calculateShouldZeroSides();
      }

      // Status bar (top), navigation bar (bottom) and left/right system insets should
      // partially obscure the content (padding).
      viewportMetrics.viewPaddingTop = statusBarVisible ? insets.getSystemWindowInsetTop() : 0;
      viewportMetrics.viewPaddingRight =
          zeroSides == ZeroSides.RIGHT || zeroSides == ZeroSides.BOTH
              ? 0
              : insets.getSystemWindowInsetRight();
      viewportMetrics.viewPaddingBottom =
          navigationBarVisible && guessBottomKeyboardInset(insets) == 0
              ? insets.getSystemWindowInsetBottom()
              : 0;
      viewportMetrics.viewPaddingLeft =
          zeroSides == ZeroSides.LEFT || zeroSides == ZeroSides.BOTH
              ? 0
              : insets.getSystemWindowInsetLeft();

      // Bottom system inset (keyboard) should adjust scrollable bottom edge (inset).
      viewportMetrics.viewInsetTop = 0;
      viewportMetrics.viewInsetRight = 0;
      viewportMetrics.viewInsetBottom = guessBottomKeyboardInset(insets);
      viewportMetrics.viewInsetLeft = 0;
    }

    // Data from the DisplayCutout bounds. Cutouts for cameras and other sensors are
    // populated here. DisplayCutout was introduced in API 28.
    List<FlutterRenderer.DisplayFeature> displayCutouts = new ArrayList<>();
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_28) {
      DisplayCutout cutout = insets.getDisplayCutout();
      if (cutout != null) {
        for (Rect bounds : cutout.getBoundingRects()) {
          Log.v(TAG, "DisplayCutout area reported with bounds = " + bounds.toString());
          displayCutouts.add(
              new FlutterRenderer.DisplayFeature(
                  bounds, DisplayFeatureType.CUTOUT, DisplayFeatureState.UNKNOWN));
        }
      }
    }
    viewportMetrics.setDisplayCutouts(displayCutouts);

    // The caption bar inset is a new addition, and the APIs called to query it utilize a list of
    // bounding Rects instead of an Insets object, which is a newer API method, as compared to the
    // existing Insets-based method calls above.
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_35) {
      delegate.growViewportMetricsToCaptionBar(getContext(), viewportMetrics);
    }

    if (Build.VERSION.SDK_INT >= API_LEVELS.API_31) {
      RoundedCorner topLeft = insets.getRoundedCorner(RoundedCorner.POSITION_TOP_LEFT);
      RoundedCorner topRight = insets.getRoundedCorner(RoundedCorner.POSITION_TOP_RIGHT);
      RoundedCorner bottomRight = insets.getRoundedCorner(RoundedCorner.POSITION_BOTTOM_RIGHT);
      RoundedCorner bottomLeft = insets.getRoundedCorner(RoundedCorner.POSITION_BOTTOM_LEFT);

      viewportMetrics.displayCornerRadiusTopLeft = topLeft != null ? topLeft.getRadius() : 0;
      viewportMetrics.displayCornerRadiusTopRight = topRight != null ? topRight.getRadius() : 0;
      viewportMetrics.displayCornerRadiusBottomRight =
          bottomRight != null ? bottomRight.getRadius() : 0;
      viewportMetrics.displayCornerRadiusBottomLeft =
          bottomLeft != null ? bottomLeft.getRadius() : 0;
    }

    Log.v(
        TAG,
        "Updating window insets (onApplyWindowInsets()):\n"
            + "Status bar insets: Top: "
            + viewportMetrics.viewPaddingTop
            + ", Left: "
            + viewportMetrics.viewPaddingLeft
            + ", Right: "
            + viewportMetrics.viewPaddingRight
            + "\n"
            + "Keyboard insets: Bottom: "
            + viewportMetrics.viewInsetBottom
            + ", Left: "
            + viewportMetrics.viewInsetLeft
            + ", Right: "
            + viewportMetrics.viewInsetRight
            + "System Gesture Insets - Left: "
            + viewportMetrics.systemGestureInsetLeft
            + ", Top: "
            + viewportMetrics.systemGestureInsetTop
            + ", Right: "
            + viewportMetrics.systemGestureInsetRight
            + ", Bottom: "
            + viewportMetrics.viewInsetBottom);

    sendViewportMetricsToFlutter();
    return newInsets;
  }
  // ------- End: Process View configuration that Flutter cares about. --------

  // -------- Start: Process UI I/O that Flutter cares about. -------
  /**
   * Reports whether this {@code FlutterView} is currently acting as a text editor.
   *
   * <p>The Android framework passes this to the {@link android.view.inputmethod.InputMethodManager}
   * as the {@code IS_TEXT_EDITOR} start-input flag. Devices that set {@code
   * config_preventImeStartupUnlessTextEditor} (for example Android TV devices with the low-RAM
   * overlay) refuse to bind an IME to a focused view that does not report itself as a text editor,
   * which leaves a visible keyboard without an input session. Reporting the state of the attached
   * {@link TextInputPlugin} here matches what a native {@code EditText} reports.
   */
  @Override
  public boolean onCheckIsTextEditor() {
    return isAttachedToFlutterEngine() && textInputPlugin != null && textInputPlugin.isTextEditor();
  }

  /**
   * Creates an {@link InputConnection} to work with a {@link
   * android.view.inputmethod.InputMethodManager}.
   *
   * <p>Any {@code View} that can take focus or process text input must implement this method by
   * returning a non-null {@code InputConnection}. Flutter may render one or many focusable and
   * text-input widgets, therefore {@code FlutterView} must support an {@code InputConnection}.
   *
   * <p>The {@code InputConnection} returned from this method comes from a {@link TextInputPlugin},
   * which is owned by this {@code FlutterView}. A {@link TextInputPlugin} exists to encapsulate the
   * nuances of input communication, rather than spread that logic throughout this {@code
   * FlutterView}.
   */
  @Override
  @Nullable
  public InputConnection onCreateInputConnection(@NonNull EditorInfo outAttrs) {
    if (!isAttachedToFlutterEngine()) {
      return super.onCreateInputConnection(outAttrs);
    }

    ensureTextInputPlugin();
    ensureKeyboardManager();
    return textInputPlugin.createInputConnection(this, keyboardManager, outAttrs);
  }

  /**
   * Allows a {@code View} that is not currently the input connection target to invoke commands on
   * the {@link android.view.inputmethod.InputMethodManager}, which is otherwise disallowed.
   *
   * <p>Returns true to allow non-input-connection-targets to invoke methods on {@code
   * InputMethodManager}, or false to exclusively allow the input connection target to invoke such
   * methods.
   */
  @Override
  public boolean checkInputConnectionProxy(View view) {
    return flutterEngine != null
        ? flutterEngine.getPlatformViewsController().checkInputConnectionProxy(view)
        : super.checkInputConnectionProxy(view);
  }

  /**
   * Invoked when a hardware key is pressed or released.
   *
   * <p>This method is typically invoked in response to the press of a physical keyboard key or a
   * D-pad button. It is generally not invoked when a virtual software keyboard is used, though a
   * software keyboard may choose to invoke this method in some situations.
   *
   * <p>{@link KeyEvent}s are sent from Android to Flutter. {@link KeyboardManager} may do some
   * additional work with the given {@link KeyEvent}, e.g., combine this {@code keyCode} with the
   * previous {@code keyCode} to generate a unicode combined character.
   */
  @Override
  public boolean dispatchKeyEvent(@NonNull KeyEvent event) {
    if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) {
      // Tell Android to start tracking this event.
      getKeyDispatcherState().startTracking(event, this);
    } else if (event.getAction() == KeyEvent.ACTION_UP) {
      // Stop tracking the event.
      getKeyDispatcherState().handleUpEvent(event);
    }
    // If the key processor doesn't handle it, then send it on to the
    // superclass. The key processor will typically handle all events except
    // those where it has re-dispatched the event after receiving a reply from
    // the framework that the framework did not handle it.
    return (isAttachedToFlutterEngine() && ensureKeyboardManager().handleEvent(event))
        || super.dispatchKeyEvent(event);
  }

  /**
   * Invoked by Android when a user touch event occurs.
   *
   * <p>Flutter handles all of its own gesture detection and processing, therefore this method
   * forwards all {@link MotionEvent} data from Android to Flutter.
   */
  @Override
  public boolean onTouchEvent(@NonNull MotionEvent event) {
    if (!isAttachedToFlutterEngine()) {
      return super.onTouchEvent(event);
    }

    requestUnbufferedDispatch(event);

    return ensureAndroidTouchProcessor().onTouchEvent(event);
  }

  /**
   * Invoked by Android when a generic motion event occurs, e.g., joystick movement, mouse hover,
   * track pad touches, scroll wheel movements, etc.
   *
   * <p>Flutter handles all of its own gesture detection and processing, therefore this method
   * forwards all {@link MotionEvent} data from Android to Flutter.
   */
  @Override
  public boolean onGenericMotionEvent(@NonNull MotionEvent event) {
    boolean handled =
        isAttachedToFlutterEngine()
            && ensureAndroidTouchProcessor().onGenericMotionEvent(event, getContext());
    return handled ? true : super.onGenericMotionEvent(event);
  }

  /**
   * Invoked by Android when a hover-compliant input system causes a hover event.
   *
   * <p>An example of hover events is a stylus sitting near an Android screen. As the stylus moves
   * from outside a {@code View} to hover over a {@code View}, or move around within a {@code View},
   * or moves from over a {@code View} to outside a {@code View}, a corresponding {@link
   * MotionEvent} is reported via this method.
   *
   * <p>Hover events can be used for accessibility touch exploration and therefore are processed
   * here for accessibility purposes.
   */
  @Override
  public boolean onHoverEvent(@NonNull MotionEvent event) {
    if (!isAttachedToFlutterEngine()) {
      return super.onHoverEvent(event);
    }

    boolean handled = ensureAccessibilityBridge().onAccessibilityHoverEvent(event);
    if (!handled) {
      // TODO(ianh): Expose hover events to the platform,
      // implementing ADD, REMOVE, etc.
    }
    return handled;
  }
  // -------- End: Process UI I/O that Flutter cares about. ---------

  // -------- Start: Accessibility -------
  @Override
  @Nullable
  public AccessibilityNodeProvider getAccessibilityNodeProvider() {
    if (accessibilityBridge == null && deferredSubsystemsPending && isAttachedToFlutterEngine()) {
      AccessibilityManager am =
          (AccessibilityManager) getContext().getSystemService(Context.ACCESSIBILITY_SERVICE);
      if (am != null && am.isEnabled()) {
        ensureAccessibilityBridge();
      }
    }
    if (accessibilityBridge != null && accessibilityBridge.isAccessibilityEnabled()) {
      return accessibilityBridge;
    } else {
      // TODO(goderbauer): when a11y is off this should return a one-off snapshot of
      // the a11y
      // tree.
      return null;
    }
  }

  /**
   * Prior to Android Q, it's impossible to add real views as descendants of virtual nodes. This
   * breaks accessibility when an Android view is embedded in a Flutter app.
   *
   * <p>This method overrides a hidden method in {@code ViewGroup} to workaround this limitation.
   * This solution is derivated from Jetpack Compose, and can be found in the Android source code as
   * well.
   *
   * <p>This workaround finds the descendant {@code View} that matches the provided accessibility
   * id.
   *
   * @param accessibilityId The view accessibility id.
   * @return The view matching the accessibility id if any.
   */
  @SuppressLint("SoonBlockedPrivateApi")
  @Nullable
  public View findViewByAccessibilityIdTraversal(int accessibilityId) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_29) {
      return findViewByAccessibilityIdRootedAtCurrentView(accessibilityId, this);
    }
    // Android Q or later doesn't call this method.
    //
    // However, since this is implementation detail, a future version of Android might call
    // this method again, fallback to calling the This member is not intended for public use, and is
    // only visible for testing. method as expected by ViewGroup.
    Method findViewByAccessibilityIdTraversalMethod;
    try {
      findViewByAccessibilityIdTraversalMethod =
          View.class.getDeclaredMethod("findViewByAccessibilityIdTraversal", int.class);
    } catch (NoSuchMethodException exception) {
      return null;
    }
    findViewByAccessibilityIdTraversalMethod.setAccessible(true);
    try {
      return (View) findViewByAccessibilityIdTraversalMethod.invoke(this, accessibilityId);
    } catch (IllegalAccessException | InvocationTargetException ignored) {
      return null;
    }
  }

  /**
   * Finds the descendant view that matches the provided accessibility id.
   *
   * @param accessibilityId The view accessibility id.
   * @param currentView The root view.
   * @return A descendant of currentView or currentView itself.
   */
  @SuppressLint("DiscouragedPrivateApi")
  private View findViewByAccessibilityIdRootedAtCurrentView(int accessibilityId, View currentView) {
    Method getAccessibilityViewIdMethod;
    try {
      getAccessibilityViewIdMethod = View.class.getDeclaredMethod("getAccessibilityViewId");
    } catch (NoSuchMethodException exception) {
      return null;
    }
    getAccessibilityViewIdMethod.setAccessible(true);
    try {
      if (getAccessibilityViewIdMethod.invoke(currentView).equals(accessibilityId)) {
        return currentView;
      }
    } catch (IllegalAccessException | InvocationTargetException ignored) {
      return null;
    }
    if (currentView instanceof ViewGroup) {
      for (int i = 0; i < ((ViewGroup) currentView).getChildCount(); i++) {
        View view =
            findViewByAccessibilityIdRootedAtCurrentView(
                accessibilityId, ((ViewGroup) currentView).getChildAt(i));
        if (view != null) {
          return view;
        }
      }
    }
    return null;
  }

  // TODO(mattcarroll): Confer with Ian as to why we need this method. Delete if possible, otherwise
  // add comments.
  private void resetWillNotDraw(boolean isAccessibilityEnabled, boolean isTouchExplorationEnabled) {
    if (!flutterEngine.getRenderer().isSoftwareRenderingEnabled()) {
      setWillNotDraw(!(isAccessibilityEnabled || isTouchExplorationEnabled));
    } else {
      setWillNotDraw(false);
    }
  }
  // -------- End: Accessibility ---------

  // -------- Start: Mouse -------
  @Override
  @NonNull
  public PointerIcon getSystemPointerIcon(int type) {
    return PointerIcon.getSystemIcon(getContext(), type);
  }
  // -------- End: Mouse ---------

  // -------- Start: Keyboard -------

  @Override
  public BinaryMessenger getBinaryMessenger() {
    return flutterEngine.getDartExecutor();
  }

  @Override
  public boolean onTextInputKeyEvent(@NonNull KeyEvent keyEvent) {
    return isAttachedToFlutterEngine() && ensureTextInputPlugin().handleKeyEvent(keyEvent);
  }

  @Override
  public void redispatch(@NonNull KeyEvent keyEvent) {
    getRootView().dispatchKeyEvent(keyEvent);
  }

  // -------- End: Keyboard -------

  /**
   * Connects this {@code FlutterView} to the given {@link
   * io.flutter.embedding.engine.FlutterEngine}.
   *
   * <p>This {@code FlutterView} will begin rendering the UI painted by the given {@link
   * FlutterEngine}. This {@code FlutterView} will also begin forwarding interaction events from
   * this {@code FlutterView} to the given {@link io.flutter.embedding.engine.FlutterEngine}, e.g.,
   * user touch events, accessibility events, keyboard events, and others.
   *
   * <p>See {@link #detachFromFlutterEngine()} for information on how to detach from a {@link
   * FlutterEngine}.
   */
  public void attachToFlutterEngine(@NonNull FlutterEngine flutterEngine) {
    Log.v(TAG, "Attaching to a FlutterEngine: " + flutterEngine);
    if (isAttachedToFlutterEngine()) {
      if (flutterEngine == this.flutterEngine) {
        // We are already attached to this FlutterEngine
        Log.v(TAG, "Already attached to this engine. Doing nothing.");
        return;
      }

      // Detach from a previous FlutterEngine so we can attach to this new one.
      Log.v(
          TAG,
          "Currently attached to a different engine. Detaching and then attaching"
              + " to new engine.");
      detachFromFlutterEngine();
    }

    this.flutterEngine = flutterEngine;

    // Instruct our FlutterRenderer that we are now its designated RenderSurface.
    FlutterRenderer flutterRenderer = this.flutterEngine.getRenderer();
    isFlutterUiDisplayed = flutterRenderer.isDisplayingFlutterUi();
    renderSurface.attachToRenderer(flutterRenderer);
    flutterRenderer.addIsDisplayingFlutterUiListener(flutterUiDisplayListener);
    if (isContentSizingEnabled) {
      flutterRenderer.addResizingFlutterUiListener(flutterUiResizeListener);
    }

    // Initialize various components that know how to process Android View I/O
    // in a way that Flutter understands.
    final FlutterStartupPrewarmer.SettingsSnapshot startupSettings =
        FlutterStartupPrewarmer.consumeSettingsSnapshot(getContext());

    localizationPlugin = this.flutterEngine.getLocalizationPlugin();

    if (startupSettings != null && !isFlutterUiDisplayed) {
      // Cold-start fast path: defer non-first-frame View I/O plugins until first incoming Dart
      // channel message, first Android View event, or post-first-frame main-thread idle.
      deferredStartupSettings = startupSettings;
      deferredSubsystemsPending = true;
      textServicesManager = null;

      viewLazyChannelHandler =
          channel -> {
            if (!isAttachedToFlutterEngine()) {
              return;
            }
            switch (channel) {
              case "flutter/mousecursor":
                ensureMouseCursorPlugin();
                break;
              case "flutter/textinput":
                ensureTextInputPlugin();
                break;
              case "flutter/scribe":
                ensureScribePlugin();
                break;
              case "flutter/spellcheck":
                ensureSpellCheckPlugin();
                break;
              case "flutter/keyboard":
              case "flutter/keyevent":
                ensureKeyboardManager();
                break;
              case "flutter/accessibility":
                ensureAccessibilityBridge();
                break;
              default:
                break;
            }
          };
      if (this.flutterEngine.getDartExecutor() != null) {
        this.flutterEngine.getDartExecutor().addLazyChannelHandler(viewLazyChannelHandler);
      }

      if (startupSettings.accessibilityEnabled || startupSettings.touchExplorationEnabled) {
        ensureAccessibilityBridge();
      } else {
        this.flutterEngine.setInitialAccessibilityDisabled(
            computeInitialAccessibilityFeatureFlags(startupSettings));
        resetWillNotDraw(false, false);
      }

      this.flutterEngine
          .getPlatformViewsController()
          .attachToFlutterRenderer(this.flutterEngine.getRenderer());
      this.flutterEngine
          .getPlatformViewsController2()
          .attachToFlutterRenderer(this.flutterEngine.getRenderer());
    } else {
      deferredStartupSettings = null;
      deferredSubsystemsPending = false;
      mouseCursorPlugin = new MouseCursorPlugin(this, this.flutterEngine.getMouseCursorChannel());

      textInputPlugin =
          new TextInputPlugin(
              this,
              this.flutterEngine.getTextInputChannel(),
              this.flutterEngine.getScribeChannel(),
              this.flutterEngine
                  .getPlatformViewsController(), // TODO(gmackall): this can be changed to take a
              // pvc delegator.
              this.flutterEngine.getPlatformViewsController2());

      if (startupSettings != null) {
        textServicesManager = null;
        spellCheckPlugin =
            new SpellCheckPlugin(getContext(), this.flutterEngine.getSpellCheckChannel());
      } else {
        try {
          textServicesManager =
              (TextServicesManager)
                  getContext().getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE);
          spellCheckPlugin =
              new SpellCheckPlugin(textServicesManager, this.flutterEngine.getSpellCheckChannel());
        } catch (Exception e) {
          Log.e(TAG, "TextServicesManager not supported by device, spell check disabled.");
        }
      }

      scribePlugin =
          new ScribePlugin(this, textInputPlugin, this.flutterEngine.getScribeChannel());

      keyboardManager = new KeyboardManager(this);
      androidTouchProcessor =
          new AndroidTouchProcessor(this.flutterEngine.getRenderer(), /*trackMotionEvents=*/ false);

      accessibilityBridge =
          new AccessibilityBridge(
              this,
              flutterEngine.getAccessibilityChannel(),
              (AccessibilityManager) getContext().getSystemService(Context.ACCESSIBILITY_SERVICE),
              getContext().getContentResolver(),
              flutterEngine.getPlatformViewsControllerDelegator(),
              startupSettings);
      accessibilityBridge.setOnAccessibilityChangeListener(onAccessibilityChangeListener);
      resetWillNotDraw(
          accessibilityBridge.isAccessibilityEnabled(),
          accessibilityBridge.isTouchExplorationEnabled());

      // Connect AccessibilityBridge to the PlatformViewsController within the FlutterEngine.
      // This allows platform Views to hook into Flutter's overall accessibility system.
      this.flutterEngine.getPlatformViewsController().attachAccessibilityBridge(accessibilityBridge);
      this.flutterEngine
          .getPlatformViewsController()
          .attachToFlutterRenderer(this.flutterEngine.getRenderer());

      this.flutterEngine
          .getPlatformViewsController2()
          .attachAccessibilityBridge(accessibilityBridge);
      this.flutterEngine
          .getPlatformViewsController2()
          .attachToFlutterRenderer(this.flutterEngine.getRenderer());

      // Inform the Android framework that it should retrieve a new InputConnection
      // now that an engine is attached. When this view is not yet attached to a window
      // (cold start), skip the redundant InputMethodManager lookup and restartInput IPC;
      // Android initiates input connection setup when the view gains window focus.
      if (isAttachedToWindow() || startupSettings == null) {
        textInputPlugin.getInputMethodManager().restartInput(this);
      }
    }

    // Push View and Context related information from Android to Flutter.
    sendUserSettingsToFlutter(startupSettings);
    if (startupSettings == null || isFlutterUiDisplayed) {
      registerSystemSettingsObservers();
    }

    sendViewportMetricsToFlutter();

    flutterEngine.getPlatformViewsController().attachToView(this);
    flutterEngine.getPlatformViewsController2().attachToView(this);

    // Notify engine attachment listeners of the attachment.
    for (FlutterEngineAttachmentListener listener : flutterEngineAttachmentListeners) {
      listener.onFlutterEngineAttachedToFlutterView(flutterEngine);
    }

    // If the first frame has already been rendered, notify all first frame listeners.
    // Do this after all other initialization so that listeners don't inadvertently interact
    // with a FlutterView that is only partially attached to a FlutterEngine.
    if (isFlutterUiDisplayed) {
      flutterUiDisplayListener.onFlutterUiDisplayed();
    }
  }

  /**
   * Disconnects this {@code FlutterView} from a previously attached {@link
   * io.flutter.embedding.engine.FlutterEngine}.
   *
   * <p>This {@code FlutterView} will clear its UI and stop forwarding all events to the
   * previously-attached {@link io.flutter.embedding.engine.FlutterEngine}. This includes touch
   * events, accessibility events, keyboard events, and others.
   *
   * <p>See {@link #attachToFlutterEngine(FlutterEngine)} for information on how to attach a {@link
   * FlutterEngine}.
   */
  public void detachFromFlutterEngine() {
    Log.v(TAG, "Detaching from a FlutterEngine: " + flutterEngine);
    if (!isAttachedToFlutterEngine()) {
      Log.v(TAG, "FlutterView not attached to an engine. Not detaching.");
      return;
    }

    isWaitingForSizeAfterPrediction = false;

    // Notify engine attachment listeners of the detachment.
    for (FlutterEngineAttachmentListener listener : flutterEngineAttachmentListeners) {
      listener.onFlutterEngineDetachedFromFlutterView();
    }

    if (systemSettingsObserverRegistered) {
      getContext().getContentResolver().unregisterContentObserver(systemSettingsObserver);
      systemSettingsObserverRegistered = false;
    }

    flutterEngine.getPlatformViewsController().detachFromView();
    flutterEngine.getPlatformViewsController2().detachFromView();

    // Disconnect the FlutterEngine's PlatformViewsController from the AccessibilityBridge.
    flutterEngine.getPlatformViewsController().detachAccessibilityBridge();
    flutterEngine.getPlatformViewsController2().detachAccessibilityBridge();

    if (deferredSubsystemsIdleHandler != null) {
      Looper.myQueue().removeIdleHandler(deferredSubsystemsIdleHandler);
      deferredSubsystemsIdleHandler = null;
    }
    if (viewLazyChannelHandler != null && flutterEngine.getDartExecutor() != null) {
      flutterEngine.getDartExecutor().removeLazyChannelHandler(viewLazyChannelHandler);
      viewLazyChannelHandler = null;
    }
    deferredSubsystemsPending = false;
    deferredStartupSettings = null;

    // Disconnect and clean up the AccessibilityBridge.
    if (accessibilityBridge != null) {
      accessibilityBridge.release();
      accessibilityBridge = null;
    }

    // Inform the Android framework that it should retrieve a new InputConnection
    // now that the engine is detached. The new InputConnection will be null, which
    // signifies that this View does not process input (until a new engine is attached).
    // TODO(mattcarroll): once this is proven to work, move this line ot TextInputPlugin
    if (textInputPlugin != null) {
      if (textInputPlugin.isInputMethodManagerInitialized() || isAttachedToWindow()) {
        textInputPlugin.getInputMethodManager().restartInput(this);
      }
      textInputPlugin.destroy();
      textInputPlugin = null;
    }
    if (keyboardManager != null) {
      keyboardManager.destroy();
      keyboardManager = null;
    }
    if (spellCheckPlugin != null) {
      spellCheckPlugin.destroy();
      spellCheckPlugin = null;
    }
    if (mouseCursorPlugin != null) {
      mouseCursorPlugin.destroy();
      mouseCursorPlugin = null;
    }
    scribePlugin = null;
    androidTouchProcessor = null;

    // Instruct our FlutterRenderer that we are no longer interested in being its RenderSurface.
    FlutterRenderer flutterRenderer = flutterEngine.getRenderer();
    isFlutterUiDisplayed = false;
    flutterRenderer.removeIsDisplayingFlutterUiListener(flutterUiDisplayListener);
    if (isContentSizingEnabled) {
      flutterRenderer.removeResizingFlutterUiListener(flutterUiResizeListener);
    }
    flutterRenderer.stopRenderingToSurface();
    flutterRenderer.setSemanticsEnabled(false);

    // Revert the image view to previous surface
    if (previousRenderSurface != null && renderSurface == flutterImageView) {
      renderSurface = previousRenderSurface;
    }
    renderSurface.detachFromRenderer();

    releaseImageView();

    previousRenderSurface = null;
    flutterEngine = null;
  }

  private void releaseImageView() {
    if (flutterImageView != null) {
      flutterImageView.closeImageReader();
      // Remove the FlutterImageView that was previously added by {@code convertToImageView} to
      // avoid leaks when this FlutterView is reused later in the scenario where multiple
      // FlutterActivity/FlutterFragment share one engine.
      removeView(flutterImageView);
      flutterImageView = null;
    }
  }

  @VisibleForTesting
  @NonNull
  public FlutterImageView createImageView() {
    return new FlutterImageView(
        getContext(), getWidth(), getHeight(), FlutterImageView.SurfaceKind.background);
  }

  @VisibleForTesting
  public FlutterImageView getCurrentImageSurface() {
    return flutterImageView;
  }

  /**
   * Converts the current render surface to a {@link FlutterImageView} if it's not one already.
   * Otherwise, it resizes the {@link FlutterImageView} based on the current view size.
   */
  public void convertToImageView() {
    renderSurface.pause();

    if (flutterImageView == null) {
      flutterImageView = createImageView();
      addView(flutterImageView);
    } else {
      flutterImageView.resizeIfNeeded(getWidth(), getHeight());
    }

    previousRenderSurface = renderSurface;
    renderSurface = flutterImageView;
    if (flutterEngine != null) {
      renderSurface.attachToRenderer(flutterEngine.getRenderer());
    }
  }

  /**
   * If the surface is rendered by a {@link FlutterImageView}, then calling this method will stop
   * rendering to a {@link FlutterImageView}, and render on the previous surface instead.
   *
   * @param onDone a callback called when Flutter UI is rendered on the previous surface. Use this
   *     callback to perform cleanups. For example, destroy overlay surfaces.
   */
  public void revertImageView(@NonNull Runnable onDone) {
    if (flutterImageView == null) {
      Log.v(TAG, "Tried to revert the image view, but no image view is used.");
      return;
    }
    if (previousRenderSurface == null) {
      Log.v(TAG, "Tried to revert the image view, but no previous surface was used.");
      return;
    }

    renderSurface = previousRenderSurface;
    previousRenderSurface = null;

    final FlutterRenderer renderer = flutterEngine.getRenderer();

    if (flutterEngine == null || renderer == null) {
      flutterImageView.detachFromRenderer();
      releaseImageView();
      onDone.run();
      return;
    }
    // Resume rendering to the previous surface.
    // This surface is typically `FlutterSurfaceView` or `FlutterTextureView`.
    renderSurface.resume();

    // Install a Flutter UI listener to wait until the first frame is rendered
    // in the new surface to call the `onDone` callback.
    renderer.addIsDisplayingFlutterUiListener(
        new FlutterUiDisplayListener() {
          @Override
          public void onFlutterUiDisplayed() {
            renderer.removeIsDisplayingFlutterUiListener(this);
            onDone.run();
            if (!(renderSurface instanceof FlutterImageView) && flutterImageView != null) {
              flutterImageView.detachFromRenderer();
              releaseImageView();
            }
          }

          @Override
          public void onFlutterUiNoLongerDisplayed() {
            // no-op
          }
        });
  }

  public void attachOverlaySurfaceToRender(@NonNull FlutterImageView view) {
    if (flutterEngine != null) {
      view.attachToRenderer(flutterEngine.getRenderer());
    }
  }

  public boolean acquireLatestImageViewFrame() {
    if (flutterImageView != null) {
      return flutterImageView.acquireLatestImage();
    }
    return false;
  }

  /**
   * Returns true if this {@code FlutterView} is currently attached to a {@link
   * io.flutter.embedding.engine.FlutterEngine}.
   */
  @VisibleForTesting
  public boolean isAttachedToFlutterEngine() {
    return flutterEngine != null
        && flutterEngine.getRenderer() == renderSurface.getAttachedRenderer();
  }

  /**
   * Returns the {@link io.flutter.embedding.engine.FlutterEngine} to which this {@code FlutterView}
   * is currently attached, or null if this {@code FlutterView} is not currently attached to a
   * {@link io.flutter.embedding.engine.FlutterEngine}.
   */
  @VisibleForTesting
  @Nullable
  public FlutterEngine getAttachedFlutterEngine() {
    return flutterEngine;
  }

  /**
   * Adds a {@link FlutterEngineAttachmentListener}, which is notified whenever this {@code
   * FlutterView} attached to/detaches from a {@link io.flutter.embedding.engine.FlutterEngine}.
   */
  @VisibleForTesting
  public void addFlutterEngineAttachmentListener(
      @NonNull FlutterEngineAttachmentListener listener) {
    flutterEngineAttachmentListeners.add(listener);
  }

  /**
   * Removes a {@link FlutterEngineAttachmentListener} that was previously added with {@link
   * #addFlutterEngineAttachmentListener(FlutterEngineAttachmentListener)}.
   */
  @VisibleForTesting
  public void removeFlutterEngineAttachmentListener(
      @NonNull FlutterEngineAttachmentListener listener) {
    flutterEngineAttachmentListeners.remove(listener);
  }

  private void registerSystemSettingsObservers() {
    if (systemSettingsObserverRegistered) {
      return;
    }
    systemSettingsObserverRegistered = true;
    getContext()
        .getContentResolver()
        .registerContentObserver(
            Settings.System.getUriFor(Settings.System.TEXT_SHOW_PASSWORD),
            false,
            systemSettingsObserver);
    getContext()
        .getContentResolver()
        .registerContentObserver(
            Settings.System.getUriFor(Settings.System.TIME_12_24), false, systemSettingsObserver);
  }

  private int computeInitialAccessibilityFeatureFlags(
      @NonNull FlutterStartupPrewarmer.SettingsSnapshot startupSettings) {
    // Matches AccessibilityBridge.AccessibilityFeature bit values:
    // INVERT_COLORS (1 << 1), DISABLE_ANIMATIONS (1 << 2), BOLD_TEXT (1 << 3),
    // HIGH_CONTRAST (1 << 5), NO_ANNOUNCE (1 << 7).
    int flags = 1 << 7; // NO_ANNOUNCE
    if (startupSettings.disableAnimations) {
      flags |= 1 << 2; // DISABLE_ANIMATIONS
    }
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_31 && getResources() != null) {
      try {
        int fontWeightAdjustment = getResources().getConfiguration().fontWeightAdjustment;
        if (fontWeightAdjustment != Configuration.FONT_WEIGHT_ADJUSTMENT_UNDEFINED
            && fontWeightAdjustment >= 300) {
          flags |= 1 << 3; // BOLD_TEXT
        }
      } catch (NoSuchFieldError ignored) {
      }
    }
    if (startupSettings.invertColors) {
      flags |= 1 << 1; // INVERT_COLORS
    }
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34 && startupSettings.highContrast) {
      flags |= 1 << 5; // HIGH_CONTRAST
    }
    return flags;
  }

  @NonNull
  private MouseCursorPlugin ensureMouseCursorPlugin() {
    if (mouseCursorPlugin == null) {
      mouseCursorPlugin = new MouseCursorPlugin(this, flutterEngine.getMouseCursorChannel());
    }
    return mouseCursorPlugin;
  }

  @NonNull
  private TextInputPlugin ensureTextInputPlugin() {
    if (textInputPlugin == null) {
      textInputPlugin =
          new TextInputPlugin(
              this,
              flutterEngine.getTextInputChannel(),
              flutterEngine.getScribeChannel(),
              flutterEngine.getPlatformViewsController(),
              flutterEngine.getPlatformViewsController2());
    }
    return textInputPlugin;
  }

  @Nullable
  private SpellCheckPlugin ensureSpellCheckPlugin() {
    if (spellCheckPlugin == null) {
      if (deferredStartupSettings != null) {
        spellCheckPlugin =
            new SpellCheckPlugin(getContext(), flutterEngine.getSpellCheckChannel());
      } else {
        try {
          textServicesManager =
              (TextServicesManager)
                  getContext().getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE);
          spellCheckPlugin =
              new SpellCheckPlugin(textServicesManager, flutterEngine.getSpellCheckChannel());
        } catch (Exception e) {
          Log.e(TAG, "TextServicesManager not supported by device, spell check disabled.");
        }
      }
    }
    return spellCheckPlugin;
  }

  @NonNull
  private ScribePlugin ensureScribePlugin() {
    if (scribePlugin == null) {
      scribePlugin =
          new ScribePlugin(this, ensureTextInputPlugin(), flutterEngine.getScribeChannel());
    }
    return scribePlugin;
  }

  @NonNull
  private KeyboardManager ensureKeyboardManager() {
    if (keyboardManager == null) {
      keyboardManager = new KeyboardManager(this);
    }
    return keyboardManager;
  }

  @NonNull
  private AndroidTouchProcessor ensureAndroidTouchProcessor() {
    if (androidTouchProcessor == null) {
      androidTouchProcessor =
          new AndroidTouchProcessor(flutterEngine.getRenderer(), /*trackMotionEvents=*/ false);
    }
    return androidTouchProcessor;
  }

  @NonNull
  private AccessibilityBridge ensureAccessibilityBridge() {
    if (accessibilityBridge == null) {
      accessibilityBridge =
          new AccessibilityBridge(
              this,
              flutterEngine.getAccessibilityChannel(),
              (AccessibilityManager) getContext().getSystemService(Context.ACCESSIBILITY_SERVICE),
              getContext().getContentResolver(),
              flutterEngine.getPlatformViewsControllerDelegator(),
              deferredStartupSettings);
      accessibilityBridge.setOnAccessibilityChangeListener(onAccessibilityChangeListener);
      resetWillNotDraw(
          accessibilityBridge.isAccessibilityEnabled(),
          accessibilityBridge.isTouchExplorationEnabled());
      flutterEngine.getPlatformViewsController().attachAccessibilityBridge(accessibilityBridge);
      flutterEngine.getPlatformViewsController2().attachAccessibilityBridge(accessibilityBridge);
    }
    return accessibilityBridge;
  }

  private void ensureAllDeferredSubsystems() {
    if (!isAttachedToFlutterEngine()) {
      return;
    }
    if (viewLazyChannelHandler != null && flutterEngine.getDartExecutor() != null) {
      flutterEngine.getDartExecutor().removeLazyChannelHandler(viewLazyChannelHandler);
      viewLazyChannelHandler = null;
    }
    deferredSubsystemsPending = false;
    ensureMouseCursorPlugin();
    ensureTextInputPlugin();
    ensureSpellCheckPlugin();
    ensureScribePlugin();
    ensureKeyboardManager();
    ensureAndroidTouchProcessor();
    AccessibilityBridge bridge = ensureAccessibilityBridge();
    bridge.registerDeferredObservers();
    flutterEngine.ensureDeferredSubsystemsInitialized();
    deferredStartupSettings = null;
  }

  private void registerDeferredObservers() {
    if (!isAttachedToFlutterEngine()) {
      return;
    }
    registerSystemSettingsObservers();
    VsyncWaiter.registerDeferredDisplayListener();
    if (accessibilityBridge != null) {
      accessibilityBridge.registerDeferredObservers();
    }
    if (deferredSubsystemsPending && deferredSubsystemsIdleHandler == null) {
      deferredSubsystemsIdleHandler =
          () -> {
            deferredSubsystemsIdleHandler = null;
            ensureAllDeferredSubsystems();
            return false;
          };
      Looper.myQueue().addIdleHandler(deferredSubsystemsIdleHandler);
    } else if (flutterEngine != null) {
      flutterEngine.ensureDeferredSubsystemsInitialized();
    }
    FlutterStartupPrewarmer.prewarmInputServicesPostFirstFrame(getContext());
    if (windowInfoListenerDeferred && isAttachedToWindow() && windowInfoRepo == null) {
      windowInfoListenerDeferred = false;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_31) {
        WindowInfoRepositoryCallbackAdapterWrapper.preloadAndThen(
            getContext(),
            () -> {
              if (isAttachedToWindow() && windowInfoRepo == null) {
                registerWindowInfoListener();
              }
            });
      } else if (Build.VERSION.SDK_INT >= API_LEVELS.API_28) {
        registerWindowInfoListener();
      }
    }
  }

  /**
   * Send various user preferences of this Android device to Flutter.
   *
   * <p>For example, sends the user's "text scale factor" preferences, as well as the user's clock
   * format preference.
   *
   * <p>FlutterEngine must be non-null when this method is invoked.
   */
  @VisibleForTesting
  /* package */ void sendUserSettingsToFlutter() {
    sendUserSettingsToFlutter(null);
  }

  private void sendUserSettingsToFlutter(
      @Nullable FlutterStartupPrewarmer.SettingsSnapshot startupSettings) {
    // Lookup the current brightness of the Android OS.
    boolean isNightModeOn =
        (getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK)
            == Configuration.UI_MODE_NIGHT_YES;
    SettingsChannel.PlatformBrightness brightness =
        isNightModeOn
            ? SettingsChannel.PlatformBrightness.dark
            : SettingsChannel.PlatformBrightness.light;

    boolean isNativeSpellCheckServiceDefined = false;
    boolean brieflyShowPassword;
    boolean use24HourFormat;

    if (startupSettings != null) {
      isNativeSpellCheckServiceDefined = startupSettings.nativeSpellCheckServiceDefined;
      brieflyShowPassword = startupSettings.brieflyShowPassword;
      use24HourFormat = startupSettings.use24HourFormat;
    } else {
      if (textServicesManager == null) {
        try {
          textServicesManager =
              (TextServicesManager)
                  getContext().getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE);
        } catch (Exception ignored) {
          textServicesManager = null;
        }
      }
      if (textServicesManager != null) {
        if (Build.VERSION.SDK_INT >= API_LEVELS.API_31) {
          List<SpellCheckerInfo> enabledSpellCheckerInfos =
              textServicesManager.getEnabledSpellCheckerInfos();
          boolean gboardSpellCheckerEnabled = false;

          for (SpellCheckerInfo spellCheckerInfo : enabledSpellCheckerInfos) {
            if (spellCheckerInfo.getPackageName().equals(GBOARD_PACKAGE_NAME)) {
              gboardSpellCheckerEnabled = true;
              break;
            }
          }

          // Checks if enabled spell checker is the one that is suppported by Gboard, which is
          // the one Flutter supports by default.
          isNativeSpellCheckServiceDefined =
              textServicesManager.isSpellCheckerEnabled() && gboardSpellCheckerEnabled;
        } else {
          isNativeSpellCheckServiceDefined = true;
        }
      }
      brieflyShowPassword =
          Settings.System.getInt(
                  getContext().getContentResolver(), Settings.System.TEXT_SHOW_PASSWORD, 1)
              == 1;
      use24HourFormat = DateFormat.is24HourFormat(getContext());
    }

    flutterEngine
        .getSettingsChannel()
        .startMessage()
        .setTextScaleFactor(getResources().getConfiguration().fontScale)
        .setDisplayMetrics(getResources().getDisplayMetrics())
        .setNativeSpellCheckServiceDefined(isNativeSpellCheckServiceDefined)
        .setBrieflyShowPassword(brieflyShowPassword)
        .setUse24HourFormat(use24HourFormat)
        .setPlatformBrightness(brightness)
        .send();
  }

  private FlutterViewDelegate delegate = new FlutterViewDelegate();

  @VisibleForTesting
  public void setDelegate(@NonNull FlutterViewDelegate delegate) {
    this.delegate = delegate;
  }

  @Override
  protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
    widthMode = MeasureSpec.getMode(widthMeasureSpec);
    heightMode = MeasureSpec.getMode(heightMeasureSpec);
    super.onMeasure(widthMeasureSpec, heightMeasureSpec);
  }

  /**
   * Sends Flutter the viewport metrics that this view is predicted to have once Android has laid it
   * out, so that Flutter can lay out and render its first frame before that happens.
   *
   * <p>The prediction does not have to be right. Android reports the actual metrics as usual, and
   * Flutter is sent them if they differ, as it is for any other change of the metrics.
   *
   * <p>This has no effect once this view has been laid out.
   */
  void applyPredictedViewportMetrics(@NonNull FlutterRenderer.ViewportMetrics predicted) {
    if (!isAttachedToFlutterEngine() || viewportMetrics.width != 0 || viewportMetrics.height != 0) {
      return;
    }
    viewportMetrics.copyFrom(predicted);
    sendViewportMetricsToFlutter();
    // Without a prediction, Flutter is not sent any metrics until Android has given this view a
    // size, because metrics without a size are not valid. That also keeps Flutter from seeing the
    // insets that Android dispatches before it has laid out the window, which it may revise
    // during the same traversal. Keep it that way now that the metrics have a (predicted) size.
    isWaitingForSizeAfterPrediction = true;
  }

  /** Returns a copy of the viewport metrics that Flutter was last sent for this view. */
  @NonNull
  FlutterRenderer.ViewportMetrics copyViewportMetrics() {
    final FlutterRenderer.ViewportMetrics copy = new FlutterRenderer.ViewportMetrics();
    copy.copyFrom(viewportMetrics);
    return copy;
  }

  private void sendViewportMetricsToFlutter() {
    if (!isAttachedToFlutterEngine()) {
      Log.w(
          TAG,
          "Tried to send viewport metrics from Android to Flutter but this "
              + "FlutterView was not attached to a FlutterEngine.");
      return;
    }

    if (isWaitingForSizeAfterPrediction) {
      return;
    }

    viewportMetrics.devicePixelRatio = getResources().getDisplayMetrics().density;
    viewportMetrics.physicalTouchSlop = ViewConfiguration.get(getContext()).getScaledTouchSlop();
    flutterEngine.getRenderer().setViewportMetrics(viewportMetrics);
  }

  @Override
  public void onProvideAutofillVirtualStructure(@NonNull ViewStructure structure, int flags) {
    super.onProvideAutofillVirtualStructure(structure, flags);
    if (isAttachedToFlutterEngine()) {
      ensureTextInputPlugin().onProvideAutofillVirtualStructure(structure, flags);
    }
  }

  @Override
  public void autofill(@NonNull SparseArray<AutofillValue> values) {
    if (isAttachedToFlutterEngine()) {
      ensureTextInputPlugin().autofill(values);
    }
  }

  @Override
  public void setVisibility(int visibility) {
    super.setVisibility(visibility);
    // For `FlutterSurfaceView`, setting visibility to the current `FlutterView` will not take
    // effect since it is not in the view tree. So override this method and set the surfaceView.
    // See https://github.com/flutter/flutter/issues/105203
    if (renderSurface instanceof FlutterSurfaceView) {
      ((FlutterSurfaceView) renderSurface).setVisibility(visibility);
    }
  }

  /**
   * Allow access to the viewport metrics so that tests can set them to be valid with nonzero
   * dimensions.
   */
  @VisibleForTesting
  public FlutterRenderer.ViewportMetrics getViewportMetrics() {
    return viewportMetrics;
  }

  /**
   * Listener that is notified when a {@link io.flutter.embedding.engine.FlutterEngine} is attached
   * to/detached from a given {@code FlutterView}.
   */
  @VisibleForTesting
  public interface FlutterEngineAttachmentListener {
    /** The given {@code engine} has been attached to the associated {@code FlutterView}. */
    void onFlutterEngineAttachedToFlutterView(@NonNull FlutterEngine engine);

    /**
     * A previously attached {@link io.flutter.embedding.engine.FlutterEngine} has been detached
     * from the associated {@code FlutterView}.
     */
    void onFlutterEngineDetachedFromFlutterView();
  }
}

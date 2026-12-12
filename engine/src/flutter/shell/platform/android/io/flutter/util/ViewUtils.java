// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.util;

import static io.flutter.Build.API_LEVELS;

import android.app.Activity;
import android.content.Context;
import android.content.ContextWrapper;
import android.graphics.Point;
import android.graphics.Rect;
import android.os.Build;
import android.view.Display;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.window.layout.WindowMetrics;
import androidx.window.layout.WindowMetricsCalculator;

public final class ViewUtils {
  public interface DisplayUpdater {
    /** Publishes display metrics to Dart code in Flutter. */
    void updateDisplayMetrics(float width, float height, float density);
  }

  /**
   * Calculates the maximum display metrics for the given context, and pushes the metric data to the
   * updater.
   */
  @SuppressWarnings("deprecation")
  public static void calculateMaximumDisplayMetrics(
      @Nullable Context context, @NonNull DisplayUpdater updater) {
    Activity activity = getActivity(context);
    if (activity != null) {
      float width = 0;
      float height = 0;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_30) {
        // Read full display bounds from DisplayManagerGlobal's in-process DisplayInfo cache
        // instead of WindowManager.getMaximumWindowMetrics(), which makes a synchronous
        // WindowManagerService.getWindowInsets() Binder IPC and contends on WindowManagerGlobalLock
        // during cold-start launch transitions even though we discard the WindowInsets.
        Display display = null;
        try {
          display = activity.getDisplay();
        } catch (UnsupportedOperationException ignored) {
          // Early Add-to-App / Robolectric contexts may not yet be associated with a display.
        }
        if (display != null) {
          Point size = new Point();
          display.getRealSize(size);
          if (size.x > 0 && size.y > 0) {
            width = size.x;
            height = size.y;
          }
        }
        if (width <= 0 || height <= 0) {
          WindowManager wm = activity.getSystemService(WindowManager.class);
          if (wm != null) {
            Rect bounds = wm.getMaximumWindowMetrics().getBounds();
            width = bounds.width();
            height = bounds.height();
          }
        }
      }
      if (width <= 0 || height <= 0) {
        WindowMetrics metrics =
            WindowMetricsCalculator.getOrCreate().computeMaximumWindowMetrics(activity);
        width = metrics.getBounds().width();
        height = metrics.getBounds().height();
      }
      float density = context.getResources().getDisplayMetrics().density;
      updater.updateDisplayMetrics(width, height, density);
    }
  }

  private static Rect getMaximumWindowBounds(@NonNull Activity activity) {
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_30) {
      // This is what WindowMetricsCalculator reports on these API levels. Asking the platform
      // directly avoids initializing Jetpack WindowManager, and computing window insets that are
      // not needed here, while the engine is being created.
      return activity.getSystemService(WindowManager.class).getMaximumWindowMetrics().getBounds();
    }
    WindowMetrics metrics =
        WindowMetricsCalculator.getOrCreate().computeMaximumWindowMetrics(activity);
    return metrics.getBounds();
  }

  /**
   * Retrieves the {@link Activity} from a given {@link Context}.
   *
   * <p>This method will recursively traverse up the context chain if it is a {@link ContextWrapper}
   * until it finds the first instance of the base context that is an {@link Activity}.
   */
  @Nullable
  public static Activity getActivity(@Nullable Context context) {
    if (context == null) {
      return null;
    }
    if (context instanceof Activity) {
      return (Activity) context;
    }
    if (context instanceof ContextWrapper) {
      // Recurse up chain of base contexts until we find an Activity.
      return getActivity(((ContextWrapper) context).getBaseContext());
    }
    return null;
  }

  /**
   * Determines if the current view or any descendant view has focus.
   *
   * @param root The root view.
   * @return True if the current view or any descendant view has focus.
   */
  public static boolean childHasFocus(@Nullable View root) {
    return traverseHierarchy(root, View::hasFocus);
  }

  /**
   * Returns true if the root or any child view is an instance of the given types.
   *
   * @param root The root view.
   * @param viewTypes The types of views.
   * @return true if any child view is an instance of any of the given types.
   */
  public static boolean hasChildViewOfType(@Nullable View root, Class<? extends View>[] viewTypes) {
    return traverseHierarchy(
        root,
        (View view) -> {
          for (final Class<? extends View> viewType : viewTypes) {
            if (viewType.isInstance(view)) {
              return true;
            }
          }
          return false;
        });
  }

  /** Allows to visit a view. */
  public interface ViewVisitor {
    boolean run(@NonNull View view);
  }

  /**
   * Traverses the view hierarchy in pre-order and runs the visitor for each child view including
   * the root view.
   *
   * <p>If the visitor returns true, the traversal stops, and the method returns true.
   *
   * <p>If the visitor returns false, the traversal continues until all views are visited.
   *
   * @param root The root view.
   * @param visitor The visitor.
   * @return true if the visitor returned true for a given view.
   */
  public static boolean traverseHierarchy(@Nullable View root, @NonNull ViewVisitor visitor) {
    if (root == null) {
      return false;
    }
    if (visitor.run(root)) {
      return true;
    }
    if (root instanceof ViewGroup) {
      final ViewGroup viewGroup = (ViewGroup) root;
      for (int idx = 0; idx < viewGroup.getChildCount(); idx++) {
        if (traverseHierarchy(viewGroup.getChildAt(idx), visitor)) {
          return true;
        }
      }
    }
    return false;
  }
}

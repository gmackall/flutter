// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.ColorSpace;
import android.graphics.PixelFormat;
import android.hardware.HardwareBuffer;
import android.media.Image;
import android.media.ImageReader;
import android.util.AttributeSet;
import android.view.Surface;
import android.view.View;
import android.view.ViewTreeObserver;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import io.flutter.Log;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.renderer.RenderSurface;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.Locale;

/**
 * Paints a Flutter UI provided by an {@link android.media.ImageReader} onto a {@link
 * android.graphics.Canvas}.
 *
 * <p>A {@code FlutterImageView} is intended for situations where a developer needs to render a
 * Flutter UI, but also needs to render an interactive {@link
 * io.flutter.plugin.platform.PlatformView}.
 *
 * <p>This {@code View} takes an {@link android.media.ImageReader} that provides the Flutter UI in
 * an {@link android.media.Image} and renders it to the {@link android.graphics.Canvas} in {@code
 * onDraw}.
 */
public class FlutterImageView extends View implements RenderSurface {
  private static final String TAG = "FlutterImageView";
  // On API 29+, we hold at most 1 previously drawn Image until HWUI's FrameCommitCallback fires
  // so RenderThread finishes sampling the HardwareBuffer before it is returned to the ImageReader.
  // Using 4 images leaves room for 1 current image, 1 pending-close image, and 2 GPU buffers.
  private static final int MAX_IMAGES_API_29 = 4;
  private static final int MAX_IMAGES_LEGACY = 3;
  private static final int MAX_PENDING_CLOSE_IMAGES = 1;

  @NonNull private ImageReader imageReader;
  @Nullable private Image currentImage;
  @Nullable private Bitmap currentBitmap;
  @Nullable private FlutterRenderer flutterRenderer;

  private static final class PendingCloseImage {
    final Image image;
    final Runnable callback;

    PendingCloseImage(@NonNull Image image, @NonNull Runnable callback) {
      this.image = image;
      this.callback = callback;
    }
  }

  private boolean isContentSizingEnabled = false;
  private boolean currentImageDrawn = false;
  private final ArrayDeque<PendingCloseImage> pendingCloseImages = new ArrayDeque<>();

  public ImageReader getImageReader() {
    return imageReader;
  }

  public enum SurfaceKind {
    /** Displays the background canvas. */
    background,

    /** Displays the overlay surface canvas. */
    overlay,
  }

  /** The kind of surface. */
  private SurfaceKind kind;

  /** Whether the view is attached to the Flutter render. */
  private boolean isAttachedToFlutterRenderer = false;

  /** Whether rendering to this image view is currently paused. */
  private boolean isPaused = false;

  /**
   * Constructs a {@code FlutterImageView} with an {@link android.media.ImageReader} that provides
   * the Flutter UI.
   */
  public FlutterImageView(@NonNull Context context, int width, int height, SurfaceKind kind) {
    this(context, createImageReader(width, height), kind);
  }

  public FlutterImageView(@NonNull Context context) {
    this(context, 1, 1, SurfaceKind.background);
  }

  public FlutterImageView(@NonNull Context context, @NonNull AttributeSet attrs) {
    this(context, 1, 1, SurfaceKind.background);
  }

  @VisibleForTesting
  /*package*/ FlutterImageView(
      @NonNull Context context, @NonNull ImageReader imageReader, SurfaceKind kind) {
    super(context, null);
    this.imageReader = imageReader;
    this.kind = kind;
    init();
  }

  private void init() {
    setAlpha(0.0f);
    isContentSizingEnabled = ContentSizingFlag.isEnabled(getContext());
  }

  @Override
  protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
    if (isContentSizingEnabled) {
      FlutterMeasureSpec.onMeasure(widthMeasureSpec, heightMeasureSpec, this::setMeasuredDimension);
    } else {
      super.onMeasure(widthMeasureSpec, heightMeasureSpec);
    }
  }

  private static void logW(String format, Object... args) {
    Log.w(TAG, String.format(Locale.US, format, args));
  }

  @SuppressLint("WrongConstant") // RGBA_8888 is a valid constant.
  @NonNull
  private static ImageReader createImageReader(int width, int height) {
    if (width <= 0) {
      logW("ImageReader width must be greater than 0, but given width=%d, set width=1", width);
      width = 1;
    }
    if (height <= 0) {
      logW("ImageReader height must be greater than 0, but given height=%d, set height=1", height);
      height = 1;
    }
    if (android.os.Build.VERSION.SDK_INT >= API_LEVELS.API_29) {
      return ImageReader.newInstance(
          width,
          height,
          PixelFormat.RGBA_8888,
          MAX_IMAGES_API_29,
          HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT);
    } else {
      return ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, MAX_IMAGES_LEGACY);
    }
  }

  @NonNull
  public Surface getSurface() {
    return imageReader.getSurface();
  }

  @Nullable
  @Override
  public FlutterRenderer getAttachedRenderer() {
    return flutterRenderer;
  }

  private boolean isActiveBackgroundSurface() {
    return kind == SurfaceKind.background
        && isAttachedToFlutterRenderer
        && !isPaused
        && flutterRenderer != null;
  }

  /**
   * Invoked by the owner of this {@code FlutterImageView} when it wants to begin rendering a
   * Flutter UI to this {@code FlutterImageView}.
   */
  @Override
  public void attachToRenderer(@NonNull FlutterRenderer flutterRenderer) {
    isPaused = false;
    switch (kind) {
      case background:
        flutterRenderer.swapSurface(imageReader.getSurface());
        break;
      case overlay:
        // Do nothing since the attachment is done by the handler of
        // `FlutterJNI#createOverlaySurface()` in the native side.
        break;
    }
    setAlpha(1.0f);
    this.flutterRenderer = flutterRenderer;
    isAttachedToFlutterRenderer = true;
  }

  /**
   * Invoked by the owner of this {@code FlutterImageView} when it no longer wants to render a
   * Flutter UI to this {@code FlutterImageView}.
   */
  public void detachFromRenderer() {
    if (!isAttachedToFlutterRenderer) {
      flushPendingCloseImages();
      return;
    }
    setAlpha(0.0f);
    // Drop the latest image as it shouldn't render this image if this view is
    // attached to the renderer again.
    acquireLatestImage();
    // Clear drawings.
    currentBitmap = null;

    // Close and clear the current image and any deferred images.
    closeCurrentImage();
    invalidate();
    isAttachedToFlutterRenderer = false;
    isPaused = false;
  }

  public void pause() {
    isPaused = true;
  }

  public void resume() {
    isPaused = false;
  }

  /**
   * Drains and immediately closes any unacquired image queued in the {@link ImageReader}, and
   * flushes any deferred pending-close images so the producer has free buffer slots before a
   * surface swap or teardown. Deliberately closes deferred images ahead of frame commit because
   * this surface is being detached, reverted, or replaced and must not stall BufferQueueProducer.
   */
  public void drainPendingImages() {
    flushPendingCloseImages();
    final Image pending = imageReader.acquireLatestImage();
    if (pending != null) {
      pending.close();
    }
  }

  /** Clears any cached image/bitmap before reusing this view after a cancelled revert. */
  public void clearCurrentImage() {
    currentBitmap = null;
    closeCurrentImage();
    drainPendingImages();
  }

  /**
   * Acquires the next image to be drawn to the {@link android.graphics.Canvas}. Returns true if
   * there's an image available in the queue.
   */
  public boolean acquireLatestImage() {
    if (!isAttachedToFlutterRenderer) {
      return false;
    }
    // 1. `acquireLatestImage()` may return null if no new image is available.
    // 2. There's no guarantee that `onDraw()` is called after `invalidate()`.
    // For example, the device may not produce new frames if it's in sleep mode
    // or some special Android devices so the calls to `invalidate()` queued up
    // until the device produces a new frame.
    // 3. While the engine will also stop producing frames, there is a race condition.
    final Image newImage = imageReader.acquireLatestImage();
    if (newImage != null) {
      // Only retire the current image after acquiring a valid new image.
      retireCurrentImage();
      currentImage = newImage;
      currentImageDrawn = false;
      invalidate();
    }
    return newImage != null;
  }

  /** Creates a new image reader with the provided size. */
  public void resizeIfNeeded(int width, int height) {
    if (flutterRenderer == null) {
      return;
    }
    final int clampedWidth = Math.max(1, width);
    final int clampedHeight = Math.max(1, height);
    if (clampedWidth == imageReader.getWidth() && clampedHeight == imageReader.getHeight()) {
      return;
    }

    // Create the replacement ImageReader and swap the native renderer onto its
    // surface before closing currentImage and the old ImageReader so the raster
    // thread never renders into a closed surface or overwrites a buffer still
    // wrapped by currentBitmap during resize.
    final ImageReader oldImageReader = imageReader;
    final ImageReader newImageReader = createImageReader(clampedWidth, clampedHeight);
    if (currentImage != null && !currentImageDrawn) {
      updateCurrentBitmap();
    }
    imageReader = newImageReader;
    if (isActiveBackgroundSurface()) {
      flushPendingCloseImages();
      final Image pending = oldImageReader.acquireLatestImage();
      if (pending != null) {
        pending.close();
      }
      flutterRenderer.swapSurface(newImageReader.getSurface());
    }
    closeCurrentImage();
    oldImageReader.close();
  }

  /**
   * Closes the image reader associated with the current {@code FlutterImageView}.
   *
   * <p>Once the image reader is closed, calling {@code acquireLatestImage} will result in an {@code
   * IllegalStateException}.
   */
  public void closeImageReader() {
    closeCurrentImage();
    imageReader.close();
  }

  @Override
  protected void onDetachedFromWindow() {
    flushPendingCloseImages();
    super.onDetachedFromWindow();
  }

  @Override
  protected void onDraw(Canvas canvas) {
    super.onDraw(canvas);
    if (currentImage != null && !currentImageDrawn) {
      updateCurrentBitmap();
    }
    if (currentBitmap != null) {
      canvas.drawBitmap(currentBitmap, 0, 0, null);
      if (currentImage != null) {
        currentImageDrawn = true;
      }
    }
  }

  private void retireCurrentImage() {
    if (currentImage == null) {
      return;
    }
    final Image imageToRetire = currentImage;
    currentImage = null;
    final boolean wasDrawn = currentImageDrawn;
    currentImageDrawn = false;

    // On API 29+, HWUI's RenderThread asynchronously reads the HardwareBuffer wrapped by
    // currentBitmap until the frame commits. Defer Image.close() until FrameCommitCallback when
    // attached to a window and the ImageReader has room for a deferred image alongside current and
    // GPU producer buffers (MAX_PENDING_CLOSE_IMAGES + 3 == MAX_IMAGES_API_29).
    if (android.os.Build.VERSION.SDK_INT >= API_LEVELS.API_29
        && wasDrawn
        && isAttachedToWindow()
        && imageReader.getMaxImages() >= MAX_PENDING_CLOSE_IMAGES + 3) {
      final ViewTreeObserver observer = getViewTreeObserver();
      if (observer != null && observer.isAlive()) {
        // Keep pending-close images bounded at MAX_PENDING_CLOSE_IMAGES so a stalled HWUI commit
        // cannot starve the producer; if a second drawn image is retired before the first commits,
        // evict the oldest (trading a rare tearing window against guaranteed forward progress).
        while (pendingCloseImages.size() >= MAX_PENDING_CLOSE_IMAGES) {
          final PendingCloseImage oldest = pendingCloseImages.pollFirst();
          if (oldest != null) {
            observer.unregisterFrameCommitCallback(oldest.callback);
            oldest.image.close();
          }
        }
        final PendingCloseImage[] entryHolder = new PendingCloseImage[1];
        final Runnable callback =
            () -> {
              if (pendingCloseImages.remove(entryHolder[0])) {
                imageToRetire.close();
              }
            };
        entryHolder[0] = new PendingCloseImage(imageToRetire, callback);
        pendingCloseImages.addLast(entryHolder[0]);
        observer.registerFrameCommitCallback(callback);
        return;
      }
    }
    imageToRetire.close();
  }

  private void flushPendingCloseImages() {
    if (pendingCloseImages.isEmpty()) {
      return;
    }
    final ViewTreeObserver observer =
        android.os.Build.VERSION.SDK_INT >= API_LEVELS.API_29 ? getViewTreeObserver() : null;
    final boolean canUnregister = observer != null && observer.isAlive();
    while (!pendingCloseImages.isEmpty()) {
      final PendingCloseImage pending = pendingCloseImages.pollFirst();
      if (pending != null) {
        if (android.os.Build.VERSION.SDK_INT >= API_LEVELS.API_29 && canUnregister) {
          observer.unregisterFrameCommitCallback(pending.callback);
        }
        pending.image.close();
      }
    }
  }

  private void closeCurrentImage() {
    // Close and clear the current image if any.
    if (currentImage != null) {
      currentImage.close();
      currentImage = null;
    }
    currentImageDrawn = false;
    flushPendingCloseImages();
  }

  private void updateCurrentBitmap() {
    if (currentImage == null) {
      return;
    }
    if (android.os.Build.VERSION.SDK_INT >= API_LEVELS.API_29) {
      try (final HardwareBuffer buffer = currentImage.getHardwareBuffer()) {
        if (buffer == null) {
          return;
        }
        currentBitmap = Bitmap.wrapHardwareBuffer(buffer, ColorSpace.get(ColorSpace.Named.SRGB));
      }
    } else {
      final Image.Plane[] imagePlanes = currentImage.getPlanes();
      if (imagePlanes == null || imagePlanes.length != 1) {
        return;
      }

      final Image.Plane imagePlane = imagePlanes[0];
      final int desiredWidth = imagePlane.getRowStride() / imagePlane.getPixelStride();
      final int desiredHeight = currentImage.getHeight();

      if (currentBitmap == null
          || currentBitmap.getWidth() != desiredWidth
          || currentBitmap.getHeight() != desiredHeight) {
        currentBitmap =
            Bitmap.createBitmap(
                desiredWidth, desiredHeight, android.graphics.Bitmap.Config.ARGB_8888);
      }
      ByteBuffer buffer = imagePlane.getBuffer();
      buffer.rewind();
      currentBitmap.copyPixelsFromBuffer(buffer);
    }
  }

  @Override
  protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
    if (width == imageReader.getWidth() && height == imageReader.getHeight()) {
      return;
    }
    // `SurfaceKind.overlay` isn't resized. Instead, the `FlutterImageView` instance
    // is destroyed. As a result, an instance with the new size is created by the surface
    // pool in the native side.
    if (isActiveBackgroundSurface()) {
      resizeIfNeeded(width, height);
    }
  }
}

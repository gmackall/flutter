// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.renderer;

import static android.content.ComponentCallbacks2.TRIM_MEMORY_BACKGROUND;
import static android.content.ComponentCallbacks2.TRIM_MEMORY_COMPLETE;
import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.ArgumentMatchers.anyFloat;
import static org.mockito.ArgumentMatchers.anyInt;
import static org.mockito.ArgumentMatchers.eq;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.spy;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;
import static org.robolectric.shadows.ShadowLooper.shadowMainLooper;

import android.graphics.Canvas;
import android.graphics.Rect;
import android.graphics.SurfaceTexture;
import android.hardware.SyncFence;
import android.media.Image;
import android.media.ImageReader;
import android.view.Surface;
import androidx.test.ext.junit.rules.ActivityScenarioRule;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.android.FlutterActivity;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.view.TextureRegistry;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowBuild;

@RunWith(AndroidJUnit4.class)
public class FlutterRendererTest {
  @Rule(order = 1)
  public final FlutterEngineRule engineRule = new FlutterEngineRule();

  @Rule(order = 2)
  public final ActivityScenarioRule<FlutterActivity> scenarioRule =
      new ActivityScenarioRule<>(engineRule.makeIntent());

  private FlutterJNI fakeFlutterJNI;

  @Before
  public void init() {
    // Uncomment the following line to enable logging output in test.
    // ShadowLog.stream = System.out;
  }

  @Before
  public void setup() {
    fakeFlutterJNI = engineRule.getFlutterJNI();
  }

  @Test
  public void itForwardsSurfaceCreationNotificationToFlutterJNI() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    // Execute the behavior under test.
    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Verify the behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceCreated(eq(fakeSurface));
  }

  @Test
  public void itForwardsSurfaceChangeNotificationToFlutterJNI() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    flutterRenderer.surfaceChanged(100, 50);

    // Verify the behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceChanged(eq(100), eq(50));
  }

  @Test
  public void itForwardsSurfaceDestructionNotificationToFlutterJNI() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    flutterRenderer.stopRenderingToSurface();

    // Verify the behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceDestroyed();
  }

  @Test
  public void itStopsRenderingToOneSurfaceBeforeRenderingToANewSurface() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    Surface fakeSurface2 = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute behavior under test.
    flutterRenderer.startRenderingToSurface(fakeSurface2, false);

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceDestroyed(); // notification of 1st surface's removal.
  }

  @Test
  public void itStopsRenderingToSurfaceWhenRequested() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    flutterRenderer.stopRenderingToSurface();

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceDestroyed();
  }

  @Test
  public void iStopsRenderingToSurfaceWhenSurfaceAlreadySet() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);
    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceDestroyed();
  }

  @Test
  public void itNeverStopsRenderingToSurfaceWhenRequested() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);
    flutterRenderer.startRenderingToSurface(fakeSurface, true);

    // Verify behavior under test.
    verify(fakeFlutterJNI, never()).onSurfaceDestroyed();
  }

  @Test
  public void itStopsSurfaceTextureCallbackWhenDetached() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();
    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    flutterRenderer.stopRenderingToSurface();

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(0)).markTextureFrameAvailable(eq(entry.id()));
  }

  @Test
  public void itRegistersExistingSurfaceTexture() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    SurfaceTexture surfaceTexture = new SurfaceTexture(0);

    // Execute the behavior under test.
    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry)
            flutterRenderer.registerSurfaceTexture(surfaceTexture);

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Verify behavior under test.
    assertEquals(surfaceTexture, entry.surfaceTexture());

    verify(fakeFlutterJNI, times(1)).registerTexture(eq(entry.id()), eq(entry.textureWrapper()));
  }

  @Test
  public void itUnregistersTextureWhenSurfaceTextureFinalized() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();
    long id = entry.id();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    runFinalization(entry);

    shadowMainLooper().idle();

    flutterRenderer.stopRenderingToSurface();

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(1)).unregisterTexture(eq(id));
  }

  @Test
  public void itStopsUnregisteringTextureWhenDetached() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    engineRule.setJniIsAttached(false);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();
    long id = entry.id();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);
    flutterRenderer.stopRenderingToSurface();

    // Execute the behavior under test.
    runFinalization(entry);

    shadowMainLooper().idle();

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(0)).unregisterTexture(eq(id));
  }

  /** @noinspection FinalizeCalledExplicitly */
  void runFinalization(FlutterRenderer.SurfaceTextureRegistryEntry entry) {
    CountDownLatch latch = new CountDownLatch(1);
    Thread fakeFinalizer =
        new Thread(
            () -> {
              try {
                entry.finalize();
                latch.countDown();
              } catch (Throwable e) {
                // do nothing
              }
            });
    fakeFinalizer.start();
    try {
      latch.await();
    } catch (InterruptedException e) {
      // do nothing
    }
  }

  @Test
  public void itConvertsDisplayFeatureArrayToPrimitiveArrays() {
    // Intentionally do not use 'engineRule' in this test, because we are testing a very narrow
    // API (the side-effects of 'setViewportMetrics'). Under normal construction, the engine will
    // invoke 'setViewportMetrics' a number of times automatically, making testing the side-effects
    // of the method call more difficult than needed.
    FlutterJNI fakeFlutterJNI = mock(FlutterJNI.class);
    FlutterRenderer flutterRenderer = new FlutterRenderer(fakeFlutterJNI);

    // Setup the test.
    FlutterRenderer.ViewportMetrics metrics = new FlutterRenderer.ViewportMetrics();
    metrics.width = 1000;
    metrics.height = 1000;
    metrics.devicePixelRatio = 2;
    metrics
        .getDisplayFeatures()
        .add(
            new FlutterRenderer.DisplayFeature(
                new Rect(10, 20, 30, 40),
                FlutterRenderer.DisplayFeatureType.FOLD,
                FlutterRenderer.DisplayFeatureState.POSTURE_HALF_OPENED));
    metrics
        .getDisplayCutouts()
        .add(
            new FlutterRenderer.DisplayFeature(
                new Rect(50, 60, 70, 80),
                FlutterRenderer.DisplayFeatureType.CUTOUT,
                FlutterRenderer.DisplayFeatureState.UNKNOWN));

    // Execute the behavior under test.
    flutterRenderer.setViewportMetrics(metrics);

    // Verify behavior under test.
    ArgumentCaptor<int[]> boundsCaptor = ArgumentCaptor.forClass(int[].class);
    ArgumentCaptor<int[]> typeCaptor = ArgumentCaptor.forClass(int[].class);
    ArgumentCaptor<int[]> stateCaptor = ArgumentCaptor.forClass(int[].class);
    verify(fakeFlutterJNI)
        .setViewportMetrics(
            anyFloat(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            boundsCaptor.capture(),
            typeCaptor.capture(),
            stateCaptor.capture(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt(),
            anyInt());

    assertArrayEquals(new int[] {10, 20, 30, 40, 50, 60, 70, 80}, boundsCaptor.getValue());
    assertArrayEquals(
        new int[] {
          FlutterRenderer.DisplayFeatureType.FOLD.encodedValue,
          FlutterRenderer.DisplayFeatureType.CUTOUT.encodedValue
        },
        typeCaptor.getValue());
    assertArrayEquals(
        new int[] {
          FlutterRenderer.DisplayFeatureState.POSTURE_HALF_OPENED.encodedValue,
          FlutterRenderer.DisplayFeatureState.UNKNOWN.encodedValue
        },
        stateCaptor.getValue());
  }

  @Test
  public void itNotifyImageFrameListener() {
    // Setup the test.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    AtomicInteger invocationCount = new AtomicInteger(0);
    final TextureRegistry.OnFrameConsumedListener listener = invocationCount::incrementAndGet;

    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();
    entry.setOnFrameConsumedListener(listener);

    // Execute the behavior under test.
    entry.textureWrapper().updateTexImage();

    // Verify behavior under test.
    assertEquals(1, invocationCount.get());
  }

  @Test
  public void itAddsListenerWhenSurfaceTextureEntryCreated() {
    // Setup the test.
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());

    // Execute the behavior under test.
    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();

    // Verify behavior under test.
    verify(flutterRenderer, times(1)).addOnTrimMemoryListener(entry);
  }

  @Test
  public void itRemovesListenerWhenSurfaceTextureEntryReleased() {
    // Setup the test.
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();

    // Execute the behavior under test.
    entry.release();

    // Verify behavior under test.
    verify(flutterRenderer, times(1)).removeOnTrimMemoryListener(entry);
  }

  @Test
  @SuppressWarnings("deprecation")
  // TRIM_MEMORY_COMPLETE
  public void itNotifySurfaceTextureEntryWhenMemoryPressureWarning() {
    // Setup the test.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    AtomicInteger invocationCount = new AtomicInteger(0);
    final TextureRegistry.OnTrimMemoryListener listener =
        level -> invocationCount.incrementAndGet();

    FlutterRenderer.SurfaceTextureRegistryEntry entry =
        (FlutterRenderer.SurfaceTextureRegistryEntry) flutterRenderer.createSurfaceTexture();
    entry.setOnTrimMemoryListener(listener);

    // Execute the behavior under test.
    flutterRenderer.onTrimMemory(TRIM_MEMORY_COMPLETE);

    // Verify behavior under test.
    assertEquals(1, invocationCount.get());
  }

  @Test
  public void itDoesDispatchSurfaceDestructionNotificationOnlyOnce() {
    // Setup the test.
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);

    // Execute the behavior under test.
    // Simulate calling |FlutterRenderer#stopRenderingToSurface| twice with different code paths.
    flutterRenderer.stopRenderingToSurface();
    flutterRenderer.stopRenderingToSurface();

    // Verify behavior under test.
    verify(fakeFlutterJNI, times(1)).onSurfaceDestroyed();
  }

  @Test
  public void itInvokesCreatesSurfaceWhenStartingRendering() {
    Surface fakeSurface = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    flutterRenderer.startRenderingToSurface(fakeSurface, false);
    verify(fakeFlutterJNI, times(1)).onSurfaceCreated(eq(fakeSurface));
  }

  @Test
  public void itDoesNotInvokeCreatesSurfaceWhenResumingRendering() {
    Surface fakeSurface = mock(Surface.class);
    Surface fakeSurface2 = mock(Surface.class);
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    // The following call sequence mimics the behaviour of FlutterView when it exits from hybrid
    // composition mode.

    // Install initial rendering surface.
    flutterRenderer.startRenderingToSurface(fakeSurface, false);
    verify(fakeFlutterJNI, times(1)).onSurfaceCreated(eq(fakeSurface));
    verify(fakeFlutterJNI, times(0)).onSurfaceWindowChanged(eq(fakeSurface));

    // Install the image view.
    flutterRenderer.startRenderingToSurface(fakeSurface2, true);
    verify(fakeFlutterJNI, times(1)).onSurfaceCreated(eq(fakeSurface));
    verify(fakeFlutterJNI, times(0)).onSurfaceWindowChanged(eq(fakeSurface));
    verify(fakeFlutterJNI, times(0)).onSurfaceCreated(eq(fakeSurface2));
    verify(fakeFlutterJNI, times(1)).onSurfaceWindowChanged(eq(fakeSurface2));

    flutterRenderer.startRenderingToSurface(fakeSurface, true);
    verify(fakeFlutterJNI, times(1)).onSurfaceCreated(eq(fakeSurface));
    verify(fakeFlutterJNI, times(1)).onSurfaceWindowChanged(eq(fakeSurface));
    verify(fakeFlutterJNI, times(0)).onSurfaceCreated(eq(fakeSurface2));
    verify(fakeFlutterJNI, times(1)).onSurfaceWindowChanged(eq(fakeSurface2));
  }

  @Test
  public void ImageReaderSurfaceProducerProducesImageOfCorrectSize() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Returns a null image when one hasn't been produced.
    assertNull(texture.acquireLatestImage());

    // Give the texture an initial size.
    texture.setSize(1, 1);

    // Render a frame.
    Surface surface = texture.getSurface();
    assertNotNull(surface);
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run.
    shadowMainLooper().idle();

    // Extract the image and check its size.
    Image image = texture.acquireLatestImage();
    assert image != null;
    assertEquals(1, image.getWidth());
    assertEquals(1, image.getHeight());
    image.close();

    // Resize the texture.
    texture.setSize(5, 5);

    // Render a frame.
    surface = texture.getSurface();
    assertNotNull(surface);
    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run.
    shadowMainLooper().idle();

    // Extract the image and check its size.
    image = texture.acquireLatestImage();
    assert image != null;
    assertEquals(5, image.getWidth());
    assertEquals(5, image.getHeight());
    image.close();

    assertNull(texture.acquireLatestImage());

    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerDoesNotDropFramesWhenResizeInFlight() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Returns a null image when one hasn't been produced.
    assertNull(texture.acquireLatestImage());

    // Give the texture an initial size.
    texture.setSize(1, 1);

    // Render a frame.
    Surface surface = texture.getSurface();
    assertNotNull(surface);
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Resize.
    texture.setSize(4, 4);

    // Let callbacks run. The rendered frame will manifest here.
    shadowMainLooper().idle();

    // We acquired the frame produced above.
    assertNotNull(texture.acquireLatestImage());
  }

  @Test
  public void ImageReaderSurfaceProducerImageReadersAndImagesCount() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Returns a null image when one hasn't been produced.
    assertNull(texture.acquireLatestImage());

    // Give the texture an initial size.
    texture.setSize(1, 1);

    // Grab the surface so we can render a frame at 1x1 after resizing.
    Surface surface = texture.getSurface();
    assertNotNull(surface);
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run, this will produce a single frame.
    shadowMainLooper().idle();

    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    assertEquals(0, texture.pendingDequeuedImages());

    // Resize.
    texture.setSize(4, 4);

    // Render a frame at the old size (by using the pre-resized Surface)
    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run.
    shadowMainLooper().idle();

    assertEquals(1, texture.numImageReaders());
    assertEquals(2, texture.numImages());
    assertEquals(0, texture.pendingDequeuedImages());

    // Create the new 4x4 reader without producing a frame on it yet.
    surface = texture.getSurface();
    assertNotNull(surface);
    assertEquals(2, texture.numImageReaders());
    assertEquals(2, texture.numImages());
    assertEquals(0, texture.pendingDequeuedImages());

    // Acquire first frame before the new reader produces one. The old reader's queued frame is
    // still delivered so frames are not dropped while the resize is in flight.
    Image produced = texture.acquireLatestImage();
    assertNotNull(produced);
    assertEquals(1, produced.getWidth());
    assertEquals(1, produced.getHeight());
    assertEquals(2, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    assertEquals(1, texture.pendingDequeuedImages());

    // Render a new frame at the current size (4x4). This supersedes the old reader's remaining
    // queued 1x1 frame, while keeping the old reader open because it still owns the last dequeued
    // image.
    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run.
    shadowMainLooper().idle();

    assertEquals(2, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    assertEquals(1, texture.pendingDequeuedImages());

    // Acquire next frame: returns the 4x4 frame immediately and prunes the first reader.
    produced = texture.acquireLatestImage();
    assertNotNull(produced);
    assertEquals(4, produced.getWidth());
    assertEquals(4, produced.getHeight());
    assertEquals(1, texture.numImageReaders());
    assertEquals(0, texture.numImages());
    assertEquals(2, texture.pendingDequeuedImages());

    // Returns null image when no more images are queued.
    assertNull(texture.acquireLatestImage());
    assertEquals(1, texture.numImageReaders());
    assertEquals(0, texture.numImages());
    assertEquals(2, texture.pendingDequeuedImages());
  }

  @Test
  public void ImageReaderSurfaceProducerDropsStaleFramesAndReadersAfterHiddenResizes() {
    // Regression test for https://github.com/flutter/flutter/issues/197098.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Render and display an initial 10x10 frame (pins the initial reader in
    // lastReaderDequeuedFrom, matching a view visible before being covered by another route).
    texture.setSize(10, 10);
    Surface initialSurface = texture.getSurface();
    Canvas canvas = initialSurface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    initialSurface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    Image initial = texture.acquireLatestImage();
    assertNotNull(initial);
    assertEquals(10, initial.getWidth());
    assertEquals(10, initial.getHeight());
    assertEquals(1, texture.numImageReaders());

    // Simulate the view being hidden under an opaque route while resizing 10 times, producing 2
    // frames at each intermediate size without acquireLatestImage() being called.
    for (int i = 1; i <= 10; i++) {
      int size = 10 + i * 10;
      texture.setSize(size, size);
      Surface s = texture.getSurface();
      for (int f = 0; f < 2; f++) {
        canvas = s.lockHardwareCanvas();
        canvas.drawARGB(255, 0, 255, 0);
        s.unlockCanvasAndPost(canvas);
        shadowMainLooper().idle();
      }
    }

    // Intermediate readers must have been pruned even though the initial reader is still pinned
    // by lastReaderDequeuedFrom, and only the newest reader's frames remain queued.
    assertEquals(2, texture.numImageReaders());
    assertEquals(2, texture.numImages());

    // Pop the covering route: the very first acquired frame is at the final 110x110 size, and
    // the pinned initial reader is now pruned.
    Image latest1 = texture.acquireLatestImage();
    assertNotNull(latest1);
    assertEquals(110, latest1.getWidth());
    assertEquals(110, latest1.getHeight());
    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());

    Image latest2 = texture.acquireLatestImage();
    assertNotNull(latest2);
    assertEquals(110, latest2.getWidth());
    assertEquals(110, latest2.getHeight());
    assertEquals(1, texture.numImageReaders());
    assertEquals(0, texture.numImages());

    assertNull(texture.acquireLatestImage());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerPrunesSupersededReaderImmediatelyWhenNeverDequeued() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    texture.setSize(2, 2);
    Surface oldSurface = texture.getSurface();
    for (int i = 0; i < 2; i++) {
      Canvas canvas = oldSurface.lockHardwareCanvas();
      canvas.drawARGB(255, 255, 0, 0);
      oldSurface.unlockCanvasAndPost(canvas);
      shadowMainLooper().idle();
    }
    assertEquals(1, texture.numImageReaders());
    assertEquals(2, texture.numImages());

    texture.setSize(6, 6);
    Surface newSurface = texture.getSurface();
    Canvas canvas = newSurface.lockHardwareCanvas();
    canvas.drawARGB(255, 0, 0, 255);
    newSurface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // Old reader had never been dequeued from, so it is pruned immediately once the 6x6 frame
    // arrives.
    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());

    Image produced = texture.acquireLatestImage();
    assertNotNull(produced);
    assertEquals(6, produced.getWidth());
    assertEquals(6, produced.getHeight());
    assertNull(texture.acquireLatestImage());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerDropsLateFrameFromSupersededReader() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Dequeue from the 1x1 reader so it stays open in imageReaderQueue.
    texture.setSize(1, 1);
    Surface oldSurface = texture.getSurface();
    Canvas canvas = oldSurface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    oldSurface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();
    Image first = texture.acquireLatestImage();
    assertNotNull(first);
    assertEquals(1, first.getWidth());

    // Resize to 4x4 and produce a frame on the new reader.
    texture.setSize(4, 4);
    Surface newSurface = texture.getSurface();
    canvas = newSurface.lockHardwareCanvas();
    canvas.drawARGB(255, 0, 255, 0);
    newSurface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();
    verify(flutterRenderer, times(2)).scheduleEngineFrame();

    // A late frame arrives on the superseded 1x1 surface after the 4x4 reader already produced.
    canvas = oldSurface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    oldSurface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // The late 1x1 frame must be dropped without queueing or scheduling an engine frame.
    verify(flutterRenderer, times(2)).scheduleEngineFrame();
    assertEquals(1, texture.numImages());

    Image next = texture.acquireLatestImage();
    assertNotNull(next);
    assertEquals(4, next.getWidth());
    assertEquals(4, next.getHeight());
    assertNull(texture.acquireLatestImage());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerIgnoresLateFrameOnAlreadyPrunedReader() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        spy((FlutterRenderer.ImageReaderSurfaceProducer) producer);
    texture.disableFenceForTest();

    ImageReader reader1 = mock(ImageReader.class);
    Surface surface1 = mock(Surface.class);
    when(surface1.isValid()).thenReturn(true);
    when(reader1.getSurface()).thenReturn(surface1);

    ImageReader reader2 = mock(ImageReader.class);
    Surface surface2 = mock(Surface.class);
    when(surface2.isValid()).thenReturn(true);
    when(reader2.getSurface()).thenReturn(surface2);

    when(texture.createImageReader()).thenReturn(reader1).thenReturn(reader2);

    // Register reader1 and enqueue a stale frame without dequeuing it.
    texture.setSize(2, 2);
    texture.getSurface();
    Image staleImage = mock(Image.class);
    texture.onImage(reader1, staleImage);
    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());

    // Resize to reader2 and produce a frame; staleImage must be closed and reader1 pruned.
    texture.setSize(4, 4);
    texture.getSurface();
    Image freshImage = mock(Image.class);
    texture.onImage(reader2, freshImage);
    verify(staleImage, times(1)).close();
    verify(reader1, times(1)).close();
    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    verify(flutterRenderer, times(2)).scheduleEngineFrame();

    // A late frame arriving for the already-pruned registered reader1 must be closed without
    // resurrecting reader1 or scheduling a frame.
    Image lateImage = mock(Image.class);
    texture.onImage(reader1, lateImage);
    verify(lateImage, times(1)).close();
    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    verify(flutterRenderer, times(2)).scheduleEngineFrame();
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerClosesLateImageFromPinnedSupersededReader() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        spy((FlutterRenderer.ImageReaderSurfaceProducer) producer);
    texture.disableFenceForTest();

    ImageReader reader1 = mock(ImageReader.class);
    Surface surface1 = mock(Surface.class);
    when(surface1.isValid()).thenReturn(true);
    when(reader1.getSurface()).thenReturn(surface1);

    ImageReader reader2 = mock(ImageReader.class);
    Surface surface2 = mock(Surface.class);
    when(surface2.isValid()).thenReturn(true);
    when(reader2.getSurface()).thenReturn(surface2);

    when(texture.createImageReader()).thenReturn(reader1).thenReturn(reader2);

    // Produce and dequeue on reader1 so reader1 stays pinned in imageReaderQueue.
    texture.setSize(2, 2);
    texture.getSurface();
    Image firstImage = mock(Image.class);
    texture.onImage(reader1, firstImage);
    assertEquals(firstImage, texture.acquireLatestImage());

    // Produce on reader2 so reader1 is superseded while still pinned in imageReaderQueue.
    texture.setSize(4, 4);
    texture.getSurface();
    Image secondImage = mock(Image.class);
    texture.onImage(reader2, secondImage);
    assertEquals(2, texture.numImageReaders());
    verify(flutterRenderer, times(2)).scheduleEngineFrame();

    // Deliver a late frame on the still-pinned superseded reader1: must close without queueing.
    Image lateImage = mock(Image.class);
    texture.onImage(reader1, lateImage);
    verify(lateImage, times(1)).close();
    verify(flutterRenderer, times(2)).scheduleEngineFrame();
    assertEquals(1, texture.numImages());
    assertEquals(secondImage, texture.acquireLatestImage());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerPreservesNewerInFlightReaderWhenOlderCallbackRuns() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Post 10x10 on reader A and 20x20 on reader B without idling the looper, then create tail C.
    texture.setSize(10, 10);
    Surface surfaceA = texture.getSurface();
    Canvas canvasA = surfaceA.lockHardwareCanvas();
    canvasA.drawARGB(255, 255, 0, 0);
    surfaceA.unlockCanvasAndPost(canvasA);

    texture.setSize(20, 20);
    Surface surfaceB = texture.getSurface();
    Canvas canvasB = surfaceB.lockHardwareCanvas();
    canvasB.drawARGB(255, 0, 255, 0);
    surfaceB.unlockCanvasAndPost(canvasB);

    texture.setSize(30, 30);
    Surface surfaceC = texture.getSurface();
    assertEquals(3, texture.numImageReaders());

    // A's callback runs first and must not prune empty B; B's callback then supersedes A.
    shadowMainLooper().idle();

    Image produced = texture.acquireLatestImage();
    assertNotNull(produced);
    assertEquals(20, produced.getWidth());
    assertEquals(20, produced.getHeight());
    assertNull(texture.acquireLatestImage());

    // Tail reader C must still be open and usable.
    Canvas canvasC = surfaceC.lockHardwareCanvas();
    canvasC.drawARGB(255, 0, 0, 255);
    surfaceC.unlockCanvasAndPost(canvasC);
    shadowMainLooper().idle();

    Image producedC = texture.acquireLatestImage();
    assertNotNull(producedC);
    assertEquals(30, producedC.getWidth());
    assertEquals(30, producedC.getHeight());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerPreservesInFlightReaderAcrossDequeue() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Reader A produces and delivers its callback.
    texture.setSize(10, 10);
    Surface surfaceA = texture.getSurface();
    Canvas canvasA = surfaceA.lockHardwareCanvas();
    canvasA.drawARGB(255, 255, 0, 0);
    surfaceA.unlockCanvasAndPost(canvasA);
    shadowMainLooper().idle();

    // Reader B has a frame in flight (callback not yet delivered) and reader C is created as tail.
    texture.setSize(20, 20);
    Surface surfaceB = texture.getSurface();
    Canvas canvasB = surfaceB.lockHardwareCanvas();
    canvasB.drawARGB(255, 0, 255, 0);
    surfaceB.unlockCanvasAndPost(canvasB);

    texture.setSize(30, 30);
    texture.getSurface();
    assertEquals(3, texture.numImageReaders());

    // Dequeue A (pinning A) and attempt another dequeue returning null while B is still in flight.
    Image producedA = texture.acquireLatestImage();
    assertNotNull(producedA);
    assertEquals(10, producedA.getWidth());
    assertNull(texture.acquireLatestImage());
    assertEquals(3, texture.numImageReaders());

    // Once B's callback runs, B must still be open and deliver its 20x20 frame.
    shadowMainLooper().idle();
    Image producedB = texture.acquireLatestImage();
    assertNotNull(producedB);
    assertEquals(20, producedB.getWidth());
    assertEquals(20, producedB.getHeight());
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerDoesNotStarveDuringContinuousResize() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Establish an initial pinned reader.
    texture.setSize(10, 10);
    Surface initialSurface = texture.getSurface();
    Canvas initialCanvas = initialSurface.lockHardwareCanvas();
    initialCanvas.drawARGB(255, 255, 0, 0);
    initialSurface.unlockCanvasAndPost(initialCanvas);
    shadowMainLooper().idle();
    Image initial = texture.acquireLatestImage();
    assertNotNull(initial);
    assertEquals(10, initial.getWidth());

    // Simulate 10 continuous resize steps where each frame's callback arrives 1 resize step late
    // (after the next size's reader is already queued and an intervening acquire returns null).
    int shownFrames = 0;
    for (int step = 1; step <= 10; step++) {
      int size = 10 + step;
      texture.setSize(size, size);
      Surface currentSurface = texture.getSurface();
      Canvas canvas = currentSurface.lockHardwareCanvas();
      canvas.drawARGB(255, 0, 255, 0);
      currentSurface.unlockCanvasAndPost(canvas);

      // Next resize starts before currentSurface's callback runs.
      texture.setSize(size + 1, size + 1);
      texture.getSurface();

      // An engine frame ticks while currentSurface's image is still in flight.
      assertNull(texture.acquireLatestImage());

      // Now currentSurface's callback delivers its image and must not have been pruned.
      shadowMainLooper().idle();
      Image frame = texture.acquireLatestImage();
      assertNotNull("Frame dropped at resize step " + step, frame);
      assertEquals(size, frame.getWidth());
      assertEquals(size, frame.getHeight());
      shownFrames++;
    }
    assertEquals(10, shownFrames);
    texture.release();
  }

  @Test
  public void ImageReaderSurfaceProducerDequeueManyImages() {
    // Demonstrates maximum dequeued image count.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();

    // Give the texture an initial size.
    texture.setSize(1, 1);

    Surface surface = texture.getSurface();
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // Acquire first frame.
    Image produced = texture.acquireLatestImage();
    assertNotNull(produced);
    assertEquals(1, texture.pendingDequeuedImages());

    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // 2
    produced = texture.acquireLatestImage();
    assertEquals(2, texture.pendingDequeuedImages());

    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // 3
    produced = texture.acquireLatestImage();
    assertEquals(3, texture.pendingDequeuedImages());

    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // 4
    produced = texture.acquireLatestImage();
    assertEquals(3, texture.pendingDequeuedImages());
  }

  @Test
  public void ImageReaderSurfaceProducerTrimMemoryCallback() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;

    texture.disableFenceForTest();

    // Returns a null image when one hasn't been produced.
    assertNull(texture.acquireLatestImage());

    // Give the texture an initial size.
    texture.setSize(1, 1);

    // Grab the surface so we can render a frame at 1x1 after resizing.
    Surface surface = texture.getSurface();
    assertNotNull(surface);
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run, this will produce a single frame.
    shadowMainLooper().idle();

    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());

    // Invoke the onTrimMemory callback with level 0.
    // This should do nothing.
    texture.onTrimMemory(0);
    shadowMainLooper().idle();

    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    assertEquals(0, texture.numTrims());

    // Invoke the onTrimMemory callback with level 40.
    // This should result in a trim.
    texture.onTrimMemory(TRIM_MEMORY_BACKGROUND);
    shadowMainLooper().idle();

    assertEquals(0, texture.numImageReaders());
    assertEquals(0, texture.numImages());
    assertEquals(1, texture.numTrims());

    // Request the surface, this should result in a new image reader.
    surface = texture.getSurface();
    assertEquals(1, texture.numImageReaders());
    assertEquals(0, texture.numImages());
    assertEquals(1, texture.numTrims());

    // Render an image.
    canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);

    // Let callbacks run, this will produce a single frame.
    shadowMainLooper().idle();

    assertEquals(1, texture.numImageReaders());
    assertEquals(1, texture.numImages());
    assertEquals(1, texture.numTrims());
  }

  // A 0x0 ImageReader is a runtime error.
  @Test
  public void ImageReaderSurfaceProducerClampsWidthAndHeightTo1() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

    // Default values.
    assertEquals(1, producer.getWidth());
    assertEquals(1, producer.getHeight());

    // Try setting width and height to 0.
    producer.setSize(0, 0);

    // Ensure we can still create/get a surface without an exception being raised.
    assertNotNull(producer.getSurface());

    // Expect clamp to 1.
    assertEquals(1, producer.getWidth());
    assertEquals(1, producer.getHeight());
  }

  @Test
  public void SurfaceTextureSurfaceProducerCreatesAConnectedTexture() {
    // Force creating a SurfaceTextureSurfaceProducer regardless of Android API version.
    Surface fakeSurface = mock(Surface.class);
    try {
      FlutterRenderer.debugForceSurfaceProducerGlTextures = true;
      FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
      TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

      flutterRenderer.startRenderingToSurface(fakeSurface, false);

      // Verify behavior under test.
      assertEquals(0, producer.id());
      verify(fakeFlutterJNI, times(1)).registerTexture(eq(producer.id()), any());
    } finally {
      FlutterRenderer.debugForceSurfaceProducerGlTextures = false;
    }
  }

  @Test
  public void SurfaceTextureSurfaceProducerDoesNotCropOrRotate() {
    try {
      FlutterRenderer.debugForceSurfaceProducerGlTextures = true;
      FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
      TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

      assertTrue(producer.handlesCropAndRotation());
    } finally {
      FlutterRenderer.debugForceSurfaceProducerGlTextures = false;
    }
  }

  @Test
  @Config(sdk = 29)
  public void createSurfaceProducer_usesSurfaceTextureWhenHardwareBufferDefect() {
    // Setup: Simulate a Huawei device on API 29 where HardwareBuffer has known defects.
    // See: https://github.com/flutter/flutter/issues/166481
    ShadowBuild.setManufacturer("HUAWEI");

    // Execute the behavior under test.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

    // Verify: Should return SurfaceTextureSurfaceProducer instead of ImageReaderSurfaceProducer.
    assertTrue(
        "Expected SurfaceTextureSurfaceProducer on Huawei API <= 29 due to HardwareBuffer defect causing video playback failures",
        producer instanceof SurfaceTextureSurfaceProducer);
  }

  @Test
  @Config(sdk = 29)
  public void createSurfaceProducer_resetInBackgroundKeepsHardwareBufferDefectFallback() {
    // Plugins can also ask for resetInBackground, they must keep the #166481 fallback.
    ShadowBuild.setManufacturer("HUAWEI");

    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createSurfaceProducer(TextureRegistry.SurfaceLifecycle.resetInBackground);

    assertTrue(producer instanceof SurfaceTextureSurfaceProducer);
  }

  @Test
  @Config(sdk = 29)
  public void createPlatformViewSurfaceProducer_usesImageReaderWhenHardwareBufferDefect() {
    // See https://github.com/flutter/flutter/issues/188303.
    ShadowBuild.setManufacturer("HUAWEI");

    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createPlatformViewSurfaceProducer(
            TextureRegistry.SurfaceLifecycle.resetInBackground);

    assertTrue(producer instanceof FlutterRenderer.ImageReaderSurfaceProducer);
  }

  @Test
  @Config(sdk = 28)
  public void createPlatformViewSurfaceProducer_usesSurfaceTextureBelowApi29() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createPlatformViewSurfaceProducer(
            TextureRegistry.SurfaceLifecycle.resetInBackground);

    assertTrue(producer instanceof SurfaceTextureSurfaceProducer);
  }

  @Test
  public void ImageReaderSurfaceProducerDoesNotCropOrRotate() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

    assertFalse(producer.handlesCropAndRotation());
  }

  @Test
  @SuppressWarnings({"deprecation", "removal"})
  public void ImageReaderSurfaceProducerIsCleanedUpOnTrimMemory() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createSurfaceProducer(TextureRegistry.SurfaceLifecycle.resetInBackground);

    // Create and set a mock callback.
    TextureRegistry.SurfaceProducer.Callback callback =
        mock(TextureRegistry.SurfaceProducer.Callback.class);
    producer.setCallback(callback);

    // Trim memory.
    flutterRenderer.onTrimMemory(TRIM_MEMORY_BACKGROUND);

    // Verify.
    verify(callback).onSurfaceCleanup();
  }

  private static class TestSurfaceState {
    Surface beingDestroyed;
  }

  @Test
  public void ImageReaderSurfaceProducerSignalsCleanupBeforeDestroying() throws Exception {
    // Regression test for https://github.com/flutter/flutter/issues/160933.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createSurfaceProducer(TextureRegistry.SurfaceLifecycle.resetInBackground);

    // Ensure the callbacks were actually called.
    // Note this needs to be an object in order to be accessed in the callback.
    final TestSurfaceState state = new TestSurfaceState();
    state.beingDestroyed = producer.getSurface();

    // Create and set a callback that ensures the surface is not yet released.
    CountDownLatch latch = new CountDownLatch(1);
    producer.setCallback(
        new TextureRegistry.SurfaceProducer.Callback() {
          @Override
          public void onSurfaceCleanup() {
            state.beingDestroyed = producer.getSurface();
            assertTrue("Not released yet", state.beingDestroyed.isValid());

            state.beingDestroyed.release();
            latch.countDown();
          }
        });

    // Trim.
    flutterRenderer.onTrimMemory(TRIM_MEMORY_BACKGROUND);
    latch.await();

    // Destroy.
    assertFalse("Should be destroyed", state.beingDestroyed.isValid());
  }

  @Test
  @SuppressWarnings({"deprecation", "removal"})
  public void ImageReaderSurfaceProducerSignalsCleanupCallsDestroy() throws Exception {
    CountDownLatch latch = new CountDownLatch(1);
    TextureRegistry.SurfaceProducer.Callback callback =
        new TextureRegistry.SurfaceProducer.Callback() {
          @Override
          public void onSurfaceDestroyed() {
            latch.countDown();
          }
        };

    // Tests that cleanup, if not provided, just calls destroyed.
    callback.onSurfaceCleanup();
    latch.await();
  }

  @Test
  @SuppressWarnings({"deprecation", "removal"})
  public void ImageReaderSurfaceProducerUnsubscribesWhenReleased() {
    // Regression test for https://github.com/flutter/flutter/issues/156434.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    TextureRegistry.SurfaceProducer producer =
        flutterRenderer.createSurfaceProducer(TextureRegistry.SurfaceLifecycle.resetInBackground);

    // Create and set a mock callback.
    TextureRegistry.SurfaceProducer.Callback callback =
        mock(TextureRegistry.SurfaceProducer.Callback.class);
    producer.setCallback(callback);

    // Release the surface.
    producer.release();

    // Call trim memory.
    flutterRenderer.onTrimMemory(TRIM_MEMORY_BACKGROUND);

    // Verify was not called.
    verify(callback, never()).onSurfaceCleanup();
    verify(callback, never()).onSurfaceDestroyed();
  }

  @Test
  public void ImageReaderSurfaceProducerSchedulesFrameIfQueueNotEmpty() throws Exception {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();
    texture.setSize(1, 1);

    // Render two frames.
    for (int i = 0; i < 2; i++) {
      Surface surface = texture.getSurface();
      assertNotNull(surface);
      Canvas canvas = surface.lockHardwareCanvas();
      canvas.drawARGB(255, 255, 0, 0);
      surface.unlockCanvasAndPost(canvas);
      shadowMainLooper().idle();
    }

    // Each enqueue of an image should result in a call to scheduleEngineFrame.
    verify(flutterRenderer, times(2)).scheduleEngineFrame();

    // Consume the first image.
    Image image = texture.acquireLatestImage();
    shadowMainLooper().idle();

    // The dequeue should call scheduleEngineFrame because another image
    // remains in the queue.
    verify(flutterRenderer, times(3)).scheduleEngineFrame();

    // Consume the second image.
    image = texture.acquireLatestImage();
    shadowMainLooper().idle();

    // The dequeue should not call scheduleEngineFrame because the queue
    // is now empty.
    verify(flutterRenderer, times(3)).scheduleEngineFrame();
  }

  @Test
  public void itDoesNotScheduleFramesOnADetachedFlutterJNI() {
    // Setup the test.
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();

    // While attached the frame request is forwarded.
    flutterRenderer.scheduleEngineFrame();
    verify(fakeFlutterJNI, times(1)).scheduleFrame();

    // Execute the behavior under test.
    engineRule.setJniIsAttached(false);
    flutterRenderer.scheduleEngineFrame();

    // Verify the behavior under test: still only the call made while attached.
    verify(fakeFlutterJNI, times(1)).scheduleFrame();
  }

  @Test
  public void ImageReaderSurfaceProducerDoesNotScheduleFrameWhenDetached() throws Exception {
    // Regression test for https://github.com/flutter/flutter/issues/188300.
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer texture =
        (FlutterRenderer.ImageReaderSurfaceProducer) producer;
    texture.disableFenceForTest();
    texture.setSize(1, 1);

    // The engine detaches, e.g. because the Activity was destroyed, while this producer still has
    // a frame in flight.
    engineRule.setJniIsAttached(false);

    // Render a frame. The ImageReader callback is delivered on the platform thread and reaches
    // scheduleEngineFrame after the detach.
    Surface surface = texture.getSurface();
    assertNotNull(surface);
    Canvas canvas = surface.lockHardwareCanvas();
    canvas.drawARGB(255, 255, 0, 0);
    surface.unlockCanvasAndPost(canvas);
    shadowMainLooper().idle();

    // The image still reaches scheduleEngineFrame, ...
    verify(flutterRenderer, times(1)).scheduleEngineFrame();
    // ... but it must not be forwarded to the detached FlutterJNI, which would throw.
    verify(fakeFlutterJNI, never()).scheduleFrame();
  }

  @Test
  public void getSurface_doesNotReturnInvalidSurface() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer spyImageReaderSurfaceProducer =
        spy((FlutterRenderer.ImageReaderSurfaceProducer) producer);
    ImageReader mockImageReader = mock(ImageReader.class);
    ImageReader mockSecondImageReader = mock(ImageReader.class);
    Surface firstMockSurface = mock(Surface.class);
    Surface secondMockSurface = mock(Surface.class);

    when(mockImageReader.getSurface()).thenReturn(firstMockSurface);
    when(mockSecondImageReader.getSurface()).thenReturn(secondMockSurface);
    when(firstMockSurface.isValid()).thenReturn(false);
    when(spyImageReaderSurfaceProducer.createImageReader())
        .thenReturn(mockImageReader)
        .thenReturn(mockSecondImageReader);

    Surface firstSurface = spyImageReaderSurfaceProducer.getSurface();
    Surface secondSurface = spyImageReaderSurfaceProducer.getSurface();

    assertNotEquals(firstSurface, secondSurface);
    assertEquals(firstSurface, firstMockSurface);
    assertEquals(secondSurface, secondMockSurface);
  }

  @Test
  public void getSurface_consecutiveCallsReturnSameSurfaceIfStillValid() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer spyImageReaderSurfaceProducer =
        spy((FlutterRenderer.ImageReaderSurfaceProducer) producer);
    ImageReader mockImageReader = mock(ImageReader.class);
    Surface mockSurface = mock(Surface.class);

    when(mockSurface.isValid()).thenReturn(true);
    when(mockImageReader.getSurface()).thenReturn(mockSurface);
    when(spyImageReaderSurfaceProducer.createImageReader()).thenReturn(mockImageReader);

    Surface firstSurface = spyImageReaderSurfaceProducer.getSurface();
    Surface secondSurface = spyImageReaderSurfaceProducer.getSurface();

    assertEquals(firstSurface, secondSurface);
    assertEquals(firstSurface, mockSurface);
  }

  @Test
  public void getForcedNewSurface_returnsNewSurface() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

    Surface firstSurface = producer.getSurface();
    Surface secondSurface = producer.getForcedNewSurface();

    assertNotEquals(firstSurface, secondSurface);
  }

  @Test
  public void getSurface_doesNotReturnNewSurface() {
    FlutterRenderer flutterRenderer = spy(engineRule.getFlutterEngine().getRenderer());
    TextureRegistry.SurfaceProducer producer = flutterRenderer.createSurfaceProducer();

    Surface firstSurface = producer.getSurface();
    Surface secondSurface = producer.getSurface();

    assertEquals(firstSurface, secondSurface);
  }

  @Test
  public void restoreSurfaceProducers_restoresImageReaderSurfaceProducersAsIfApplicationResumed() {
    FlutterRenderer flutterRenderer = engineRule.getFlutterEngine().getRenderer();
    FlutterRenderer.ImageReaderSurfaceProducer imageReaderProducer1 =
        (FlutterRenderer.ImageReaderSurfaceProducer) flutterRenderer.createSurfaceProducer();
    FlutterRenderer.ImageReaderSurfaceProducer imageReaderProducer2 =
        (FlutterRenderer.ImageReaderSurfaceProducer) flutterRenderer.createSurfaceProducer();
    imageReaderProducer1.callback = mock(TextureRegistry.SurfaceProducer.Callback.class);
    imageReaderProducer2.callback = mock(TextureRegistry.SurfaceProducer.Callback.class);
    imageReaderProducer1.notifiedDestroy = true;
    imageReaderProducer2.notifiedDestroy = true;

    flutterRenderer.restoreSurfaceProducers();

    verify(imageReaderProducer1.callback).onSurfaceAvailable();
    verify(imageReaderProducer2.callback).onSurfaceAvailable();
    assertFalse(imageReaderProducer1.notifiedDestroy);
    assertFalse(imageReaderProducer2.notifiedDestroy);
  }

  @Test
  public void waitOnFence_closesFence() throws Exception {
    FlutterRenderer.ImageReaderSurfaceProducer producer =
        (FlutterRenderer.ImageReaderSurfaceProducer)
            engineRule.getFlutterEngine().getRenderer().createSurfaceProducer();
    Image image = mock(Image.class);
    SyncFence fence = mock(SyncFence.class);
    when(image.getFence()).thenReturn(fence);
    producer.waitOnFence(image);
    verify(fence, times(1)).close();
  }
}

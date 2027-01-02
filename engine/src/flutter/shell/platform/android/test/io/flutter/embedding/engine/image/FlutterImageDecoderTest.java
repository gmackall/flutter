// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.image;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;

import android.graphics.Bitmap;
import androidx.exifinterface.media.ExifInterface;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.Build;
import io.flutter.embedding.engine.FlutterJNI;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;
import org.junit.runner.RunWith;
import org.robolectric.annotation.Config;

/** Unit tests for {@link FlutterImageDecoder}. */
@RunWith(AndroidJUnit4.class)
@Config(minSdk = Build.API_LEVELS.API_28)
public class FlutterImageDecoderTest {

  @Rule public TemporaryFolder temporaryFolder = new TemporaryFolder();

  private byte[] createJpegWithOrientation(int orientation) throws IOException {
    File tempFile = temporaryFolder.newFile();
    Bitmap bitmap = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
    try (FileOutputStream fos = new FileOutputStream(tempFile)) {
      bitmap.compress(Bitmap.CompressFormat.JPEG, 90, fos);
    }
    bitmap.recycle();

    ExifInterface exifInterface = new ExifInterface(tempFile.getAbsolutePath());
    exifInterface.setAttribute(ExifInterface.TAG_ORIENTATION, String.valueOf(orientation));
    exifInterface.saveAttributes();
    return Files.readAllBytes(tempFile.toPath());
  }

  @Test
  public void getExifOrientation_readsOrientationAndPreservesBufferPosition() throws IOException {
    byte[] jpeg = createJpegWithOrientation(ExifInterface.ORIENTATION_FLIP_HORIZONTAL);
    byte[] prefixed = new byte[jpeg.length + 3];
    System.arraycopy(jpeg, 0, prefixed, 3, jpeg.length);
    ByteBuffer buffer = ByteBuffer.wrap(prefixed);
    buffer.position(3);

    assertEquals(
        ExifInterface.ORIENTATION_FLIP_HORIZONTAL, FlutterImageDecoder.getExifOrientation(buffer));
    assertEquals(3, buffer.position());
  }

  @Test
  public void getExifOrientation_returnsUndefinedForInvalidOrEmptyBuffer() {
    assertEquals(
        ExifInterface.ORIENTATION_UNDEFINED,
        FlutterImageDecoder.getExifOrientation(ByteBuffer.wrap(new byte[] {1, 2, 3, 4})));
    assertEquals(
        ExifInterface.ORIENTATION_UNDEFINED,
        FlutterImageDecoder.getExifOrientation(ByteBuffer.allocate(0)));
  }

  @Test
  public void flutterJniGetImageExifOrientation_delegatesToDecoder() throws IOException {
    byte[] jpeg = createJpegWithOrientation(ExifInterface.ORIENTATION_TRANSPOSE);
    ByteBuffer direct = ByteBuffer.allocateDirect(jpeg.length);
    direct.put(jpeg);
    direct.flip();

    assertEquals(ExifInterface.ORIENTATION_TRANSPOSE, FlutterJNI.getImageExifOrientation(direct));
    assertEquals(0, direct.position());
  }

  @Test
  public void getExifOrientation_respectsPositionAndLimitForHeapAndDirectBuffers()
      throws IOException {
    byte[] jpeg = createJpegWithOrientation(ExifInterface.ORIENTATION_FLIP_VERTICAL);
    int prefix = 5;
    int suffix = 7;

    ByteBuffer heap = ByteBuffer.allocate(prefix + jpeg.length + suffix);
    heap.position(prefix);
    heap.put(jpeg);
    heap.put(new byte[] {1, 2, 3, 4, 5, 6, 7});
    heap.position(prefix);
    heap.limit(prefix + jpeg.length);
    assertEquals(
        ExifInterface.ORIENTATION_FLIP_VERTICAL, FlutterImageDecoder.getExifOrientation(heap));
    assertEquals(prefix, heap.position());
    assertEquals(prefix + jpeg.length, heap.limit());

    ByteBuffer direct = ByteBuffer.allocateDirect(prefix + jpeg.length + suffix);
    direct.position(prefix);
    direct.put(jpeg);
    direct.put(new byte[] {9, 8, 7, 6, 5, 4, 3});
    direct.position(prefix);
    direct.limit(prefix + jpeg.length);
    assertEquals(
        ExifInterface.ORIENTATION_FLIP_VERTICAL, FlutterImageDecoder.getExifOrientation(direct));
    assertEquals(prefix, direct.position());
    assertEquals(prefix + jpeg.length, direct.limit());
  }

  @Test
  public void byteBufferInputStream_supportsReadSkipMarkResetAndBounds() throws IOException {
    ByteBuffer buf = ByteBuffer.wrap(new byte[] {99, 10, (byte) 0xFE, 30, 40, 88});
    buf.position(1);
    buf.limit(5);
    FlutterImageDecoder.ByteBufferInputStream stream =
        new FlutterImageDecoder.ByteBufferInputStream(buf.duplicate());

    assertTrue(stream.markSupported());
    assertEquals(4, stream.available());
    assertThrows(IOException.class, stream::reset);
    assertThrows(IndexOutOfBoundsException.class, () -> stream.read(new byte[2], -1, 1));
    assertThrows(IndexOutOfBoundsException.class, () -> stream.read(new byte[2], 1, 2));
    assertEquals(0, stream.read(new byte[2], 0, 0));

    assertEquals(10, stream.read());
    stream.mark(10);
    assertEquals(0xFE, stream.read());
    assertEquals(1, stream.skip(1));
    assertEquals(0, stream.skip(-3));
    stream.reset();

    byte[] out = new byte[4];
    assertEquals(3, stream.read(out, 0, 4));
    assertArrayEquals(new byte[] {(byte) 0xFE, 30, 40, 0}, out);
    assertEquals(0, stream.read(out, 0, 0));
    assertEquals(-1, stream.read());
    assertEquals(-1, stream.read(out, 0, 1));
    assertEquals(1, buf.position());
    assertEquals(5, buf.limit());
  }
}

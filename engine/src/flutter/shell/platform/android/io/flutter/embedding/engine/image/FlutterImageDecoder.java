// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.image;

import static io.flutter.Build.API_LEVELS;

import android.graphics.Bitmap;
import android.os.Build;
import androidx.annotation.NonNull;
import androidx.annotation.RequiresApi;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;

interface ImageDecoder {
  Bitmap decodeImage(ByteBuffer buffer, Metadata metadata);
}

/**
 * Decodes images from a {@link ByteBuffer}.
 *
 * <p>This class selects the appropriate decoder implementation based on the image format and
 * Android API level.
 */
@RequiresApi(io.flutter.Build.API_LEVELS.API_28)
public class FlutterImageDecoder {

  /** A listener to be notified when image header information has been parsed. */
  public interface HeaderListener {
    /**
     * Callback invoked when the image dimensions are available.
     *
     * @param width The width of the image.
     * @param height The height of the image.
     */
    void onImageHeader(int width, int height);
  }

  /**
   * Decodes an image from the given {@link ByteBuffer}.
   *
   * @param buffer The {@link ByteBuffer} containing the encoded image.
   * @param headerListener A listener to receive image header information.
   * @return The decoded {@link Bitmap}, or null if decoding fails.
   */
  public static Bitmap decodeImage(
      @NonNull ByteBuffer buffer, @NonNull HeaderListener headerListener) {
    Metadata metadata = Metadata.create(buffer, headerListener);
    ImageDecoder impl = null;
    if (metadata.isHeif()) {
      if (Build.VERSION.SDK_INT == API_LEVELS.API_36) {
        impl = new ImageDecoderHeifApi36Impl();
      } else if (Build.VERSION.SDK_INT < API_LEVELS.API_36) {
        impl = new ImageDecoderHeifPre36Impl();
      }
    }
    if (impl == null) {
      impl = new ImageDecoderDefaultImpl(headerListener);
    }
    return impl.decodeImage(buffer, metadata);
  }

  /**
   * Returns the EXIF orientation for the given encoded image buffer, or {@code 0} if it cannot be
   * read.
   */
  public static int getExifOrientation(@NonNull ByteBuffer buffer) {
    Metadata metadata = new Metadata();
    try (InputStream stream = new ByteBufferInputStream(buffer.duplicate())) {
      ExifMetadataReader.read(stream, metadata);
    } catch (IOException | RuntimeException e) {
      return 0;
    }
    return metadata.orientation;
  }

  static final class ByteBufferInputStream extends InputStream {
    private final ByteBuffer buffer;
    private int markPosition = -1;

    ByteBufferInputStream(@NonNull ByteBuffer buffer) {
      this.buffer = buffer;
    }

    @Override
    public int available() {
      return buffer.remaining();
    }

    @Override
    public int read() {
      return buffer.hasRemaining() ? (buffer.get() & 0xFF) : -1;
    }

    @Override
    public int read(@NonNull byte[] b, int off, int len) {
      if (off < 0 || len < 0 || len > b.length - off) {
        throw new IndexOutOfBoundsException();
      }
      if (len == 0) {
        return 0;
      }
      if (!buffer.hasRemaining()) {
        return -1;
      }
      int count = Math.min(len, buffer.remaining());
      buffer.get(b, off, count);
      return count;
    }

    @Override
    public long skip(long n) {
      if (n <= 0) {
        return 0;
      }
      int count = (int) Math.min(n, buffer.remaining());
      buffer.position(buffer.position() + count);
      return count;
    }

    @Override
    public boolean markSupported() {
      return true;
    }

    @Override
    public synchronized void mark(int readlimit) {
      markPosition = buffer.position();
    }

    @Override
    public synchronized void reset() throws IOException {
      if (markPosition < 0) {
        throw new IOException("Mark not set");
      }
      buffer.position(markPosition);
    }
  }
}

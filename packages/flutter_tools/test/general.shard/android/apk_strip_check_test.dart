// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:convert';
import 'dart:io' as io;
import 'dart:typed_data';

import 'package:archive/archive.dart';
import 'package:file/memory.dart';
import 'package:flutter_tools/src/android/android_sdk.dart';
import 'package:flutter_tools/src/android/apk_strip_check.dart';
import 'package:flutter_tools/src/android/gradle_utils.dart' as gradle_utils;
import 'package:flutter_tools/src/base/error_handling_io.dart';
import 'package:flutter_tools/src/base/file_system.dart';
import 'package:flutter_tools/src/base/logger.dart';
import 'package:flutter_tools/src/base/platform.dart';
import 'package:flutter_tools/src/base/utils.dart';
import 'package:flutter_tools/src/project.dart';
import 'package:test/fake.dart';

import '../../src/common.dart';

const _kModulePubspec = '''
name: test_module
flutter:
  module:
    androidPackage: com.example.module
    androidX: true
''';

void _disableWindowsRetryBackoffs() {
  final List<Duration>? original = overrideWindowsRetryBackoffs;
  overrideWindowsRetryBackoffs = const <Duration>[];
  addTearDown(() {
    overrideWindowsRetryBackoffs = original;
  });
}

List<int> _encodeZip(Map<String, List<int>> entries, {bool compress = true, String? comment}) {
  final archive = Archive()..comment = comment;
  for (final MapEntry<String, List<int>> entry in entries.entries) {
    archive.addFile(ArchiveFile(entry.key, entry.value.length, entry.value)..compress = compress);
  }
  return ZipEncoder().encode(archive)!;
}

/// Builds a minimal ZIP containing only raw prefix bytes (e.g. local headers
/// or an APK Signing Block gap), synthetic Central Directory headers, and an
/// optional ZIP64 EOCD + EOCD + comment.
Uint8List _buildSyntheticZip({
  required List<({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})> entries,
  int prefixBytes = 0,
  List<int> commentBytes = const <int>[],
  bool forceZip64Eocd = false,
  int? overrideCdOffset,
  int? overrideCdSize,
  bool truncateLastHeader = false,
}) {
  final out = BytesBuilder();
  if (prefixBytes > 0) {
    out.add(Uint8List(prefixBytes));
  }
  final int cdStart = out.length;
  for (final entry in entries) {
    final Uint8List extra;
    final int headerUncompressed;
    if (entry.useZip64Extra) {
      headerUncompressed = 0xFFFFFFFF;
      final extraData = ByteData(12)
        ..setUint16(0, 1, Endian.little)
        ..setUint16(2, 8, Endian.little)
        ..setUint64(4, entry.uncompressedSize, Endian.little);
      extra = extraData.buffer.asUint8List();
    } else {
      headerUncompressed = entry.uncompressedSize;
      extra = Uint8List(0);
    }
    final hdr = ByteData(46)
      ..setUint32(0, ZipFileHeader.SIGNATURE, Endian.little)
      ..setUint16(4, 45, Endian.little)
      ..setUint16(6, 45, Endian.little)
      ..setUint32(20, 0, Endian.little)
      ..setUint32(24, headerUncompressed, Endian.little)
      ..setUint16(28, entry.nameBytes.length, Endian.little)
      ..setUint16(30, extra.length, Endian.little)
      ..setUint16(32, 0, Endian.little);
    out.add(hdr.buffer.asUint8List());
    out.add(entry.nameBytes);
    out.add(extra);
  }
  if (truncateLastHeader) {
    // Append a valid header signature followed by too few bytes so ZipFileHeader throws RangeError.
    final short = ByteData(10)..setUint32(0, ZipFileHeader.SIGNATURE, Endian.little);
    out.add(short.buffer.asUint8List());
  }
  final int actualCdSize = out.length - cdStart;
  final int cdOffset = overrideCdOffset ?? cdStart;
  final int cdSize = overrideCdSize ?? actualCdSize;

  if (forceZip64Eocd) {
    final int zip64Offset = out.length;
    final rec = ByteData(56)
      ..setUint32(0, ZipDirectory.zip64EocdSignature, Endian.little)
      ..setUint64(4, 44, Endian.little)
      ..setUint16(12, 45, Endian.little)
      ..setUint16(14, 45, Endian.little)
      ..setUint32(16, 0, Endian.little)
      ..setUint32(20, 0, Endian.little)
      ..setUint64(24, entries.length, Endian.little)
      ..setUint64(32, entries.length, Endian.little)
      ..setUint64(40, cdSize, Endian.little)
      ..setUint64(48, cdOffset, Endian.little);
    out.add(rec.buffer.asUint8List());
    final loc = ByteData(20)
      ..setUint32(0, ZipDirectory.zip64EocdLocatorSignature, Endian.little)
      ..setUint32(4, 0, Endian.little)
      ..setUint64(8, zip64Offset, Endian.little)
      ..setUint32(16, 1, Endian.little);
    out.add(loc.buffer.asUint8List());
  }

  final eocd = ByteData(22)
    ..setUint32(0, ZipDirectory.eocdLocatorSignature, Endian.little)
    ..setUint16(4, 0, Endian.little)
    ..setUint16(6, 0, Endian.little)
    ..setUint16(8, forceZip64Eocd ? 0xFFFF : entries.length, Endian.little)
    ..setUint16(10, forceZip64Eocd ? 0xFFFF : entries.length, Endian.little)
    ..setUint32(12, forceZip64Eocd ? 0xFFFFFFFF : cdSize, Endian.little)
    ..setUint32(16, forceZip64Eocd ? 0xFFFFFFFF : cdOffset, Endian.little)
    ..setUint16(20, commentBytes.length, Endian.little);
  out.add(eocd.buffer.asUint8List());
  out.add(commentBytes);
  return out.toBytes();
}

AndroidSdk _fakeSdk(Directory dir) => _FakeAndroidSdk(dir);

void _createNdk(Directory sdkDir, String version) {
  sdkDir
      .childDirectory('ndk')
      .childDirectory(version)
      .childFile('source.properties')
      .createSync(recursive: true);
}

void main() {
  group('installed NDK version helpers', () {
    test('returns empty list when ndk directory does not exist', () {
      final fs = MemoryFileSystem.test();
      expect(gradle_utils.listInstalledNdkVersions(_fakeSdk(fs.directory('/sdk'))), isEmpty);
      expect(gradle_utils.tryGetInstalledNdkVersions(_fakeSdk(fs.directory('/sdk'))), isEmpty);
    });

    test('returns sorted versions with source.properties and ignores files/incomplete dirs', () {
      final fs = MemoryFileSystem.test();
      final Directory sdkDir = fs.directory('/sdk');
      _createNdk(sdkDir, '29.0.13846066');
      _createNdk(sdkDir, '27.0.12077973');
      sdkDir.childDirectory('ndk').childDirectory('28.0.0-bad').createSync(recursive: true);
      sdkDir.childDirectory('ndk').childFile('stray').createSync(recursive: true);

      const expected = <String>['27.0.12077973', '29.0.13846066'];
      expect(gradle_utils.listInstalledNdkVersions(_fakeSdk(sdkDir)), expected);
      expect(gradle_utils.tryGetInstalledNdkVersions(_fakeSdk(sdkDir)), expected);
    });

    test('listInstalledNdkVersions throws while tryGetInstalledNdkVersions returns null', () {
      _disableWindowsRetryBackoffs();
      var existsThrew = false;
      final existsDelegate = MemoryFileSystem.test(
        opHandle: (String context, FileSystemOp op) {
          if (context == '/sdk/ndk' && op == FileSystemOp.exists) {
            existsThrew = true;
            throw const FileSystemException(
              'Access denied',
              '/sdk/ndk',
              OSError('Access denied', kSystemCodeAccessDenied),
            );
          }
        },
      );
      final existsFs = ErrorHandlingFileSystem(
        delegate: existsDelegate,
        platform: FakePlatform(operatingSystem: 'windows'),
      );
      expect(
        () => gradle_utils.listInstalledNdkVersions(_fakeSdk(existsFs.directory('/sdk'))),
        throwsToolExit(),
      );
      existsThrew = false;
      final existsLogger = BufferLogger.test();
      expect(
        gradle_utils.tryGetInstalledNdkVersions(
          _fakeSdk(existsFs.directory('/sdk')),
          logger: existsLogger,
        ),
        isNull,
      );
      expect(existsThrew, isTrue);
      expect(existsLogger.traceText, contains('Unable to list Android NDK directory'));

      final listBase = MemoryFileSystem.test();
      listBase.directory('/sdk/ndk').createSync(recursive: true);
      final listDelegate = _ThrowingFs(listBase, failListPath: '/sdk/ndk');
      final listFs = ErrorHandlingFileSystem(
        delegate: listDelegate,
        platform: FakePlatform(operatingSystem: 'windows'),
      );
      expect(
        () => gradle_utils.listInstalledNdkVersions(_fakeSdk(listFs.directory('/sdk'))),
        throwsToolExit(),
      );
      listDelegate.listThrew = false;
      final listLogger = BufferLogger.test();
      expect(
        gradle_utils.tryGetInstalledNdkVersions(
          _fakeSdk(listFs.directory('/sdk')),
          logger: listLogger,
        ),
        isNull,
      );
      expect(listDelegate.listThrew, isTrue);
      expect(listLogger.traceText, contains('Unable to list Android NDK directory'));
    });

    test('tryGetInstalledNdkVersions skips unreadable subdirectory while keeping siblings', () {
      _disableWindowsRetryBackoffs();
      final delegate = MemoryFileSystem.test(
        opHandle: (String context, FileSystemOp op) {
          if (context == '/sdk/ndk/27.0.0/source.properties' && op == FileSystemOp.exists) {
            throw const FileSystemException(
              'Access denied',
              '/sdk/ndk/27.0.0/source.properties',
              OSError('Access denied', kSystemCodeAccessDenied),
            );
          }
        },
      );
      delegate.directory('/sdk/ndk/27.0.0').createSync(recursive: true);
      _createNdk(delegate.directory('/sdk'), '28.2.13676358');
      final fs = ErrorHandlingFileSystem(
        delegate: delegate,
        platform: FakePlatform(operatingSystem: 'windows'),
      );
      final logger = BufferLogger.test();

      expect(
        gradle_utils.tryGetInstalledNdkVersions(_fakeSdk(fs.directory('/sdk')), logger: logger),
        <String>['28.2.13676358'],
      );
      expect(logger.traceText, contains('Unable to inspect Android NDK directory'));
    });
  });

  group('findOversizedLibFlutterEntries', () {
    test('checks threshold boundary for stored and deflated entries and sorts results', () {
      final fs = MemoryFileSystem.test();
      // 4096 zero bytes deflate to well under 2048 bytes; verifies uncompressedSize is used.
      final File deflatedApk = fs.file('/deflated.apk')
        ..writeAsBytesSync(
          _encodeZip(<String, List<int>>{
            'lib/x86_64/libflutter.so': Uint8List(4096),
            'lib/arm64-v8a/libflutter.so': Uint8List(2048),
            'lib/armeabi-v7a/libflutter.so': Uint8List(2047),
            'lib/arm64-v8a/libapp.so': Uint8List(8192),
            'assets/libflutter.so': Uint8List(8192),
            'lib/libflutter.so': Uint8List(8192),
            'lib/arm64-v8a/nested/libflutter.so': Uint8List(8192),
          }),
        );
      expect(deflatedApk.lengthSync(), lessThan(2048));
      expect(
        findOversizedLibFlutterEntries(deflatedApk, thresholdBytes: 2048),
        <OversizedLibFlutterEntry>[
          (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 2048),
          (entryName: 'lib/x86_64/libflutter.so', uncompressedSize: 4096),
        ],
      );

      final File storedApk = fs.file('/stored.apk')
        ..writeAsBytesSync(
          _encodeZip(<String, List<int>>{
            'lib/arm64-v8a/libflutter.so': Uint8List(512),
          }, compress: false),
        );
      expect(
        findOversizedLibFlutterEntries(storedApk, thresholdBytes: 512),
        <OversizedLibFlutterEntry>[
          (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 512),
        ],
      );
      expect(findOversizedLibFlutterEntries(storedApk, thresholdBytes: 513), isEmpty);
    });

    test('applies default 50 MiB production threshold using central directory metadata', () {
      final fs = MemoryFileSystem.test();
      final File apk = fs.file('/default_threshold.apk')
        ..writeAsBytesSync(
          _buildSyntheticZip(
            entries: <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[
              (
                nameBytes: utf8.encode('lib/arm64-v8a/libflutter.so'),
                uncompressedSize: kUnstrippedLibFlutterSizeThresholdBytes,
                useZip64Extra: false,
              ),
              (
                nameBytes: utf8.encode('lib/armeabi-v7a/libflutter.so'),
                uncompressedSize: kUnstrippedLibFlutterSizeThresholdBytes - 1,
                useZip64Extra: false,
              ),
            ],
          ),
        );
      expect(findOversizedLibFlutterEntries(apk), <OversizedLibFlutterEntry>[
        (
          entryName: 'lib/arm64-v8a/libflutter.so',
          uncompressedSize: kUnstrippedLibFlutterSizeThresholdBytes,
        ),
      ]);
    });

    test('handles non-UTF-8 unrelated entry filenames without dropping libflutter.so', () {
      final fs = MemoryFileSystem.test();
      final File apk = fs.file('/latin1.apk')
        ..writeAsBytesSync(
          _buildSyntheticZip(
            entries: <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[
              (
                nameBytes: <int>[...utf8.encode('res/raw/'), 0x80, 0xff],
                uncompressedSize: 999,
                useZip64Extra: false,
              ),
              (
                nameBytes: utf8.encode('lib/arm64-v8a/libflutter.so'),
                uncompressedSize: 128,
                useZip64Extra: false,
              ),
            ],
          ),
        );
      expect(findOversizedLibFlutterEntries(apk, thresholdBytes: 128), <OversizedLibFlutterEntry>[
        (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 128),
      ]);
    });

    test('handles ZIP comment containing EOCD signature and trailing bytes', () {
      final fs = MemoryFileSystem.test();
      final commentWithFakeEocd = <int>[
        ...utf8.encode('prefix-'),
        0x50,
        0x4b,
        0x05,
        0x06,
        ...Uint8List(30),
      ];
      final File apk = fs.file('/comment_eocd.apk')
        ..writeAsBytesSync(
          _buildSyntheticZip(
            entries: <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[
              (
                nameBytes: utf8.encode('lib/arm64-v8a/libflutter.so'),
                uncompressedSize: 256,
                useZip64Extra: false,
              ),
            ],
            commentBytes: commentWithFakeEocd,
          ),
        );
      expect(findOversizedLibFlutterEntries(apk, thresholdBytes: 256), <OversizedLibFlutterEntry>[
        (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 256),
      ]);
    });

    test('handles ZIP64 archive with APK Signing Block gap and rejects corrupt bounds', () {
      final fs = MemoryFileSystem.test();
      final File zip64Apk = fs.file('/zip64.apk')
        ..writeAsBytesSync(
          _buildSyntheticZip(
            prefixBytes: 4096, // Simulates local entry + APK Signing Block gap before CD.
            forceZip64Eocd: true,
            entries: <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[
              (
                nameBytes: utf8.encode('lib/arm64-v8a/libflutter.so'),
                uncompressedSize: 5 * 1024 * 1024 * 1024,
                useZip64Extra: true,
              ),
            ],
          ),
        );
      expect(zip64Apk.lengthSync(), lessThan(8192));
      expect(findOversizedLibFlutterEntries(zip64Apk), <OversizedLibFlutterEntry>[
        (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 5 * 1024 * 1024 * 1024),
      ]);

      final corruptCases = <String, Uint8List>{
        'negative_cd_offset': _buildSyntheticZip(
          forceZip64Eocd: true,
          overrideCdOffset: -1,
          entries: const <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[],
        ),
        'negative_cd_size': _buildSyntheticZip(
          forceZip64Eocd: true,
          overrideCdSize: -1,
          entries: const <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[],
        ),
        'huge_cd_size': _buildSyntheticZip(
          forceZip64Eocd: true,
          overrideCdSize: 128 * 1024 * 1024,
          entries: const <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[],
        ),
        'overflow_cd_offset': _buildSyntheticZip(
          forceZip64Eocd: true,
          overrideCdOffset: (1 << 62) + ((1 << 62) - 16),
          overrideCdSize: 32,
          entries: const <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[],
        ),
      };
      for (final MapEntry<String, Uint8List> entry in corruptCases.entries) {
        final File file = fs.file('/${entry.key}.apk')..writeAsBytesSync(entry.value);
        expect(findOversizedLibFlutterEntries(file, thresholdBytes: 1), isEmpty, reason: entry.key);
      }
    });

    test('reads only tail and central directory on large multi-entry APKs', () {
      final tracking = _HandleTrackingFileSystem(MemoryFileSystem.test());
      final entries = <String, List<int>>{
        for (var i = 0; i < 40; i++) 'res/raw/chunk_$i.bin': Uint8List(32 * 1024),
        'lib/arm64-v8a/libflutter.so': Uint8List(1024 * 1024),
      };
      final File apk = tracking.file('/spaced.apk')
        ..writeAsBytesSync(_encodeZip(entries, compress: false));
      expect(apk.lengthSync(), greaterThan(2 * 1024 * 1024));

      tracking.resetCounts();
      expect(
        findOversizedLibFlutterEntries(apk, thresholdBytes: 1024 * 1024),
        <OversizedLibFlutterEntry>[
          (entryName: 'lib/arm64-v8a/libflutter.so', uncompressedSize: 1024 * 1024),
        ],
      );
      expect(tracking.openCount, 1);
      expect(tracking.closeCount, 1);
      expect(tracking.readCalls, lessThanOrEqualTo(3));
      expect(tracking.bytesRead, lessThan(128 * 1024));
    });

    test('rejects malformed inputs, closes handles after CD throw, and avoids ToolExit', () {
      _disableWindowsRetryBackoffs();
      final tracking = _HandleTrackingFileSystem(MemoryFileSystem.test());
      final badFiles = <File>[
        tracking.file('/missing.apk'),
        tracking.file('/empty.apk')..createSync(),
        tracking.file('/short.apk')..writeAsBytesSync(<int>[0x50, 0x4b, 0x03, 0x04]),
        tracking.file('/plain.apk')
          ..writeAsStringSync('not a zip file at all, longer than 22 bytes'),
        tracking.file('/no_eocd.apk')
          ..writeAsBytesSync(<int>[0x50, 0x4b, 0x03, 0x04, ...Uint8List(64)]),
        tracking.file('/fake_eocd.apk')..writeAsBytesSync(<int>[
          0x50,
          0x4b,
          0x03,
          0x04,
          ...Uint8List(16),
          0x50,
          0x4b,
          0x05,
          0x06,
          ...Uint8List(30),
        ]),
      ];
      for (final file in badFiles) {
        expect(findOversizedLibFlutterEntries(file, thresholdBytes: 1), isEmpty, reason: file.path);
      }

      // Passes EOCD and first CD signature check, then throws RangeError on truncated second entry.
      final File truncatedCd = tracking.file('/truncated_cd.apk')
        ..writeAsBytesSync(
          _buildSyntheticZip(
            entries: <({List<int> nameBytes, int uncompressedSize, bool useZip64Extra})>[
              (
                nameBytes: utf8.encode('lib/arm64-v8a/libflutter.so'),
                uncompressedSize: 64,
                useZip64Extra: false,
              ),
            ],
            truncateLastHeader: true,
          ),
        );
      tracking.resetCounts();
      final logger = BufferLogger.test();
      expect(
        findOversizedLibFlutterEntries(truncatedCd, thresholdBytes: 1, logger: logger),
        isEmpty,
      );
      expect(tracking.openCount, 1);
      expect(tracking.closeCount, 1);
      expect(logger.traceText, contains('Unable to inspect'));

      final delegate = MemoryFileSystem.test(
        opHandle: (String context, FileSystemOp op) {
          if (context == '/locked.apk' && op == FileSystemOp.open) {
            throw const FileSystemException(
              'Locked',
              '/locked.apk',
              OSError('Sharing violation', kSystemCodeSharingViolation),
            );
          }
        },
      );
      delegate.file('/locked.apk').createSync();
      final errorFs = ErrorHandlingFileSystem(
        delegate: delegate,
        platform: FakePlatform(operatingSystem: 'windows'),
      );
      final lockLogger = BufferLogger.test();
      expect(
        findOversizedLibFlutterEntries(errorFs.file('/locked.apk'), logger: lockLogger),
        isEmpty,
      );
      expect(lockLogger.traceText, contains('Unable to inspect'));
    });
  });

  group('parseConfiguredNdkVersion', () {
    test('parses literal and flutter.ndkVersion assignments in Groovy and Kotlin DSL', () {
      final resolvedCases = <String, String>{
        'ndkVersion = "27.0.12077973"': '27.0.12077973',
        "ndkVersion = '27.0.12077973'": '27.0.12077973',
        'ndkVersion "27.0.12077973"': '27.0.12077973',
        "ndkVersion '27.0.12077973'": '27.0.12077973',
        'ndkVersion("27.0.12077973")': '27.0.12077973',
        'android.ndkVersion = "27.0.12077973"': '27.0.12077973',
        'android { ndkVersion = "27.0.12077973" }': '27.0.12077973',
        'ndkVersion = "27.0.12077973"; compileSdk = 36': '27.0.12077973',
        'ndkVersion = "27.0.12077973" // pinned\r\n': '27.0.12077973',
        'ndkVersion = flutter.ndkVersion': gradle_utils.ndkVersion,
        'ndkVersion flutter.ndkVersion': gradle_utils.ndkVersion,
        'url = "https://example.com"\nndkVersion = "27.0.12077973"': '27.0.12077973',
        '// /*\nndkVersion = "27.0.12077973"': '27.0.12077973',
        'ndkVersion = "27.0.12077973"\nndkVersion = "27.0.12077973"': '27.0.12077973',
        'android { ndkVersion = flutter.ndkVersion }\n'
                'println("android { ndkVersion = \'27.0.0\' }")':
            gradle_utils.ndkVersion,
        'ext { label = "}"; ndkVersion = "29.0.0" }\n'
                'android { ndkVersion = flutter.ndkVersion }':
            gradle_utils.ndkVersion,
        'extra { ndkVersion = "29.0.0" }\n'
                'android { ndkVersion = "27.0.12077973" }':
            '27.0.12077973',
        '"""\nndkVersion = "29.0.0"\n"""\nndkVersion = "27.0.12077973"': '27.0.12077973',
        'println("ndkPath = \'/opt/ndk\'")\nndkVersion = "27.0.12077973"': '27.0.12077973',
      };
      for (final MapEntry<String, String> entry in resolvedCases.entries) {
        expect(parseConfiguredNdkVersion(entry.key), (
          status: ConfiguredNdkStatus.resolved,
          version: entry.value,
        ), reason: entry.key);
      }
    });

    test('returns unset when absent, commented, triple-quoted, or inside ext blocks', () {
      for (final script in <String>[
        'android { compileSdk = 36 }',
        '// ndkVersion = "25.0.0"',
        '/* ndkVersion = "25.0.0" */',
        '/*\nndkVersion = "25.0.0"\n*/',
        '"""\nndkVersion = "25.0.0"\n"""',
        "'''\nndkVersion = '25.0.0'\n'''",
        'println("android { ndkVersion = \'25.0.0\' }")',
        'ext { ndkVersion = "25.0.0" }',
        'val ndkVersion = "25.0.0"',
        'ext.ndkVersion = "25.0.0"',
        'ndkVersionFoo = "25.0.0"',
      ]) {
        expect(parseConfiguredNdkVersion(script), (
          status: ConfiguredNdkStatus.unset,
          version: null,
        ), reason: script);
      }
    });

    test('returns unknown for dynamic, conflicting, invalid, triple-quoted RHS, or ndkPath', () {
      for (final script in <String>[
        'ndkVersion = libs.versions.ndk.get()',
        'ndkVersion(libs.versions.ndk.get())',
        r'ndkVersion = "$myNdk"',
        'ndkVersion = ""',
        'ndkVersion = \'27.0.0"',
        'ndkVersion = """27.0.0"""',
        'ndkVersion == "27.0.0"',
        'ndkVersion = "26.0.0"\nndkVersion = "27.0.12077973"',
        'ndkVersion = "27.0.0"\nndkVersion = rootProject.ext.ndk',
        'ndkVersion = "27.0.0"\nndkPath = "/opt/ndk"',
        'ndkPath "/opt/ndk"',
      ]) {
        expect(parseConfiguredNdkVersion(script), (
          status: ConfiguredNdkStatus.unknown,
          version: null,
        ), reason: script);
      }
    });
  });

  group('warnIfReleaseApksMayContainUnstrippedLibFlutter', () {
    File writeApk(FileSystem fs, String path, Map<String, int> entrySizes) {
      return fs.file(path)
        ..createSync(recursive: true)
        ..writeAsBytesSync(
          _encodeZip(<String, List<int>>{
            for (final MapEntry<String, int> e in entrySizes.entries) e.key: Uint8List(e.value),
          }),
        );
    }

    test('emits nothing when below threshold', () {
      final fs = MemoryFileSystem.test();
      final logger = BufferLogger.test();
      final File apk = writeApk(fs, '/app-release.apk', <String, int>{
        'lib/arm64-v8a/libflutter.so': 63,
      });
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[apk],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect(logger.warningText, isEmpty);
      expect(logger.hadWarningOutput, isFalse);
    });

    test('stays conservative when ndkPath or dynamic ndkVersion has empty SDK ndk/', () {
      for (final script in <String>[
        'android { ndkPath = "/opt/custom-ndk" }',
        'android { ndkVersion = libs.versions.ndk.get() }',
      ]) {
        final fs = MemoryFileSystem.test();
        final logger = BufferLogger.test();
        fs.file('android/app/build.gradle.kts')
          ..createSync(recursive: true)
          ..writeAsStringSync(script);
        warnIfReleaseApksMayContainUnstrippedLibFlutter(
          apkFiles: <File>[
            writeApk(fs, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
          ],
          project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
          androidSdk: _fakeSdk(fs.directory('/sdk')),
          fileSystem: fs,
          logger: logger,
          thresholdBytes: 64,
        );
        expect(logger.warningText, contains('effective NDK'), reason: script);
        expect(
          logger.warningText,
          contains('No Android NDK versions were detected'),
          reason: script,
        );
        expect(logger.warningText, isNot(contains('sdkmanager')), reason: script);
      }
    });

    test('ignores quoted decoy after flutter.ndkVersion when reporting warning', () {
      final fs = MemoryFileSystem.test();
      final logger = BufferLogger.test();
      fs.file('android/app/build.gradle')
        ..createSync(recursive: true)
        ..writeAsStringSync(
          'android { ndkVersion = flutter.ndkVersion }\n'
          'println("android { ndkVersion = \'27.0.0\' }")',
        );
      _createNdk(fs.directory('/sdk'), gradle_utils.ndkVersion);
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect(logger.warningText, isNot(contains('27.0.0')));
      expect(logger.warningText, contains('detected under'));
    });

    test('reports missing NDK when resolved version is absent from empty ndk/', () {
      final fs = MemoryFileSystem.test();
      final logger = BufferLogger.test();
      fs.file('android/app/build.gradle')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { ndkVersion = "27.0.12077973" }');
      final File apk = writeApk(fs, '/app-release.apk', <String, int>{
        'lib/arm64-v8a/libflutter.so': 64,
      });
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[apk],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect(logger.hadWarningOutput, isTrue);
      expect(
        logger.warningText,
        allOf(
          contains('lib/arm64-v8a/libflutter.so (${getSizeAsPlatformMB(64)})'),
          contains('No Android NDK versions were detected'),
          contains('sdkmanager "ndk;27.0.12077973"'),
          contains('doNotStrip'),
          contains('--verbose'),
        ),
      );
    });

    test('distinguishes ephemeral module host from editable module host on mismatch and unset', () {
      final fs1 = MemoryFileSystem.test();
      final logger1 = BufferLogger.test();
      fs1.file('pubspec.yaml').writeAsStringSync(_kModulePubspec);
      fs1.file('.android/app/build.gradle')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { ndkVersion = "27.0.12077973" }');
      _createNdk(fs1.directory('/sdk'), gradle_utils.ndkVersion);
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs1, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs1.currentDirectory),
        androidSdk: _fakeSdk(fs1.directory('/sdk')),
        fileSystem: fs1,
        logger: logger1,
        thresholdBytes: 64,
      );
      final String closingLine = logger1.warningText.trim().split('\n').last;
      expect(logger1.warningText, contains('configures `ndkVersion = "27.0.12077973"`'));
      expect(logger1.warningText, contains('Install Android NDK "27.0.12077973"'));
      expect(logger1.warningText, isNot(contains('update `ndkVersion`')));
      expect(closingLine, isNot(contains(fs1.path.join('.android', 'app', 'build.gradle'))));
      expect(closingLine, contains('avoid editing generated `.android` files'));

      final fs2 = MemoryFileSystem.test();
      final logger2 = BufferLogger.test();
      fs2.file('pubspec.yaml').writeAsStringSync(_kModulePubspec);
      fs2.file('android/app/build.gradle')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { compileSdk = 36 }');
      _createNdk(fs2.directory('/sdk'), gradle_utils.ndkVersion);
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs2, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs2.currentDirectory),
        androidSdk: _fakeSdk(fs2.directory('/sdk')),
        fileSystem: fs2,
        logger: logger2,
        thresholdBytes: 64,
      );
      expect(logger2.warningText, contains('does not appear to set `ndkVersion`'));
      expect(logger2.warningText, contains('Set `ndkVersion = "${gradle_utils.ndkVersion}"`'));
      expect(logger2.warningText, isNot(contains('flutter.ndkVersion')));
      expect(logger2.warningText, isNot(contains('Ensure Android NDK')));

      final fs3 = MemoryFileSystem.test();
      final logger3 = BufferLogger.test();
      fs3.file('pubspec.yaml').writeAsStringSync(_kModulePubspec);
      fs3.file('.android/app/build.gradle')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { compileSdk = 36 }');
      _createNdk(fs3.directory('/sdk'), '27.0.12077973');
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs3, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs3.currentDirectory),
        androidSdk: _fakeSdk(fs3.directory('/sdk')),
        fileSystem: fs3,
        logger: logger3,
        thresholdBytes: 64,
      );
      expect(logger3.warningText, contains('Regenerate `.android`'));
      expect(
        logger3.warningText,
        contains('Ensure Android NDK "${gradle_utils.ndkVersion}" is installed.'),
      );
    });

    test('still prints warning when ndk inventory or app build.gradle is unreadable', () {
      _disableWindowsRetryBackoffs();
      final base = MemoryFileSystem.test(
        opHandle: (String context, FileSystemOp op) {
          if (context == '/sdk/ndk' && op == FileSystemOp.exists) {
            throw const FileSystemException(
              'Access denied',
              '/sdk/ndk',
              OSError('Access denied', kSystemCodeAccessDenied),
            );
          }
        },
      );
      base.file('/android/app/build.gradle').createSync(recursive: true);
      final File apk = writeApk(base, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64});
      final delegate = _ThrowingFs(base, failReadPath: '/android/app/build.gradle');
      final fs = ErrorHandlingFileSystem(
        delegate: delegate,
        platform: FakePlatform(operatingSystem: 'windows'),
      );
      final logger = BufferLogger.test();
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[fs.file(apk.path)],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect(delegate.readThrew, isTrue);
      expect(logger.warningText, contains('lib/arm64-v8a/libflutter.so'));
      expect(logger.warningText, contains("your app's build.gradle(.kts)"));
      expect(logger.warningText, isNot(contains('detected under')));
      expect(logger.warningText, isNot(contains('sdkmanager')));
    });

    test('combines multiple split-per-abi APKs into a single warning', () {
      final fs = MemoryFileSystem.test();
      final logger = BufferLogger.test();
      fs.file('android/app/build.gradle.kts')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { ndkVersion = flutter.ndkVersion }');
      _createNdk(fs.directory('/sdk'), gradle_utils.ndkVersion);
      final File arm64 = writeApk(fs, '/app-arm64-v8a-release.apk', <String, int>{
        'lib/arm64-v8a/libflutter.so': 64,
      });
      final File armv7 = writeApk(fs, '/app-armeabi-v7a-release.apk', <String, int>{
        'lib/armeabi-v7a/libflutter.so': 64,
      });
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[armv7, arm64],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect('Warning:'.allMatches(logger.warningText), hasLength(1));
      expect('doNotStrip'.allMatches(logger.warningText), hasLength(1));
      expect(
        logger.warningText,
        contains('app-arm64-v8a-release.apk: lib/arm64-v8a/libflutter.so'),
      );
      expect(
        logger.warningText,
        contains('app-armeabi-v7a-release.apk: lib/armeabi-v7a/libflutter.so'),
      );
      expect(logger.warningText, contains(gradle_utils.ndkVersion));
    });

    test('suggests flutter.ndkVersion for standalone app when unset and updating on mismatch', () {
      final fs = MemoryFileSystem.test();
      final logger = BufferLogger.test();
      fs.file('android/app/build.gradle.kts')
        ..createSync(recursive: true)
        ..writeAsStringSync('android { compileSdk = 36 }');
      _createNdk(fs.directory('/sdk'), gradle_utils.ndkVersion);
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger,
        thresholdBytes: 64,
      );
      expect(logger.warningText, contains('Set `ndkVersion = flutter.ndkVersion`'));

      final logger2 = BufferLogger.test();
      fs
          .file('android/app/build.gradle.kts')
          .writeAsStringSync('android { ndkVersion = "26.0.0" }');
      warnIfReleaseApksMayContainUnstrippedLibFlutter(
        apkFiles: <File>[
          writeApk(fs, '/app.apk', <String, int>{'lib/arm64-v8a/libflutter.so': 64}),
        ],
        project: FlutterProject.fromDirectoryTest(fs.currentDirectory),
        androidSdk: _fakeSdk(fs.directory('/sdk')),
        fileSystem: fs,
        logger: logger2,
        thresholdBytes: 64,
      );
      expect(
        logger2.warningText,
        contains('update `ndkVersion` in ${fs.path.join('android', 'app', 'build.gradle.kts')}'),
      );
      expect(
        logger2.warningText,
        contains('(for example, `ndkVersion = "${gradle_utils.ndkVersion}"`)'),
      );
    });
  });
}

class _FakeAndroidSdk extends Fake implements AndroidSdk {
  _FakeAndroidSdk(this.directory);

  @override
  final Directory directory;
}

class _HandleTrackingFileSystem extends ForwardingFileSystem {
  _HandleTrackingFileSystem(super.delegate);

  int openCount = 0;
  int closeCount = 0;
  int readCalls = 0;
  int bytesRead = 0;

  void resetCounts() {
    openCount = 0;
    closeCount = 0;
    readCalls = 0;
    bytesRead = 0;
  }

  @override
  File file(Object? path) => _HandleTrackingFile(this, delegate.file(path));
}

class _HandleTrackingFile extends ForwardingFileSystemEntity<File, io.File> with ForwardingFile {
  _HandleTrackingFile(this.fileSystem, this.delegate);

  @override
  final _HandleTrackingFileSystem fileSystem;

  @override
  final io.File delegate;

  @override
  ForwardingFile wrap(io.File delegate) => _HandleTrackingFile(fileSystem, delegate);

  @override
  Directory wrapDirectory(io.Directory delegate) => fileSystem.directory(delegate);

  @override
  File wrapFile(io.File delegate) => _HandleTrackingFile(fileSystem, delegate);

  @override
  Link wrapLink(io.Link delegate) => fileSystem.link(delegate);

  @override
  RandomAccessFile openSync({FileMode mode = FileMode.read}) {
    fileSystem.openCount++;
    return _HandleTrackingRandomAccessFile(delegate.openSync(mode: mode), fileSystem);
  }
}

class _HandleTrackingRandomAccessFile extends Fake implements RandomAccessFile {
  _HandleTrackingRandomAccessFile(this._delegate, this._fs);

  final RandomAccessFile _delegate;
  final _HandleTrackingFileSystem _fs;

  @override
  void closeSync() {
    _fs.closeCount++;
    _delegate.closeSync();
  }

  @override
  int lengthSync() => _delegate.lengthSync();

  @override
  int readIntoSync(List<int> buffer, [int start = 0, int? end]) {
    final int n = _delegate.readIntoSync(buffer, start, end);
    _fs.readCalls++;
    _fs.bytesRead += n;
    return n;
  }

  @override
  void setPositionSync(int position) => _delegate.setPositionSync(position);
}

class _ThrowingFs extends ForwardingFileSystem {
  _ThrowingFs(super.delegate, {this.failListPath, this.failReadPath});

  final String? failListPath;
  final String? failReadPath;
  bool listThrew = false;
  bool readThrew = false;

  @override
  Directory directory(Object? path) => _ThrowingDirectory(this, delegate.directory(path));

  @override
  File file(Object? path) => _ThrowingFile(this, delegate.file(path));
}

class _ThrowingDirectory extends ForwardingFileSystemEntity<Directory, io.Directory>
    with ForwardingDirectory<Directory> {
  _ThrowingDirectory(this.fileSystem, this.delegate);

  @override
  final _ThrowingFs fileSystem;

  @override
  final io.Directory delegate;

  @override
  ForwardingDirectory<Directory> wrap(io.Directory delegate) =>
      _ThrowingDirectory(fileSystem, delegate);

  @override
  Directory wrapDirectory(io.Directory delegate) => _ThrowingDirectory(fileSystem, delegate);

  @override
  File wrapFile(io.File delegate) => _ThrowingFile(fileSystem, delegate);

  @override
  Link wrapLink(io.Link delegate) => fileSystem.link(delegate);

  @override
  Directory childDirectory(String basename) =>
      fileSystem.directory(fileSystem.path.join(path, basename));

  @override
  File childFile(String basename) => fileSystem.file(fileSystem.path.join(path, basename));

  @override
  Link childLink(String basename) => fileSystem.link(fileSystem.path.join(path, basename));

  @override
  List<FileSystemEntity> listSync({bool recursive = false, bool followLinks = true}) {
    if (delegate.path == fileSystem.failListPath) {
      fileSystem.listThrew = true;
      throw FileSystemException(
        'Access denied',
        delegate.path,
        const OSError('Access denied', kSystemCodeAccessDenied),
      );
    }
    return super.listSync(recursive: recursive, followLinks: followLinks);
  }
}

class _ThrowingFile extends ForwardingFileSystemEntity<File, io.File> with ForwardingFile {
  _ThrowingFile(this.fileSystem, this.delegate);

  @override
  final _ThrowingFs fileSystem;

  @override
  final io.File delegate;

  @override
  ForwardingFile wrap(io.File delegate) => _ThrowingFile(fileSystem, delegate);

  @override
  Directory wrapDirectory(io.Directory delegate) => _ThrowingDirectory(fileSystem, delegate);

  @override
  File wrapFile(io.File delegate) => _ThrowingFile(fileSystem, delegate);

  @override
  Link wrapLink(io.Link delegate) => fileSystem.link(delegate);

  @override
  String readAsStringSync({Encoding encoding = io.systemEncoding}) {
    if (delegate.path == fileSystem.failReadPath) {
      fileSystem.readThrew = true;
      throw FileSystemException(
        'Access denied',
        delegate.path,
        const OSError('Access denied', kSystemCodeAccessDenied),
      );
    }
    return super.readAsStringSync(encoding: encoding);
  }
}

// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:typed_data';

import 'package:archive/archive.dart'
    show ArchiveException, InputStream, ZipDirectory, ZipFileHeader;
import 'package:meta/meta.dart';

import '../base/error_handling_io.dart';
import '../base/file_system.dart';
import '../base/logger.dart';
import '../base/utils.dart';
import '../project.dart';
import 'android_sdk.dart';
import 'gradle_utils.dart' as gradle_utils;

/// Uncompressed `libflutter.so` size at or above which a release APK entry is
/// likely unstripped (~8-12 MB stripped vs ~140-176 MB unstripped).
const int kUnstrippedLibFlutterSizeThresholdBytes = 50 * 1024 * 1024;

const _kEocdSize = 22;
const int _kMaxEocdSearchBytes = _kEocdSize + 0xFFFF;
const int _kZip64LocatorSize = ZipDirectory.zip64EocdLocatorSize;
const int _kZip64EocdSize = ZipDirectory.zip64EocdSize;
const _kZip64MinRecordSize = 44;
const int _kMaxCentralDirectoryBytes = 64 * 1024 * 1024;
const _kMissingNdkReason =
    'AGP can skip stripping native libraries when the configured NDK is not installed.';

// Matches APK native library paths such as "lib/arm64-v8a/libflutter.so".
final _kLibFlutterEntryPattern = RegExp(r'^lib/[^/]+/libflutter\.so$');
// Matches Gradle triple-quoted/quoted strings and line/block comments, e.g.
// `"""..."""`, `"28.2.13676358"`, `'28.2'`, `// note`, `/* block */`.
final _kGradleTokenPattern = RegExp(
  r'"""[\s\S]*?"""|'
  r"'''[\s\S]*?'''|"
  r'"(?:\\.|[^"\\])*"|'
  r"'(?:\\.|[^'\\])*'|"
  r'//[^\n]*|/\*[\s\S]*?\*/',
);
// Matches flat Gradle `ext { ... }` or `extra { ... }` blocks, e.g.
// `ext { ndkVersion = "29.0.0" }`.
final _kExtBlockPattern = RegExp(r'\b(?:ext|extra)\s*\{[^{}]*\}');
// Matches `ndkPath` assignments/calls such as `ndkPath = "/opt/ndk"`.
final _kNdkPathPattern = RegExp(
  r'(?:^|[;{])[ \t]*(?:android\.)?ndkPath\b\s*(?:=|\(|[ \t])',
  multiLine: true,
);
// Matches `ndkVersion` assignments/calls such as `ndkVersion = "28.2.13676358"`,
// `ndkVersion("28.2.13676358")`, or `ndkVersion flutter.ndkVersion`.
final _kNdkVersionPattern = RegExp(
  r'(?:^|[;{])[ \t]*(?:android\.)?ndkVersion'
  r'(?:\s*\(\s*([^)\n;]+?)\s*\)|\s*=(?!=)\s*([^\n};]+)|[ \t]+([^\n};]+))',
  multiLine: true,
);
// Matches a single-string placeholder emitted when masking Gradle tokens, e.g. `\u00000\u0000`.
final _kStringPlaceholderPattern = RegExp(r'^\u0000(\d+)\u0000$');
// Matches a plain quoted NDK version without interpolation, e.g. `"28.2.13676358"`.
final _kQuotedNdkVersionPattern = RegExp(r'''^(["'])([^$"'\s]+)\1$''');

enum ConfiguredNdkStatus { resolved, unset, unknown }

typedef ConfiguredNdkVersion = ({ConfiguredNdkStatus status, String? version});
typedef OversizedLibFlutterEntry = ({String entryName, int uncompressedSize});

const ConfiguredNdkVersion _kUnknownNdk = (status: ConfiguredNdkStatus.unknown, version: null);

/// Returns sorted `lib/<abi>/libflutter.so` entries in [apkFile] whose
/// uncompressed size is at least [thresholdBytes].
///
/// Reads only the ZIP end-of-central-directory (including ZIP64 when present)
/// and central directory records, parsing entries with `package:archive`'s
/// [ZipFileHeader] without seeking to local file headers or decompressing
/// payloads. Returns an empty list if [apkFile] is unreadable or not a valid ZIP.
@visibleForTesting
List<OversizedLibFlutterEntry> findOversizedLibFlutterEntries(
  File apkFile, {
  int thresholdBytes = kUnstrippedLibFlutterSizeThresholdBytes,
  Logger? logger,
}) {
  return ErrorHandlingFileSystem.noExitOnFailure<List<OversizedLibFlutterEntry>>(() {
    try {
      final RandomAccessFile raf = apkFile.openSync();
      try {
        final Uint8List? cdBytes = _readCentralDirectory(raf);
        if (cdBytes == null || cdBytes.isEmpty) {
          return const <OversizedLibFlutterEntry>[];
        }
        final dirStream = InputStream(cdBytes);
        final matches = <OversizedLibFlutterEntry>[];
        while (!dirStream.isEOS) {
          if (dirStream.length < 4 || dirStream.readUint32() != ZipFileHeader.SIGNATURE) {
            break;
          }
          final header = ZipFileHeader(dirStream);
          final int? size = header.uncompressedSize;
          if (size != null &&
              size >= thresholdBytes &&
              _kLibFlutterEntryPattern.hasMatch(header.filename)) {
            matches.add((entryName: header.filename, uncompressedSize: size));
          }
        }
        return matches..sort((a, b) => a.entryName.compareTo(b.entryName));
      } finally {
        raf.closeSync();
      }
    } on ArchiveException catch (error) {
      logger?.printTrace('Unable to inspect ${apkFile.path}: $error');
    } on FileSystemException catch (error) {
      logger?.printTrace('Unable to inspect ${apkFile.path}: $error');
    } on FormatException catch (error) {
      logger?.printTrace('Unable to inspect ${apkFile.path}: $error');
    } on RangeError catch (error) {
      logger?.printTrace('Unable to inspect ${apkFile.path}: $error');
    }
    return const <OversizedLibFlutterEntry>[];
  });
}

Uint8List? _readCentralDirectory(RandomAccessFile raf) {
  final int fileLength = raf.lengthSync();
  if (fileLength < _kEocdSize) {
    return null;
  }
  final int tailStart = fileLength > _kMaxEocdSearchBytes ? fileLength - _kMaxEocdSearchBytes : 0;
  final Uint8List? tail = _readExact(raf, tailStart, fileLength - tailStart);
  if (tail == null) {
    return null;
  }
  final tailView = ByteData.sublistView(tail);
  for (int i = tail.length - _kEocdSize; i >= 0; i--) {
    if (tailView.getUint32(i, Endian.little) != ZipDirectory.eocdLocatorSignature ||
        i + _kEocdSize + tailView.getUint16(i + 20, Endian.little) != tail.length) {
      continue;
    }
    final int eocdOffset = tailStart + i;
    int diskNumber = tailView.getUint16(i + 4, Endian.little);
    int cdStartDisk = tailView.getUint16(i + 6, Endian.little);
    final int entriesOnDisk = tailView.getUint16(i + 8, Endian.little);
    final int totalEntries = tailView.getUint16(i + 10, Endian.little);
    int cdSize = tailView.getUint32(i + 12, Endian.little);
    int cdOffset = tailView.getUint32(i + 16, Endian.little);
    bool expectsEntries = entriesOnDisk != 0 || totalEntries != 0;
    var cdEndLimit = eocdOffset;

    if (diskNumber == 0xFFFF ||
        cdStartDisk == 0xFFFF ||
        entriesOnDisk == 0xFFFF ||
        totalEntries == 0xFFFF ||
        cdSize == 0xFFFFFFFF ||
        cdOffset == 0xFFFFFFFF) {
      final int locatorOffset = eocdOffset - _kZip64LocatorSize;
      if (locatorOffset < _kZip64EocdSize) {
        continue;
      }
      final Uint8List? locator = _readSlice(
        raf,
        tailStart,
        tail,
        locatorOffset,
        _kZip64LocatorSize,
      );
      if (locator == null) {
        return null;
      }
      final locatorView = ByteData.sublistView(locator);
      final int zip64Offset = locatorView.getUint64(8, Endian.little);
      if (locatorView.getUint32(0, Endian.little) != ZipDirectory.zip64EocdLocatorSignature ||
          locatorView.getUint32(4, Endian.little) != 0 ||
          locatorView.getUint32(16, Endian.little) > 1 ||
          zip64Offset < 0 ||
          zip64Offset > locatorOffset - _kZip64EocdSize) {
        continue;
      }
      final Uint8List? record = _readSlice(raf, tailStart, tail, zip64Offset, _kZip64EocdSize);
      if (record == null) {
        return null;
      }
      final recordView = ByteData.sublistView(record);
      final int recordSize = recordView.getUint64(4, Endian.little);
      if (recordView.getUint32(0, Endian.little) != ZipDirectory.zip64EocdSignature ||
          recordSize < _kZip64MinRecordSize ||
          recordSize > locatorOffset - zip64Offset - 12) {
        continue;
      }
      diskNumber = recordView.getUint32(16, Endian.little);
      cdStartDisk = recordView.getUint32(20, Endian.little);
      expectsEntries =
          recordView.getUint64(24, Endian.little) != 0 ||
          recordView.getUint64(32, Endian.little) != 0;
      cdSize = recordView.getUint64(40, Endian.little);
      cdOffset = recordView.getUint64(48, Endian.little);
      cdEndLimit = zip64Offset;
    }

    if (diskNumber != 0 ||
        cdStartDisk != 0 ||
        cdSize < 0 ||
        cdSize > _kMaxCentralDirectoryBytes ||
        cdOffset < 0 ||
        cdOffset > cdEndLimit ||
        cdSize > cdEndLimit - cdOffset) {
      continue;
    }
    final Uint8List? cdBytes = _readSlice(raf, tailStart, tail, cdOffset, cdSize);
    if (cdBytes == null) {
      return null;
    }
    if ((cdBytes.isEmpty && !expectsEntries) ||
        (cdBytes.length >= 4 &&
            ByteData.sublistView(cdBytes).getUint32(0, Endian.little) == ZipFileHeader.SIGNATURE)) {
      return cdBytes;
    }
  }
  return null;
}

Uint8List? _readSlice(RandomAccessFile raf, int tailStart, Uint8List tail, int offset, int length) {
  if (length == 0) {
    return Uint8List(0);
  }
  if (offset >= tailStart && length <= tail.length - (offset - tailStart)) {
    final int start = offset - tailStart;
    return tail.sublist(start, start + length);
  }
  return _readExact(raf, offset, length);
}

Uint8List? _readExact(RandomAccessFile raf, int offset, int length) {
  final buffer = Uint8List(length);
  raf.setPositionSync(offset);
  var total = 0;
  while (total < length) {
    final int read = raf.readIntoSync(buffer, total);
    if (read <= 0) {
      return null;
    }
    total += read;
  }
  return buffer;
}

/// Parses a literal or `flutter.ndkVersion` `ndkVersion` setting from Gradle
/// build script [contents], ignoring comments, triple-quoted strings, nested
/// quoted text, and flat `ext`/`extra` blocks.
///
/// Returns [ConfiguredNdkStatus.unknown] when `ndkPath` is present, when an
/// assignment is dynamic, or when multiple assignments conflict.
@visibleForTesting
ConfiguredNdkVersion parseConfiguredNdkVersion(String contents) {
  final strings = <String>[];
  final String sanitized = contents
      .replaceAll('\u0000', '')
      .replaceAllMapped(_kGradleTokenPattern, (Match m) {
        final String text = m.group(0)!;
        if (text.startsWith('"""') || text.startsWith("'''")) {
          return text.contains('\n') ? '\u0000\n' : '\u0000';
        }
        if (text.startsWith('"') || text.startsWith("'")) {
          strings.add(text);
          return '\u0000${strings.length - 1}\u0000';
        }
        return text.contains('\n') ? '\n' : ' ';
      })
      .replaceAll(_kExtBlockPattern, ' ');
  if (_kNdkPathPattern.hasMatch(sanitized)) {
    return _kUnknownNdk;
  }
  final Iterable<RegExpMatch> matches = _kNdkVersionPattern.allMatches(sanitized);
  if (matches.isEmpty) {
    return (status: ConfiguredNdkStatus.unset, version: null);
  }
  final resolvedVersions = <String>{};
  for (final match in matches) {
    final String raw = (match.group(1) ?? match.group(2) ?? match.group(3)!).trim();
    if (raw == 'flutter.ndkVersion') {
      resolvedVersions.add(gradle_utils.ndkVersion);
      continue;
    }
    final RegExpMatch? placeholder = _kStringPlaceholderPattern.firstMatch(raw);
    final String? literal = placeholder == null ? null : strings[int.parse(placeholder.group(1)!)];
    final RegExpMatch? quoted = literal == null
        ? null
        : _kQuotedNdkVersionPattern.firstMatch(literal);
    if (quoted == null) {
      return _kUnknownNdk;
    }
    resolvedVersions.add(quoted.group(2)!);
  }
  return resolvedVersions.length == 1
      ? (status: ConfiguredNdkStatus.resolved, version: resolvedVersions.single)
      : _kUnknownNdk;
}

/// Logs one warning if any APK in [apkFiles] contains a `lib/<abi>/libflutter.so`
/// entry whose uncompressed size is at least [thresholdBytes].
void warnIfReleaseApksMayContainUnstrippedLibFlutter({
  required List<File> apkFiles,
  required FlutterProject project,
  required AndroidSdk? androidSdk,
  required FileSystem fileSystem,
  required Logger logger,
  int thresholdBytes = kUnstrippedLibFlutterSizeThresholdBytes,
}) {
  final found = <String>[
    for (final apkFile in apkFiles)
      for (final e in findOversizedLibFlutterEntries(
        apkFile,
        thresholdBytes: thresholdBytes,
        logger: logger,
      ))
        '${apkFiles.length > 1 ? '${apkFile.basename}: ' : ''}${e.entryName} (${getSizeAsPlatformMB(e.uncompressedSize)})',
  ]..sort();
  if (found.isEmpty) {
    return;
  }
  final ({ConfiguredNdkVersion configured, File? file}) gradle =
      ErrorHandlingFileSystem.noExitOnFailure(() {
        try {
          final File file = project.android.appGradleFile;
          return file.existsSync()
              ? (configured: parseConfiguredNdkVersion(file.readAsStringSync()), file: file)
              : (configured: _kUnknownNdk, file: null);
        } on FileSystemException catch (error) {
          logger.printTrace('Unable to read app build.gradle for ndkVersion check: $error');
          return (configured: _kUnknownNdk, file: null);
        }
      });
  final List<String>? installed = androidSdk == null
      ? null
      : gradle_utils.tryGetInstalledNdkVersions(androidSdk, logger: logger);
  final String label = gradle.file != null
      ? fileSystem.path.relative(gradle.file!.path)
      : "your app's build.gradle(.kts)";
  final bool ephemeral =
      project.isModule &&
      gradle.file != null &&
      fileSystem.path.isWithin(
        project.android.ephemeralDirectory.absolute.path,
        gradle.file!.absolute.path,
      );
  final String detail = _formatDiagnostic(
    configured: gradle.configured,
    installed: installed,
    ndkDir: androidSdk == null ? null : fileSystem.path.join(androidSdk.directory.path, 'ndk'),
    label: label,
    isModule: project.isModule,
    ephemeral: ephemeral,
  );
  final closing = ephemeral
      ? "Also verify that your app's Gradle configuration does not exclude `libflutter.so` from "
            'stripping (for example via `doNotStrip` or `keepDebugSymbols`), and avoid editing '
            'generated `.android` files directly.'
      : 'Also verify that $label does not exclude `libflutter.so` from stripping (for example via '
            '`doNotStrip` or `keepDebugSymbols`).';
  logger.printWarning(
    'Warning: `libflutter.so` in the release APK is unusually large and may still contain '
    'debug symbols:\n'
    '${found.map((String item) => '  - $item').join('\n')}\n\n'
    '$detail\n\n'
    "$closing Re-run with `--verbose` to inspect AGP's `strip*DebugSymbols` output.",
  );
}

String _formatDiagnostic({
  required ConfiguredNdkVersion configured,
  required List<String>? installed,
  required String? ndkDir,
  required String label,
  required bool isModule,
  required bool ephemeral,
}) {
  const String def = gradle_utils.ndkVersion;
  String installCmd(String v) =>
      'Install Android NDK "$v" (via Android Studio SDK Manager or `sdkmanager "ndk;$v"`).';
  String inventorySentence() {
    if (installed == null) {
      return '';
    }
    return installed.isEmpty
        ? ' No Android NDK versions were detected under $ndkDir.'
        : ' Android NDK versions detected under $ndkDir: ${installed.join(', ')}.';
  }

  switch (configured.status) {
    case ConfiguredNdkStatus.unknown:
      return 'AGP can skip stripping native libraries when the effective NDK (from `ndkVersion` '
          'or `ndkPath`) is not installed or when stripping is disabled.${inventorySentence()}\n'
          "Verify that the project's effective Android NDK version or `ndkPath` is installed.";
    case ConfiguredNdkStatus.resolved:
      final String v = configured.version!;
      if (installed != null && installed.isEmpty) {
        return 'No Android NDK versions were detected under $ndkDir, and $label configures '
            '`ndkVersion = "$v"`. $_kMissingNdkReason\n${installCmd(v)}';
      }
      if (installed != null && !installed.contains(v)) {
        final example = installed.contains(def) ? ' (for example, `ndkVersion = "$def"`)' : '';
        final String action = ephemeral
            ? installCmd(v)
            : 'Install Android NDK "$v" or update `ndkVersion` in $label to an installed '
                  'version$example.';
        return '$label configures `ndkVersion = "$v"`, which was not detected under $ndkDir '
            '(detected: ${installed.join(', ')}). $_kMissingNdkReason\n$action';
      }
      return 'AGP can skip stripping native libraries when the configured NDK is not installed or '
          'when stripping is disabled.${inventorySentence()}';
    case ConfiguredNdkStatus.unset:
      final setSnippet = isModule
          ? '`ndkVersion = "$def"`'
          : '`ndkVersion = flutter.ndkVersion` (currently "$def")';
      final unsetFix = ephemeral
          ? 'Regenerate `.android` (for example with `flutter clean` and `flutter pub get`).'
          : 'Set $setSnippet inside `android { ... }` in $label if it is not already set '
                'elsewhere (such as a convention plugin).';
      if (installed != null && installed.isEmpty) {
        return 'No Android NDK versions were detected under $ndkDir, and $label does not appear '
            'to set `ndkVersion`. $_kMissingNdkReason\n'
            'Install the Android NDK version your project uses (Flutter defaults to "$def", via '
            'Android Studio SDK Manager or `sdkmanager "ndk;$def"`). $unsetFix';
      }
      final note = installed != null && installed.isNotEmpty
          ? ' (detected under $ndkDir: ${installed.join(', ')})'
          : '';
      final expected = isModule ? " instead of Flutter's ($def)" : '';
      final ensure = installed == null || !installed.contains(def)
          ? ' Ensure Android NDK "$def" is installed.'
          : '';
      return '$label does not appear to set `ndkVersion`, so AGP may use its own default NDK '
          'version$expected. If that version is not installed$note, AGP can skip stripping native '
          'libraries.\n$unsetFix$ensure';
  }
}

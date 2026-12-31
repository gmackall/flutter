// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:math' as math;
import 'dart:typed_data';

import 'package:meta/meta.dart';

import '../base/file_system.dart';
import '../base/io.dart';
import '../base/logger.dart';
import '../convert.dart';

const _kEocdSignature = 0x06054b50;
const _kEocdMinSize = 22;
const _kMaxZipCommentLength = 65535;
const _kZip64LocatorSignature = 0x07064b50;
const _kZip64LocatorSize = 20;
const _kZip64EocdSignature = 0x06064b50;
const _kZip64EocdMinSize = 56;
const _kCentralDirSignature = 0x02014b50;
const _kCentralDirHeaderSize = 46;
const _kLocalFileSignature = 0x04034b50;
const _kLocalFileHeaderSize = 30;
const _kZip64ExtraId = 0x0001;
const _kCompressionStored = 0;
const _kCompressionDeflated = 8;
const _kEncryptedFlagBit = 0x1;

// Conservative upper bounds so malformed archives cannot cause excessive allocation.
const int _kMaxCentralDirSize = 64 * 1024 * 1024;
const int _kMaxSectionTableSize = 4 * 1024 * 1024;
const int _kMaxShstrtabSize = 1 * 1024 * 1024;
const int _kInflateChunkSize = 64 * 1024;
const int _kTailWindowSize = 64 * 1024;

const _kElfClass32 = 1;
const _kElfClass64 = 2;
const _kElfDataLittle = 1;
const _kElfDataBig = 2;
const _kElf32HeaderSize = 52;
const _kElf64HeaderSize = 64;
const _kElf32SectionHeaderMinSize = 40;
const _kElf64SectionHeaderMinSize = 64;
const _kShnXindex = 0xffff;
const _kShtNull = 0;
const _kShtStrtab = 3;
const _kShtNobits = 8;

const _kDebugPrefix = <int>[0x2e, 0x64, 0x65, 0x62, 0x75, 0x67, 0x5f]; // '.debug_'
const _kZdebugPrefix = <int>[0x2e, 0x7a, 0x64, 0x65, 0x62, 0x75, 0x67, 0x5f]; // '.zdebug_'
const int _kMinLibraryPathLength = 'lib/a/libapp.so'.length;

final _kFlutterNativeLibraryPattern = RegExp(r'^lib/[^/]+/(?:libflutter|libapp)\.so$');

/// A Flutter native library entry inside an APK that still contains unstripped
/// DWARF debug symbol sections.
@immutable
class UnstrippedNativeLibrary {
  const UnstrippedNativeLibrary({required this.entryPath, required this.uncompressedSize});

  /// The ZIP entry path inside the APK (for example, `lib/arm64-v8a/libflutter.so`).
  final String entryPath;

  /// The uncompressed byte size reported by the ZIP central directory.
  final int uncompressedSize;

  @override
  bool operator ==(Object other) {
    return identical(this, other) ||
        (other is UnstrippedNativeLibrary &&
            other.entryPath == entryPath &&
            other.uncompressedSize == uncompressedSize);
  }

  @override
  int get hashCode => Object.hash(entryPath, uncompressedSize);

  @override
  String toString() =>
      'UnstrippedNativeLibrary(entryPath: $entryPath, uncompressedSize: $uncompressedSize)';
}

/// Inspects [apkFile] and returns any Flutter native libraries
/// (`lib/<abi>/libflutter.so` or `lib/<abi>/libapp.so`) whose ELF section
/// headers include non-empty `.debug_*` or `.zdebug_*` sections.
///
/// Uses [RandomAccessFile] to read only the ZIP central directory and ELF
/// section metadata (avoiding loading whole APKs or `.so` files into memory),
/// and requires neither the Android NDK nor `apkanalyzer`.
///
/// Returns an empty list and logs a trace message if [apkFile] is unreadable,
/// truncated, or not a recognized ZIP archive.
List<UnstrippedNativeLibrary> findUnstrippedFlutterLibraries(
  File apkFile, {
  required Logger logger,
}) {
  RandomAccessFile? raf;
  try {
    raf = apkFile.openSync();
    final int fileLength = raf.lengthSync();
    if (fileLength < _kEocdMinSize) {
      logger.printTrace(
        'Skipping debug-symbol check for ${apkFile.path}: file is smaller than a ZIP archive.',
      );
      return const <UnstrippedNativeLibrary>[];
    }

    final List<_ZipEntry>? entries = _readFlutterLibraryEntries(raf, fileLength);
    if (entries == null) {
      logger.printTrace(
        'Skipping debug-symbol check for ${apkFile.path}: could not read ZIP central directory.',
      );
      return const <UnstrippedNativeLibrary>[];
    }

    final unstripped = <UnstrippedNativeLibrary>[];
    final seenPaths = <String>{};
    for (final _ZipEntry entry in entries) {
      if (!seenPaths.add(entry.name)) {
        continue;
      }
      final bool hasDebug = _entryHasDebugSections(raf, fileLength, entry, logger: logger);
      if (hasDebug) {
        unstripped.add(
          UnstrippedNativeLibrary(entryPath: entry.name, uncompressedSize: entry.uncompressedSize),
        );
      }
    }
    unstripped.sort(
      (UnstrippedNativeLibrary a, UnstrippedNativeLibrary b) => a.entryPath.compareTo(b.entryPath),
    );
    return unstripped;
  } on Exception catch (error) {
    logger.printTrace('Skipping debug-symbol check for ${apkFile.path}: $error');
    return const <UnstrippedNativeLibrary>[];
  } finally {
    try {
      raf?.closeSync();
    } on Exception {
      // Ignore close failures after inspection completes or aborts.
    }
  }
}

class _ZipCentralDirectory {
  const _ZipCentralDirectory({required this.entryCount, required this.size, required this.offset});

  final int entryCount;
  final int size;
  final int offset;
}

class _ZipEntry {
  const _ZipEntry({
    required this.name,
    required this.compressionMethod,
    required this.compressedSize,
    required this.uncompressedSize,
    required this.localHeaderOffset,
  });

  final String name;
  final int compressionMethod;
  final int compressedSize;
  final int uncompressedSize;
  final int localHeaderOffset;
}

_ZipCentralDirectory? _locateCentralDirectory(RandomAccessFile raf, int fileLength) {
  final int tailSize = math.min(fileLength, _kEocdMinSize + _kMaxZipCommentLength);
  final int tailStart = fileLength - tailSize;
  final Uint8List? tail = _readExact(raf, tailStart, tailSize);
  if (tail == null) {
    return null;
  }
  final tailData = ByteData.sublistView(tail);
  for (int i = tailSize - _kEocdMinSize; i >= 0; i--) {
    if (tailData.getUint32(i, Endian.little) != _kEocdSignature) {
      continue;
    }
    final int commentLength = tailData.getUint16(i + 20, Endian.little);
    if (i + _kEocdMinSize + commentLength != tailSize) {
      continue;
    }
    final int eocdOffset = tailStart + i;
    final int diskNumber = tailData.getUint16(i + 4, Endian.little);
    final int cdDisk = tailData.getUint16(i + 6, Endian.little);
    final int entriesOnDisk = tailData.getUint16(i + 8, Endian.little);
    final int entryCount = tailData.getUint16(i + 10, Endian.little);
    final int cdSize = tailData.getUint32(i + 12, Endian.little);
    final int cdOffset = tailData.getUint32(i + 16, Endian.little);

    final bool needsZip64 =
        diskNumber == 0xffff ||
        cdDisk == 0xffff ||
        entriesOnDisk == 0xffff ||
        entryCount == 0xffff ||
        cdSize == 0xffffffff ||
        cdOffset == 0xffffffff;
    if (needsZip64) {
      final _ZipCentralDirectory? zip64Cd = _locateZip64CentralDirectory(raf, eocdOffset);
      if (zip64Cd != null) {
        return zip64Cd;
      }
      continue;
    }
    if (diskNumber != 0 || cdDisk != 0) {
      continue;
    }
    if (cdSize > _kMaxCentralDirSize || cdOffset > eocdOffset || cdSize > eocdOffset - cdOffset) {
      continue;
    }
    return _ZipCentralDirectory(entryCount: entryCount, size: cdSize, offset: cdOffset);
  }
  return null;
}

_ZipCentralDirectory? _locateZip64CentralDirectory(RandomAccessFile raf, int eocdOffset) {
  if (eocdOffset < _kZip64LocatorSize) {
    return null;
  }
  final Uint8List? locator = _readExact(raf, eocdOffset - _kZip64LocatorSize, _kZip64LocatorSize);
  if (locator == null) {
    return null;
  }
  final locatorData = ByteData.sublistView(locator);
  if (locatorData.getUint32(0, Endian.little) != _kZip64LocatorSignature) {
    return null;
  }
  final int eocdDisk = locatorData.getUint32(4, Endian.little);
  final int totalDisks = locatorData.getUint32(16, Endian.little);
  final int zip64EocdOffset = locatorData.getUint64(8, Endian.little);
  final int maxZip64Offset = eocdOffset - _kZip64LocatorSize - _kZip64EocdMinSize;
  if (eocdDisk != 0 || totalDisks > 1 || zip64EocdOffset < 0 || zip64EocdOffset > maxZip64Offset) {
    return null;
  }
  final Uint8List? zip64Eocd = _readExact(raf, zip64EocdOffset, _kZip64EocdMinSize);
  if (zip64Eocd == null) {
    return null;
  }
  final eocdData = ByteData.sublistView(zip64Eocd);
  if (eocdData.getUint32(0, Endian.little) != _kZip64EocdSignature) {
    return null;
  }
  final int diskNumber = eocdData.getUint32(16, Endian.little);
  final int cdDisk = eocdData.getUint32(20, Endian.little);
  final int entryCount = eocdData.getUint64(32, Endian.little);
  final int cdSize = eocdData.getUint64(40, Endian.little);
  final int cdOffset = eocdData.getUint64(48, Endian.little);
  if (diskNumber != 0 ||
      cdDisk != 0 ||
      entryCount < 0 ||
      cdSize < 0 ||
      cdOffset < 0 ||
      cdSize > _kMaxCentralDirSize ||
      cdOffset > zip64EocdOffset ||
      cdSize > zip64EocdOffset - cdOffset) {
    return null;
  }
  return _ZipCentralDirectory(entryCount: entryCount, size: cdSize, offset: cdOffset);
}

List<_ZipEntry>? _readFlutterLibraryEntries(RandomAccessFile raf, int fileLength) {
  final _ZipCentralDirectory? cd = _locateCentralDirectory(raf, fileLength);
  if (cd == null) {
    return null;
  }
  final Uint8List? cdBytes = _readExact(raf, cd.offset, cd.size);
  if (cdBytes == null) {
    return null;
  }
  final cdData = ByteData.sublistView(cdBytes);
  final entries = <_ZipEntry>[];
  var pos = 0;
  for (var count = 0; count < cd.entryCount; count++) {
    if (pos + _kCentralDirHeaderSize > cdBytes.length) {
      return null;
    }
    if (cdData.getUint32(pos, Endian.little) != _kCentralDirSignature) {
      return null;
    }
    final int flags = cdData.getUint16(pos + 8, Endian.little);
    final int method = cdData.getUint16(pos + 10, Endian.little);
    int compressedSize = cdData.getUint32(pos + 20, Endian.little);
    int uncompressedSize = cdData.getUint32(pos + 24, Endian.little);
    final int nameLen = cdData.getUint16(pos + 28, Endian.little);
    final int extraLen = cdData.getUint16(pos + 30, Endian.little);
    final int commentLen = cdData.getUint16(pos + 32, Endian.little);
    int localHeaderOffset = cdData.getUint32(pos + 42, Endian.little);
    final int nameStart = pos + _kCentralDirHeaderSize;
    final int extraStart = nameStart + nameLen;
    final int nextPos = extraStart + extraLen + commentLen;
    if (nextPos > cdBytes.length) {
      return null;
    }

    if ((flags & _kEncryptedFlagBit) == 0 &&
        nameLen >= _kMinLibraryPathLength &&
        (method == _kCompressionStored || method == _kCompressionDeflated)) {
      final String name = utf8AllowMalformed.decode(
        Uint8List.sublistView(cdBytes, nameStart, extraStart),
      );
      if (_kFlutterNativeLibraryPattern.hasMatch(name)) {
        final bool needsZip64 =
            uncompressedSize == 0xffffffff ||
            compressedSize == 0xffffffff ||
            localHeaderOffset == 0xffffffff;
        var valid = true;
        if (needsZip64) {
          final (int, int, int)? zip64 = _readZip64Extra(
            cdBytes,
            extraStart,
            extraLen,
            readUncompressed: uncompressedSize == 0xffffffff,
            readCompressed: compressedSize == 0xffffffff,
            readOffset: localHeaderOffset == 0xffffffff,
          );
          if (zip64 == null) {
            valid = false;
          } else {
            if (uncompressedSize == 0xffffffff) {
              uncompressedSize = zip64.$1;
            }
            if (compressedSize == 0xffffffff) {
              compressedSize = zip64.$2;
            }
            if (localHeaderOffset == 0xffffffff) {
              localHeaderOffset = zip64.$3;
            }
          }
        }
        if (valid && uncompressedSize >= 0 && compressedSize >= 0 && localHeaderOffset >= 0) {
          entries.add(
            _ZipEntry(
              name: name,
              compressionMethod: method,
              compressedSize: compressedSize,
              uncompressedSize: uncompressedSize,
              localHeaderOffset: localHeaderOffset,
            ),
          );
        }
      }
    }
    pos = nextPos;
  }
  return entries;
}

(int, int, int)? _readZip64Extra(
  Uint8List cdBytes,
  int extraStart,
  int extraLen, {
  required bool readUncompressed,
  required bool readCompressed,
  required bool readOffset,
}) {
  final int extraEnd = extraStart + extraLen;
  final data = ByteData.sublistView(cdBytes);
  var pos = extraStart;
  while (pos + 4 <= extraEnd) {
    final int headerId = data.getUint16(pos, Endian.little);
    final int fieldSize = data.getUint16(pos + 2, Endian.little);
    final int fieldStart = pos + 4;
    if (fieldSize > extraEnd - fieldStart) {
      return null;
    }
    if (headerId == _kZip64ExtraId) {
      var cursor = fieldStart;
      final int fieldEnd = fieldStart + fieldSize;
      var uncompressed = 0;
      var compressed = 0;
      var offset = 0;
      if (readUncompressed) {
        if (cursor + 8 > fieldEnd) {
          return null;
        }
        uncompressed = data.getUint64(cursor, Endian.little);
        cursor += 8;
      }
      if (readCompressed) {
        if (cursor + 8 > fieldEnd) {
          return null;
        }
        compressed = data.getUint64(cursor, Endian.little);
        cursor += 8;
      }
      if (readOffset) {
        if (cursor + 8 > fieldEnd) {
          return null;
        }
        offset = data.getUint64(cursor, Endian.little);
      }
      return (uncompressed, compressed, offset);
    }
    pos = fieldStart + fieldSize;
  }
  return null;
}

bool _entryHasDebugSections(
  RandomAccessFile raf,
  int fileLength,
  _ZipEntry entry, {
  required Logger logger,
}) {
  if (entry.localHeaderOffset > fileLength - _kLocalFileHeaderSize) {
    return false;
  }
  final Uint8List? localHeader = _readExact(raf, entry.localHeaderOffset, _kLocalFileHeaderSize);
  if (localHeader == null) {
    return false;
  }
  final lhData = ByteData.sublistView(localHeader);
  if (lhData.getUint32(0, Endian.little) != _kLocalFileSignature) {
    return false;
  }
  final int nameLen = lhData.getUint16(26, Endian.little);
  final int extraLen = lhData.getUint16(28, Endian.little);
  final int dataOffset = entry.localHeaderOffset + _kLocalFileHeaderSize + nameLen + extraLen;
  if (dataOffset > fileLength || entry.compressedSize > fileLength - dataOffset) {
    return false;
  }

  try {
    if (entry.compressionMethod == _kCompressionStored) {
      if (entry.compressedSize != entry.uncompressedSize) {
        return false;
      }
      return _hasDebugSectionsStored(raf, dataOffset, entry.uncompressedSize);
    }
    return _hasDebugSectionsDeflated(raf, dataOffset, entry.compressedSize, entry.uncompressedSize);
  } on Exception catch (error) {
    logger.printTrace('Skipping debug-symbol check for ${entry.name}: $error');
    return false;
  }
}

class _ElfHeader {
  const _ElfHeader({
    required this.is64Bit,
    required this.endian,
    required this.shoff,
    required this.shentsize,
    required this.shnum,
    required this.shstrndx,
  });

  final bool is64Bit;
  final Endian endian;
  final int shoff;
  final int shentsize;
  final int shnum;
  final int shstrndx;

  bool get needsExtendedSection0 => shnum == 0 || shstrndx == _kShnXindex;
}

_ElfHeader? _parseElfHeader(Uint8List bytes, int entrySize) {
  if (bytes.length < _kElf32HeaderSize ||
      bytes[0] != 0x7f ||
      bytes[1] != 0x45 ||
      bytes[2] != 0x4c ||
      bytes[3] != 0x46) {
    return null;
  }
  final int eiClass = bytes[4];
  final int eiData = bytes[5];
  if ((eiClass != _kElfClass32 && eiClass != _kElfClass64) ||
      (eiData != _kElfDataLittle && eiData != _kElfDataBig)) {
    return null;
  }
  final is64Bit = eiClass == _kElfClass64;
  if (is64Bit && bytes.length < _kElf64HeaderSize) {
    return null;
  }
  final Endian endian = eiData == _kElfDataLittle ? Endian.little : Endian.big;
  final data = ByteData.sublistView(bytes);
  final int headerSize = is64Bit ? _kElf64HeaderSize : _kElf32HeaderSize;
  final int minShentsize = is64Bit ? _kElf64SectionHeaderMinSize : _kElf32SectionHeaderMinSize;
  final int shoff = is64Bit ? data.getUint64(40, endian) : data.getUint32(32, endian);
  final int shentsize = is64Bit ? data.getUint16(58, endian) : data.getUint16(46, endian);
  final int shnum = is64Bit ? data.getUint16(60, endian) : data.getUint16(48, endian);
  final int shstrndx = is64Bit ? data.getUint16(62, endian) : data.getUint16(50, endian);
  if (shoff < headerSize ||
      shoff > entrySize ||
      shentsize < minShentsize ||
      shentsize > entrySize - shoff) {
    return null;
  }
  return _ElfHeader(
    is64Bit: is64Bit,
    endian: endian,
    shoff: shoff,
    shentsize: shentsize,
    shnum: shnum,
    shstrndx: shstrndx,
  );
}

(int, int)? _resolveSectionCounts(_ElfHeader header, Uint8List? section0, int entrySize) {
  int shnum = header.shnum;
  int shstrndx = header.shstrndx;
  if (header.needsExtendedSection0) {
    if (section0 == null || section0.length < header.shentsize) {
      return null;
    }
    final data = ByteData.sublistView(section0);
    if (shnum == 0) {
      shnum = header.is64Bit
          ? data.getUint64(32, header.endian)
          : data.getUint32(20, header.endian);
    }
    if (shstrndx == _kShnXindex) {
      shstrndx = header.is64Bit
          ? data.getUint32(40, header.endian)
          : data.getUint32(24, header.endian);
    }
  }
  if (shnum <= 0 || shstrndx <= 0 || shstrndx >= shnum) {
    return null;
  }
  if (shnum > _kMaxSectionTableSize ~/ header.shentsize) {
    return null;
  }
  final int tableSize = shnum * header.shentsize;
  if (tableSize > entrySize - header.shoff) {
    return null;
  }
  return (shnum, shstrndx);
}

(int, int)? _readShstrtabLocation(
  _ElfHeader header,
  Uint8List shTable,
  int shstrndx,
  int entrySize,
) {
  final int offset = shstrndx * header.shentsize;
  final data = ByteData.sublistView(shTable);
  final int shType = data.getUint32(offset + 4, header.endian);
  if (shType != _kShtStrtab) {
    return null;
  }
  final int shstrOff = header.is64Bit
      ? data.getUint64(offset + 24, header.endian)
      : data.getUint32(offset + 16, header.endian);
  final int shstrSize = header.is64Bit
      ? data.getUint64(offset + 32, header.endian)
      : data.getUint32(offset + 20, header.endian);
  if (shstrOff < 0 ||
      shstrSize <= 0 ||
      shstrSize > _kMaxShstrtabSize ||
      shstrOff > entrySize ||
      shstrSize > entrySize - shstrOff) {
    return null;
  }
  return (shstrOff, shstrSize);
}

bool _sectionTableHasDebugSection(
  _ElfHeader header,
  Uint8List shTable,
  int shnum,
  Uint8List shstrtab,
  int entrySize,
) {
  // Per ELF specification, a valid string table is terminated by a NUL byte.
  // Checking this once guarantees the non-NUL prefix comparisons below cannot
  // run past the end of a section name.
  if (shstrtab.isEmpty || shstrtab.last != 0) {
    return false;
  }
  final data = ByteData.sublistView(shTable);
  for (var i = 0; i < shnum; i++) {
    final int offset = i * header.shentsize;
    final int shType = data.getUint32(offset + 4, header.endian);
    if (shType == _kShtNull || shType == _kShtNobits) {
      continue;
    }
    final int shOffset = header.is64Bit
        ? data.getUint64(offset + 24, header.endian)
        : data.getUint32(offset + 16, header.endian);
    final int shSize = header.is64Bit
        ? data.getUint64(offset + 32, header.endian)
        : data.getUint32(offset + 20, header.endian);
    if (shOffset < 0 || shSize <= 0 || shOffset > entrySize || shSize > entrySize - shOffset) {
      continue;
    }
    final int nameOffset = data.getUint32(offset, header.endian);
    if (nameOffset >= shstrtab.length) {
      continue;
    }
    if (_matchesPrefix(shstrtab, nameOffset, _kDebugPrefix) ||
        _matchesPrefix(shstrtab, nameOffset, _kZdebugPrefix)) {
      return true;
    }
  }
  return false;
}

bool _matchesPrefix(Uint8List bytes, int start, List<int> prefix) {
  if (bytes.length - start < prefix.length) {
    return false;
  }
  for (var i = 0; i < prefix.length; i++) {
    if (bytes[start + i] != prefix[i]) {
      return false;
    }
  }
  return true;
}

bool _hasDebugSectionsStored(RandomAccessFile raf, int dataOffset, int entrySize) {
  if (entrySize < _kElf32HeaderSize) {
    return false;
  }
  final Uint8List? headerBytes = _readExact(
    raf,
    dataOffset,
    math.min(_kElf64HeaderSize, entrySize),
  );
  if (headerBytes == null) {
    return false;
  }
  final _ElfHeader? header = _parseElfHeader(headerBytes, entrySize);
  if (header == null) {
    return false;
  }
  Uint8List? section0;
  if (header.needsExtendedSection0) {
    section0 = _readExact(raf, dataOffset + header.shoff, header.shentsize);
  }
  final (int, int)? counts = _resolveSectionCounts(header, section0, entrySize);
  if (counts == null) {
    return false;
  }
  final (int shnum, int shstrndx) = counts;
  final Uint8List? shTable = _readExact(raf, dataOffset + header.shoff, shnum * header.shentsize);
  if (shTable == null) {
    return false;
  }
  final (int, int)? shstr = _readShstrtabLocation(header, shTable, shstrndx, entrySize);
  if (shstr == null) {
    return false;
  }
  final (int shstrOff, int shstrSize) = shstr;
  final Uint8List? shstrtab = _readExact(raf, dataOffset + shstrOff, shstrSize);
  if (shstrtab == null) {
    return false;
  }
  return _sectionTableHasDebugSection(header, shTable, shnum, shstrtab, entrySize);
}

bool _hasDebugSectionsDeflated(
  RandomAccessFile raf,
  int dataOffset,
  int compressedSize,
  int entrySize,
) {
  if (entrySize < _kElf32HeaderSize) {
    return false;
  }
  final int headerTargetSize = math.min(_kElf64HeaderSize, entrySize);
  final headerBuf = Uint8List(headerTargetSize);
  _ElfHeader? header;
  Uint8List? shTableBuf;
  Uint8List? tailBuf;
  var tailStart = 0;
  var shnum = 0;
  var shstrndx = 0;
  var stopOffset = headerTargetSize;
  var aborted = false;
  var streamOffset = 0;

  _streamInflate(raf, dataOffset, compressedSize, (List<int> chunk) {
    if (header == null) {
      _copyOverlap(chunk, streamOffset, headerBuf, 0);
      if (streamOffset + chunk.length >= headerTargetSize) {
        header = _parseElfHeader(headerBuf, entrySize);
        if (header == null) {
          aborted = true;
          return false;
        }
        if (header!.needsExtendedSection0) {
          // Stop after capturing the ELF header; resolve extended section counts via a slice pass.
          return false;
        }
        final (int, int)? counts = _resolveSectionCounts(header!, null, entrySize);
        if (counts == null) {
          aborted = true;
          return false;
        }
        (shnum, shstrndx) = counts;
        final int tableSize = shnum * header!.shentsize;
        shTableBuf = Uint8List(tableSize);
        tailStart = math.max(0, header!.shoff - _kTailWindowSize);
        tailBuf = Uint8List(header!.shoff - tailStart);
        stopOffset = header!.shoff + tableSize;
        if (streamOffset > 0) {
          // Backfill bytes already inflated before the header completed (for
          // example, ELF32 sections or `.shstrtab` starting at offset 52 when
          // an earlier chunk ended in 52..63).
          final prefix = Uint8List.sublistView(headerBuf, 0, streamOffset);
          _copyOverlap(prefix, 0, tailBuf!, tailStart);
          _copyOverlap(prefix, 0, shTableBuf!, header!.shoff);
        }
      }
    }
    if (tailBuf != null) {
      _copyOverlap(chunk, streamOffset, tailBuf!, tailStart);
    }
    if (shTableBuf != null) {
      _copyOverlap(chunk, streamOffset, shTableBuf!, header!.shoff);
    }
    streamOffset += chunk.length;
    return streamOffset < stopOffset;
  });

  if (aborted || header == null) {
    return false;
  }

  final _ElfHeader parsedHeader = header!;
  if (parsedHeader.needsExtendedSection0) {
    final Uint8List? section0 = _readDeflatedSlice(
      raf,
      dataOffset,
      compressedSize,
      parsedHeader.shoff,
      parsedHeader.shentsize,
    );
    final (int, int)? counts = _resolveSectionCounts(parsedHeader, section0, entrySize);
    if (counts == null) {
      return false;
    }
    (shnum, shstrndx) = counts;
    shTableBuf = _readDeflatedSlice(
      raf,
      dataOffset,
      compressedSize,
      parsedHeader.shoff,
      shnum * parsedHeader.shentsize,
    );
    tailBuf = null;
  } else if (streamOffset < stopOffset) {
    return false;
  }

  final shTable = shTableBuf;
  if (shTable == null) {
    return false;
  }
  final (int, int)? shstr = _readShstrtabLocation(parsedHeader, shTable, shstrndx, entrySize);
  if (shstr == null) {
    return false;
  }
  final (int shstrOff, int shstrSize) = shstr;
  Uint8List? shstrtab;
  if (tailBuf != null && shstrOff >= tailStart && shstrOff + shstrSize <= parsedHeader.shoff) {
    final int rel = shstrOff - tailStart;
    shstrtab = Uint8List.sublistView(tailBuf!, rel, rel + shstrSize);
  } else if (shstrOff >= parsedHeader.shoff &&
      shstrOff + shstrSize <= parsedHeader.shoff + shTable.length) {
    final int rel = shstrOff - parsedHeader.shoff;
    shstrtab = Uint8List.sublistView(shTable, rel, rel + shstrSize);
  } else {
    shstrtab = _readDeflatedSlice(raf, dataOffset, compressedSize, shstrOff, shstrSize);
  }
  if (shstrtab == null) {
    return false;
  }
  return _sectionTableHasDebugSection(parsedHeader, shTable, shnum, shstrtab, entrySize);
}

Uint8List? _readDeflatedSlice(
  RandomAccessFile raf,
  int dataOffset,
  int compressedSize,
  int start,
  int length,
) {
  final result = Uint8List(length);
  final int end = start + length;
  var streamOffset = 0;
  _streamInflate(raf, dataOffset, compressedSize, (List<int> chunk) {
    _copyOverlap(chunk, streamOffset, result, start);
    streamOffset += chunk.length;
    return streamOffset < end;
  });
  return streamOffset >= end ? result : null;
}

void _streamInflate(
  RandomAccessFile raf,
  int dataOffset,
  int compressedSize,
  bool Function(List<int> chunk) onChunk,
) {
  raf.setPositionSync(dataOffset);
  final filter = RawZLibFilter.inflateFilter(raw: true);
  final inputBuf = Uint8List(_kInflateChunkSize);
  var remaining = compressedSize;
  while (remaining > 0) {
    final int toRead = math.min(remaining, inputBuf.length);
    final int bytesRead = raf.readIntoSync(inputBuf, 0, toRead);
    if (bytesRead == 0) {
      return;
    }
    remaining -= bytesRead;
    filter.process(inputBuf, 0, bytesRead);
    while (true) {
      final List<int>? out = filter.processed(flush: false);
      if (out == null) {
        break;
      }
      if (out.isNotEmpty && !onChunk(out)) {
        return;
      }
    }
  }
  while (true) {
    final List<int>? out = filter.processed(end: true);
    if (out == null) {
      break;
    }
    if (out.isNotEmpty && !onChunk(out)) {
      return;
    }
  }
}

void _copyOverlap(List<int> chunk, int chunkOffset, Uint8List dest, int destStart) {
  final int copyStart = math.max(chunkOffset, destStart);
  final int copyEnd = math.min(chunkOffset + chunk.length, destStart + dest.length);
  if (copyStart < copyEnd) {
    dest.setRange(copyStart - destStart, copyEnd - destStart, chunk, copyStart - chunkOffset);
  }
}

Uint8List? _readExact(RandomAccessFile raf, int offset, int length) {
  if (offset < 0 || length < 0) {
    return null;
  }
  if (length == 0) {
    return Uint8List(0);
  }
  raf.setPositionSync(offset);
  final buffer = Uint8List(length);
  var totalRead = 0;
  while (totalRead < length) {
    final int bytesRead = raf.readIntoSync(buffer, totalRead);
    if (bytesRead == 0) {
      return null;
    }
    totalRead += bytesRead;
  }
  return buffer;
}

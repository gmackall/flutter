// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:math' as math;
import 'dart:typed_data';

import 'package:file/memory.dart';
import 'package:flutter_tools/src/android/apk_debug_symbols.dart';
import 'package:flutter_tools/src/base/file_system.dart';
import 'package:flutter_tools/src/base/io.dart';
import 'package:flutter_tools/src/base/logger.dart';
import 'package:flutter_tools/src/convert.dart';
import 'package:test/fake.dart';

import '../../src/common.dart';

class _TestSection {
  const _TestSection(this.name, {this.type = 1, this.size = 16, this.overrideOffset});

  final String name;
  final int type;
  final int size;
  final int? overrideOffset;
}

/// Builds a minimal synthetic ELF32 or ELF64 binary with the requested sections.
Uint8List _buildElf(
  List<_TestSection> sections, {
  bool is64Bit = true,
  Endian endian = Endian.little,
  int paddingBeforeShoff = 0,
  bool useExtendedSection0 = false,
  int? overrideShstrtabType,
  bool unterminatedShstrtab = false,
  bool zeroShoff = false,
  bool truncateShTable = false,
  bool corruptMagic = false,
}) {
  final headerSize = is64Bit ? 64 : 52;
  final shentsize = is64Bit ? 64 : 40;
  final allSections = <_TestSection>[...sections, const _TestSection('.shstrtab', type: 3)];

  // Build .shstrtab: leading NUL byte, then NUL-terminated section names.
  final shstrBuilder = BytesBuilder()..addByte(0);
  final nameOffsets = <int>[];
  for (final section in allSections) {
    nameOffsets.add(shstrBuilder.length);
    shstrBuilder
      ..add(ascii.encode(section.name))
      ..addByte(0);
  }
  final Uint8List shstrBytes = shstrBuilder.takeBytes();
  if (unterminatedShstrtab && shstrBytes.isNotEmpty) {
    shstrBytes[shstrBytes.length - 1] = 0x58; // 'X'
  }

  final shstrOffset = headerSize;
  int payloadCursor = shstrOffset + shstrBytes.length;
  final sectionOffsets = <int>[];
  for (final section in allSections) {
    final bool hasFilePayload =
        section.name != '.shstrtab' &&
        section.type != 8 &&
        section.size > 0 &&
        section.overrideOffset == null;
    if (hasFilePayload) {
      sectionOffsets.add(payloadCursor);
      payloadCursor += section.size;
    } else {
      sectionOffsets.add(section.overrideOffset ?? 0);
    }
  }
  final int shoff = payloadCursor + paddingBeforeShoff;
  // Section 0 is SHT_NULL, followed by allSections (last is .shstrtab).
  final int shnum = 1 + allSections.length;
  final int shstrndx = shnum - 1;
  final int tableSize = shnum * shentsize;
  final int totalSize = truncateShTable ? shoff + tableSize - 4 : shoff + tableSize;

  final bytes = Uint8List(totalSize);
  final data = ByteData.sublistView(bytes);
  if (!corruptMagic) {
    bytes.setRange(0, 4, const <int>[0x7f, 0x45, 0x4c, 0x46]);
  }
  bytes[4] = is64Bit ? 2 : 1;
  bytes[5] = endian == Endian.little ? 1 : 2;
  bytes[6] = 1; // EV_CURRENT

  final headerShoff = zeroShoff ? 0 : shoff;
  final headerShnum = useExtendedSection0 ? 0 : shnum;
  final headerShstrndx = useExtendedSection0 ? 0xffff : shstrndx;
  if (is64Bit) {
    data.setUint64(40, headerShoff, endian);
    data.setUint16(58, shentsize, endian);
    data.setUint16(60, headerShnum, endian);
    data.setUint16(62, headerShstrndx, endian);
  } else {
    data.setUint32(32, headerShoff, endian);
    data.setUint16(46, shentsize, endian);
    data.setUint16(48, headerShnum, endian);
    data.setUint16(50, headerShstrndx, endian);
  }

  bytes.setRange(shstrOffset, shstrOffset + shstrBytes.length, shstrBytes);

  void writeSectionHeader(
    int index, {
    required int nameOffset,
    required int type,
    int offset = 0,
    int size = 0,
    int link = 0,
  }) {
    final int base = shoff + index * shentsize;
    if (base + shentsize > bytes.length) {
      return;
    }
    data.setUint32(base, nameOffset, endian);
    data.setUint32(base + 4, type, endian);
    if (is64Bit) {
      data.setUint64(base + 24, offset, endian);
      data.setUint64(base + 32, size, endian);
      data.setUint32(base + 40, link, endian);
    } else {
      data.setUint32(base + 16, offset, endian);
      data.setUint32(base + 20, size, endian);
      data.setUint32(base + 24, link, endian);
    }
  }

  writeSectionHeader(
    0,
    nameOffset: 0,
    type: 0,
    size: useExtendedSection0 ? shnum : 0,
    link: useExtendedSection0 ? shstrndx : 0,
  );
  for (var i = 0; i < allSections.length; i++) {
    final _TestSection section = allSections[i];
    final isShstrtab = i == allSections.length - 1;
    writeSectionHeader(
      i + 1,
      nameOffset: nameOffsets[i],
      type: isShstrtab ? (overrideShstrtabType ?? section.type) : section.type,
      offset: isShstrtab ? shstrOffset : sectionOffsets[i],
      size: isShstrtab ? shstrBytes.length : section.size,
    );
  }
  return bytes;
}

class _TestZipEntry {
  const _TestZipEntry({
    required this.nameBytes,
    required this.payload,
    this.method = 0,
    this.flags = 0,
    this.localExtraLength = 0,
    this.useZip64Extra = false,
    this.overrideCompressedSize,
    this.overrideUncompressedSize,
    this.rawPayloadOverride,
  });

  factory _TestZipEntry.named(
    String name,
    Uint8List payload, {
    int method = 0,
    int flags = 0,
    int localExtraLength = 0,
    bool useZip64Extra = false,
    int? overrideCompressedSize,
    int? overrideUncompressedSize,
    Uint8List? rawPayloadOverride,
  }) {
    return _TestZipEntry(
      nameBytes: Uint8List.fromList(utf8.encode(name)),
      payload: payload,
      method: method,
      flags: flags,
      localExtraLength: localExtraLength,
      useZip64Extra: useZip64Extra,
      overrideCompressedSize: overrideCompressedSize,
      overrideUncompressedSize: overrideUncompressedSize,
      rawPayloadOverride: rawPayloadOverride,
    );
  }

  final Uint8List nameBytes;
  final Uint8List payload;
  final int method;
  final int flags;
  final int localExtraLength;
  final bool useZip64Extra;
  final int? overrideCompressedSize;
  final int? overrideUncompressedSize;
  final Uint8List? rawPayloadOverride;
}

Uint8List _buildZip(
  List<_TestZipEntry> entries, {
  Uint8List? comment,
  int signingBlockGap = 0,
  bool useZip64Eocd = false,
  bool entriesOnDiskSentinelOnly = false,
  bool omitZip64Records = false,
  bool zeroStandardEocdCd = false,
}) {
  final out = BytesBuilder();
  final centralDir = BytesBuilder();

  for (final entry in entries) {
    final Uint8List storedBytes;
    if (entry.rawPayloadOverride != null) {
      storedBytes = entry.rawPayloadOverride!;
    } else if (entry.method == 8) {
      storedBytes = Uint8List.fromList(ZLibEncoder(raw: true).convert(entry.payload));
    } else {
      storedBytes = entry.payload;
    }

    final int localOffset = out.length;
    final int compressedSize = entry.overrideCompressedSize ?? storedBytes.length;
    final int uncompressedSize = entry.overrideUncompressedSize ?? entry.payload.length;

    final localHeader = ByteData(30)
      ..setUint32(0, 0x04034b50, Endian.little)
      ..setUint16(4, 20, Endian.little)
      ..setUint16(6, entry.flags, Endian.little)
      ..setUint16(8, entry.method, Endian.little)
      ..setUint32(18, compressedSize, Endian.little)
      ..setUint32(22, uncompressedSize, Endian.little)
      ..setUint16(26, entry.nameBytes.length, Endian.little)
      ..setUint16(28, entry.localExtraLength, Endian.little);
    out
      ..add(localHeader.buffer.asUint8List())
      ..add(entry.nameBytes)
      ..add(Uint8List(entry.localExtraLength))
      ..add(storedBytes);

    final extra = BytesBuilder();
    if (entry.useZip64Extra) {
      final zip64 = ByteData(28)
        ..setUint16(0, 0x0001, Endian.little)
        ..setUint16(2, 24, Endian.little)
        ..setUint64(4, uncompressedSize, Endian.little)
        ..setUint64(12, compressedSize, Endian.little)
        ..setUint64(20, localOffset, Endian.little);
      extra.add(zip64.buffer.asUint8List());
    }
    final Uint8List extraBytes = extra.takeBytes();

    final cdHeader = ByteData(46)
      ..setUint32(0, 0x02014b50, Endian.little)
      ..setUint16(4, 45, Endian.little)
      ..setUint16(6, 45, Endian.little)
      ..setUint16(8, entry.flags, Endian.little)
      ..setUint16(10, entry.method, Endian.little)
      ..setUint32(20, entry.useZip64Extra ? 0xffffffff : compressedSize, Endian.little)
      ..setUint32(24, entry.useZip64Extra ? 0xffffffff : uncompressedSize, Endian.little)
      ..setUint16(28, entry.nameBytes.length, Endian.little)
      ..setUint16(30, extraBytes.length, Endian.little)
      ..setUint32(42, entry.useZip64Extra ? 0xffffffff : localOffset, Endian.little);
    centralDir
      ..add(cdHeader.buffer.asUint8List())
      ..add(entry.nameBytes)
      ..add(extraBytes);
  }

  if (signingBlockGap > 0) {
    out.add(Uint8List(signingBlockGap));
  }

  final int cdOffset = out.length;
  final Uint8List cdBytes = centralDir.takeBytes();
  out.add(cdBytes);

  final bool writeZip64 = (useZip64Eocd || entriesOnDiskSentinelOnly) && !omitZip64Records;
  if (writeZip64) {
    final int zip64EocdOffset = out.length;
    final zip64Eocd = ByteData(56)
      ..setUint32(0, 0x06064b50, Endian.little)
      ..setUint64(4, 44, Endian.little)
      ..setUint64(24, entries.length, Endian.little)
      ..setUint64(32, entries.length, Endian.little)
      ..setUint64(40, cdBytes.length, Endian.little)
      ..setUint64(48, cdOffset, Endian.little);
    final locator = ByteData(20)
      ..setUint32(0, 0x07064b50, Endian.little)
      ..setUint64(8, zip64EocdOffset, Endian.little)
      ..setUint32(16, 1, Endian.little);
    out
      ..add(zip64Eocd.buffer.asUint8List())
      ..add(locator.buffer.asUint8List());
  }

  final Uint8List commentBytes = comment ?? Uint8List(0);
  final bool sentinelEntriesOnDisk = useZip64Eocd || entriesOnDiskSentinelOnly;
  final int eocdEntryCount = useZip64Eocd ? 0xffff : (zeroStandardEocdCd ? 0 : entries.length);
  final int eocdCdSize = useZip64Eocd ? 0xffffffff : (zeroStandardEocdCd ? 0 : cdBytes.length);
  final eocdCdOffset = useZip64Eocd ? 0xffffffff : (zeroStandardEocdCd ? 0 : cdOffset);
  final eocd = ByteData(22)
    ..setUint32(0, 0x06054b50, Endian.little)
    ..setUint16(8, sentinelEntriesOnDisk ? 0xffff : entries.length, Endian.little)
    ..setUint16(10, eocdEntryCount, Endian.little)
    ..setUint32(12, eocdCdSize, Endian.little)
    ..setUint32(16, eocdCdOffset, Endian.little)
    ..setUint16(20, commentBytes.length, Endian.little);
  out
    ..add(eocd.buffer.asUint8List())
    ..add(commentBytes);
  return out.takeBytes();
}

void main() {
  late MemoryFileSystem fileSystem;
  late BufferLogger logger;

  setUp(() {
    fileSystem = MemoryFileSystem.test();
    logger = BufferLogger.test();
  });

  File writeApk(String name, Uint8List bytes) {
    return fileSystem.file(name)..writeAsBytesSync(bytes);
  }

  test('detects unstripped stored ELF64 libflutter.so and ELF32 libapp.so sorted by path', () {
    final Uint8List flutterElf = _buildElf(const <_TestSection>[
      _TestSection('.text'),
      _TestSection('.debug_info', size: 128),
    ]);
    final Uint8List appElf = _buildElf(const <_TestSection>[
      _TestSection('.text'),
      _TestSection('.debug_line', size: 64),
    ], is64Bit: false);
    final Uint8List strippedElf = _buildElf(const <_TestSection>[
      _TestSection('.text'),
      _TestSection('.rodata'),
    ]);
    final File apk = writeApk(
      'app.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/armeabi-v7a/libapp.so', appElf),
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', flutterElf),
        _TestZipEntry.named('lib/x86_64/libflutter.so', strippedElf),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: flutterElf.length,
      ),
      UnstrippedNativeLibrary(
        entryPath: 'lib/armeabi-v7a/libapp.so',
        uncompressedSize: appElf.length,
      ),
    ]);
  });

  test('supports big-endian ELF32/ELF64 and .zdebug_ sections', () {
    final Uint8List elf64Be = _buildElf(const <_TestSection>[
      _TestSection('.zdebug_info'),
    ], endian: Endian.big);
    final Uint8List elf32Be = _buildElf(
      const <_TestSection>[_TestSection('.debug_abbrev')],
      is64Bit: false,
      endian: Endian.big,
    );
    final File apk = writeApk(
      'be.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', elf64Be),
        _TestZipEntry.named('lib/armeabi-v7a/libapp.so', elf32Be),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), hasLength(2));
  });

  test('detects deflated libraries with .shstrtab inside and outside the 64 KiB tail window', () {
    final Uint8List closeUnstripped = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final Uint8List closeStripped = _buildElf(const <_TestSection>[_TestSection('.text')]);
    // Simulate a large .strtab separating .shstrtab from the section header table.
    final Uint8List farUnstripped = _buildElf(const <_TestSection>[
      _TestSection('.debug_str'),
    ], paddingBeforeShoff: 128 * 1024);
    final Uint8List farStripped = _buildElf(const <_TestSection>[
      _TestSection('.text'),
    ], paddingBeforeShoff: 128 * 1024);

    final File apk = writeApk(
      'deflated.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', closeUnstripped, method: 8),
        _TestZipEntry.named('lib/arm64-v8a/libapp.so', closeStripped, method: 8),
        _TestZipEntry.named('lib/armeabi-v7a/libflutter.so', farUnstripped, method: 8),
        _TestZipEntry.named('lib/armeabi-v7a/libapp.so', farStripped, method: 8),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: closeUnstripped.length,
      ),
      UnstrippedNativeLibrary(
        entryPath: 'lib/armeabi-v7a/libflutter.so',
        uncompressedSize: farUnstripped.length,
      ),
    ]);
  });

  test('handles ZIP local-header extra padding, signing block gap, and fake EOCDs in comment', () {
    final Uint8List elf = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    // A fake EOCD with >= 22 trailing bytes and an inconsistent comment length.
    final fakeInconsistent = ByteData(22)
      ..setUint32(0, 0x06054b50, Endian.little)
      ..setUint16(20, 99, Endian.little);
    // A fake EOCD whose commentLength matches end-of-file (0), with an invalid
    // diskNumber so the scanner must continue past it to the real EOCD.
    final fakeMatchingLength = ByteData(22)
      ..setUint32(0, 0x06054b50, Endian.little)
      ..setUint16(4, 2, Endian.little)
      ..setUint16(20, 0, Endian.little);
    final comment = Uint8List.fromList(<int>[
      ...ascii.encode('prefix'),
      ...fakeInconsistent.buffer.asUint8List(),
      ...ascii.encode('middle-padding-bytes-0123456789'),
      ...fakeMatchingLength.buffer.asUint8List(),
    ]);
    final File apk = writeApk(
      'aligned.apk',
      _buildZip(
        <_TestZipEntry>[
          _TestZipEntry.named('lib/arm64-v8a/libflutter.so', elf, localExtraLength: 17),
        ],
        signingBlockGap: 4096,
        comment: comment,
      ),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: elf.length,
      ),
    ]);
  });

  test('handles ZIP64 EOCD triggered by entriesOnDisk sentinel alone', () {
    final Uint8List elf = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    // Zero the standard EOCD's CD fields so only the ZIP64 EOCD can locate the entry.
    final File apk = writeApk(
      'zip64_disk_entries.apk',
      _buildZip(
        <_TestZipEntry>[_TestZipEntry.named('lib/arm64-v8a/libflutter.so', elf)],
        entriesOnDiskSentinelOnly: true,
        zeroStandardEocdCd: true,
      ),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: elf.length,
      ),
    ]);
  });

  test('skips archive cleanly when entriesOnDisk sentinel lacks a ZIP64 locator', () {
    final Uint8List elf = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    // Standard EOCD still holds valid non-sentinel CD pointers, so ignoring the
    // entriesOnDisk 0xffff sentinel would falsely succeed instead of skipping.
    final File apk = writeApk(
      'zip64_missing_locator.apk',
      _buildZip(
        <_TestZipEntry>[_TestZipEntry.named('lib/arm64-v8a/libflutter.so', elf)],
        entriesOnDiskSentinelOnly: true,
        omitZip64Records: true,
      ),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), isEmpty);
    expect(logger.traceText, contains('could not read ZIP central directory'));
  });

  test('handles ZIP64 EOCD and ZIP64 entry extra fields', () {
    final Uint8List elf = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final File apk = writeApk(
      'zip64.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', elf, useZip64Extra: true),
      ], useZip64Eocd: true),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: elf.length,
      ),
    ]);
  });

  test('handles ELF extended section numbering for stored and deflated entries', () {
    final Uint8List storedElf = _buildElf(const <_TestSection>[
      _TestSection('.debug_info'),
    ], useExtendedSection0: true);
    final Uint8List deflatedElf = _buildElf(const <_TestSection>[
      _TestSection('.debug_line'),
    ], useExtendedSection0: true);
    final File apk = writeApk(
      'xindex.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', storedElf),
        _TestZipEntry.named('lib/armeabi-v7a/libapp.so', deflatedElf, method: 8),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), hasLength(2));
  });

  test('detects deflated ELF32 when inflate chunk splits between bytes 52 and 63', () {
    // `.shstrtab` starts at offset 52 (immediately after the 52-byte ELF32 header).
    final Uint8List elf32 = _buildElf(const <_TestSection>[
      _TestSection('.debug_info'),
    ], is64Bit: false);
    const splitAt = 58; // Strictly inside 52..63 so chunk 1 ends mid-`.shstrtab`.
    final Uint8List rawDeflate = _encodeStoredDeflateBlocks(elf32, splitAt: splitAt);
    const name = 'lib/armeabi-v7a/libflutter.so';
    final File backing = writeApk(
      'elf32_split.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named(name, elf32, method: 8, rawPayloadOverride: rawDeflate),
      ]),
    );
    // Entry 0's payload starts at 30 + name.length; cap that first read to the
    // exact first stored-deflate block (5-byte header + 58 payload bytes).
    final wrapped = _FirstReadCappedFile(
      backing,
      capOffset: 30 + name.length,
      capLength: 5 + splitAt,
    );

    expect(findUnstrippedFlutterLibraries(wrapped, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(entryPath: name, uncompressedSize: elf32.length),
    ]);
    expect(wrapped.appliedCap, isTrue);
  });

  test('ignores out-of-range debug section offsets and unterminated .shstrtab', () {
    final Uint8List base = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final Uint8List offsetPastEnd = _buildElf(<_TestSection>[
      _TestSection('.debug_info', overrideOffset: base.length + 100),
    ]);
    final Uint8List spanPastEnd = _buildElf(<_TestSection>[
      _TestSection('.debug_info', size: base.length, overrideOffset: 64),
    ]);
    final Uint8List unterminated = _buildElf(const <_TestSection>[
      _TestSection('.debug_info'),
    ], unterminatedShstrtab: true);
    final File apk = writeApk(
      'bounds.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', offsetPastEnd),
        _TestZipEntry.named('lib/armeabi-v7a/libflutter.so', spanPastEnd),
        _TestZipEntry.named('lib/x86_64/libflutter.so', unterminated),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), isEmpty);
  });

  test('continues scanning valid siblings after malformed entries', () {
    final Uint8List validUnstripped = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final File apk = writeApk(
      'mixed_malformed.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named(
          'lib/armeabi-v7a/libflutter.so',
          validUnstripped,
          method: 8,
          rawPayloadOverride: Uint8List.fromList(<int>[0xde, 0xad, 0xbe, 0xef]),
        ),
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', validUnstripped),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), <UnstrippedNativeLibrary>[
      UnstrippedNativeLibrary(
        entryPath: 'lib/arm64-v8a/libflutter.so',
        uncompressedSize: validUnstripped.length,
      ),
    ]);
  });

  test('ignores stripped libraries, .symtab-only, empty/nobits debug, and non-Flutter paths', () {
    final Uint8List symtabOnly = _buildElf(const <_TestSection>[
      _TestSection('.text'),
      _TestSection('.symtab', type: 2),
      _TestSection('.strtab', type: 3),
    ]);
    final Uint8List emptyAndNobitsDebug = _buildElf(const <_TestSection>[
      _TestSection('.debug_info', size: 0),
      _TestSection('.debug_line', type: 8, size: 100),
    ]);
    final Uint8List unstripped = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final File apk = writeApk(
      'ignored.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', symtabOnly),
        _TestZipEntry.named('lib/armeabi-v7a/libapp.so', emptyAndNobitsDebug),
        _TestZipEntry.named('lib/arm64-v8a/libthirdparty.so', unstripped),
        _TestZipEntry.named('assets/libflutter.so', unstripped),
        _TestZipEntry.named('lib/libflutter.so', unstripped),
        _TestZipEntry.named('lib/arm64-v8a/nested/libflutter.so', unstripped),
        _TestZipEntry.named('base/lib/arm64-v8a/libflutter.so', unstripped),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), isEmpty);
  });

  test('tolerates non-UTF-8 unrelated entry names and deduplicates matching entries', () {
    final Uint8List unstripped = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final File apk = writeApk(
      'non_utf8.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry(
          nameBytes: Uint8List.fromList(<int>[
            ...ascii.encode('assets/some_long_name_'),
            0xff,
            0xfe,
          ]),
          payload: Uint8List.fromList(<int>[1, 2, 3]),
        ),
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', unstripped),
        _TestZipEntry.named('lib/arm64-v8a/libflutter.so', unstripped),
      ]),
    );

    expect(findUnstrippedFlutterLibraries(apk, logger: logger), hasLength(1));
  });

  test('returns empty cleanly for empty, missing, non-ZIP, empty ZIP, and malformed inputs', () {
    expect(findUnstrippedFlutterLibraries(fileSystem.file('missing.apk'), logger: logger), isEmpty);
    expect(
      findUnstrippedFlutterLibraries(writeApk('empty.apk', Uint8List(0)), logger: logger),
      isEmpty,
    );
    expect(
      findUnstrippedFlutterLibraries(writeApk('junk.apk', Uint8List(128)), logger: logger),
      isEmpty,
    );
    expect(
      findUnstrippedFlutterLibraries(
        writeApk('empty_zip.apk', _buildZip(<_TestZipEntry>[])),
        logger: logger,
      ),
      isEmpty,
    );

    final Uint8List validUnstripped = _buildElf(const <_TestSection>[_TestSection('.debug_info')]);
    final File malformedEntriesApk = writeApk(
      'malformed.apk',
      _buildZip(<_TestZipEntry>[
        _TestZipEntry.named(
          'lib/arm64-v8a/libflutter.so',
          validUnstripped,
          method: 8,
          rawPayloadOverride: Uint8List.fromList(<int>[0xde, 0xad, 0xbe, 0xef]),
        ),
        _TestZipEntry.named('lib/armeabi-v7a/libflutter.so', validUnstripped, flags: 0x1),
        _TestZipEntry.named('lib/x86_64/libflutter.so', validUnstripped, method: 99),
        _TestZipEntry.named(
          'lib/x86/libflutter.so',
          validUnstripped,
          overrideUncompressedSize: validUnstripped.length + 1,
        ),
        _TestZipEntry.named(
          'lib/arm64-v8a/libapp.so',
          _buildElf(const <_TestSection>[_TestSection('.debug_info')], corruptMagic: true),
        ),
        _TestZipEntry.named(
          'lib/armeabi-v7a/libapp.so',
          _buildElf(const <_TestSection>[_TestSection('.debug_info')], zeroShoff: true),
        ),
        _TestZipEntry.named(
          'lib/x86_64/libapp.so',
          _buildElf(const <_TestSection>[_TestSection('.debug_info')], truncateShTable: true),
        ),
        _TestZipEntry.named(
          'lib/x86/libapp.so',
          _buildElf(const <_TestSection>[_TestSection('.debug_info')], overrideShstrtabType: 8),
        ),
      ]),
    );
    expect(findUnstrippedFlutterLibraries(malformedEntriesApk, logger: logger), isEmpty);
    expect(logger.traceText, isNotEmpty);
  });

  test('UnstrippedNativeLibrary implements value equality and toString', () {
    const a = UnstrippedNativeLibrary(
      entryPath: 'lib/arm64-v8a/libflutter.so',
      uncompressedSize: 10,
    );
    const b = UnstrippedNativeLibrary(
      entryPath: 'lib/arm64-v8a/libflutter.so',
      uncompressedSize: 10,
    );
    const c = UnstrippedNativeLibrary(
      entryPath: 'lib/arm64-v8a/libflutter.so',
      uncompressedSize: 20,
    );
    expect(a, equals(b));
    expect(a.hashCode, equals(b.hashCode));
    expect(a, isNot(equals(c)));
    expect(a.toString(), contains('lib/arm64-v8a/libflutter.so'));
  });
}

/// Encodes [data] as two RFC 1951 uncompressed raw-deflate blocks split at
/// [splitAt], so inflating the first `5 + splitAt` bytes emits exactly
/// [splitAt] bytes before the remaining bytes are read.
Uint8List _encodeStoredDeflateBlocks(Uint8List data, {required int splitAt}) {
  assert(splitAt > 0 && splitAt < data.length);
  final out = BytesBuilder();
  void writeBlock(Uint8List slice, {required bool isFinal}) {
    final int len = slice.length;
    final int nlen = (~len) & 0xffff;
    out
      ..addByte(isFinal ? 0x01 : 0x00)
      ..addByte(len & 0xff)
      ..addByte((len >> 8) & 0xff)
      ..addByte(nlen & 0xff)
      ..addByte((nlen >> 8) & 0xff)
      ..add(slice);
  }

  writeBlock(Uint8List.sublistView(data, 0, splitAt), isFinal: false);
  writeBlock(Uint8List.sublistView(data, splitAt), isFinal: true);
  return out.takeBytes();
}

class _FirstReadCappedFile extends Fake implements File {
  _FirstReadCappedFile(this._delegate, {required this.capOffset, required this.capLength});

  final File _delegate;
  final int capOffset;
  final int capLength;
  bool appliedCap = false;

  @override
  String get path => _delegate.path;

  @override
  RandomAccessFile openSync({FileMode mode = FileMode.read}) {
    return _FirstReadCappedRandomAccessFile(_delegate.openSync(mode: mode), this);
  }
}

class _FirstReadCappedRandomAccessFile extends Fake implements RandomAccessFile {
  _FirstReadCappedRandomAccessFile(this._delegate, this._owner);

  final RandomAccessFile _delegate;
  final _FirstReadCappedFile _owner;
  var _position = 0;

  @override
  int lengthSync() => _delegate.lengthSync();

  @override
  void setPositionSync(int position) {
    _position = position;
    _delegate.setPositionSync(position);
  }

  @override
  int readIntoSync(List<int> buffer, [int start = 0, int? end]) {
    int requestedEnd = end ?? buffer.length;
    if (!_owner.appliedCap && _position == _owner.capOffset) {
      requestedEnd = math.min(requestedEnd, start + _owner.capLength);
      _owner.appliedCap = true;
    }
    final int read = _delegate.readIntoSync(buffer, start, requestedEnd);
    _position += read;
    return read;
  }

  @override
  void closeSync() => _delegate.closeSync();
}

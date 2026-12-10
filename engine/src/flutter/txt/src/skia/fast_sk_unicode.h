// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_
#define FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_

#include "third_party/skia/modules/skunicode/include/SkUnicode.h"

namespace txt {

/// Returns a process-wide shared SkUnicode implementation that accelerates
/// simple printable ASCII and single Private Use Area icon strings (e.g.
/// Material/Cupertino icons) with exact UAX #9 / #14 / #29 parity while
/// delegating all other text to a shared SkUnicode_icu instance.
sk_sp<SkUnicode> GetSharedFastSkUnicode();

/// Pre-warms the underlying ICU break iterator cache (line + grapheme) off the
/// UI thread so non-ASCII/complex text never pays first-use ICU table load.
void WarmUpSharedUnicodeBreakIterators();

}  // namespace txt

#endif  // FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_

// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.view;

import android.os.Build;
import android.view.accessibility.AccessibilityNodeInfo;
import io.flutter.Build.API_LEVELS;

/**
 * Configurator for the {@link AccessibilityBridge.Role#TABLE} role. Sets the class name to
 * TableLayout and reports the table's dimensions as collection info.
 */
public class TableRoleConfigurator extends BaseRoleConfigurator {
  @Override
  protected void configureRole(
      AccessibilityNodeInfo result, AccessibilityBridge.SemanticsNode node) {
    result.setClassName("android.widget.TableLayout");

    // TODO(https://github.com/flutter/flutter/issues/190542): Dimensions are derived from direct
    // traversal-order children to avoid changing the semantics wire protocol or dart:ui API. This
    // matches DataTable and dense Tables, but does not preserve sparse or trailing empty rows and
    // columns (and dropped blank corner cells in plain Table can shift later headers by column
    // index) without plumbing explicit table dimensions and SemanticsNode.indexInParent.
    // Direct ROW, CELL, and COLUMN_HEADER nodes with Flag.IS_HIDDEN are intentionally still counted
    // so offscreen scrolled rows and cells keep their logical slots.
    // TODO(https://github.com/flutter/flutter/issues/192849): Support colSpan and rowSpan > 1
    // (see https://github.com/flutter/flutter/pull/177102).
    int rowCount = 0;
    int columnCount = 0;
    for (AccessibilityBridge.SemanticsNode row : node.childrenInTraversalOrder) {
      if (!row.hasRole(AccessibilityBridge.Role.ROW)) {
        continue;
      }
      rowCount++;
      int rowColumnCount = 0;
      for (AccessibilityBridge.SemanticsNode cell : row.childrenInTraversalOrder) {
        if (CellRoleConfigurator.isCell(cell)) {
          rowColumnCount++;
        }
      }
      columnCount = Math.max(columnCount, rowColumnCount);
    }

    if (rowCount == 0 || columnCount == 0) {
      // TalkBack needs a non-zero row and column count to announce entering and leaving a
      // collection. Omit collection info for empty tables or tables whose rows have no cells.
      return;
    }

    if (Build.VERSION.SDK_INT < API_LEVELS.API_33) {
      result.setCollectionInfo(obtainCollectionInfo(rowCount, columnCount));
    } else {
      result.setCollectionInfo(
          new AccessibilityNodeInfo.CollectionInfo(
              rowCount, // row count
              columnCount, // column count
              false // hierarchical
              ));
    }
  }

  @SuppressWarnings("deprecation")
  private static AccessibilityNodeInfo.CollectionInfo obtainCollectionInfo(
      int rowCount, int columnCount) {
    return AccessibilityNodeInfo.CollectionInfo.obtain(
        rowCount, // row count
        columnCount, // column count
        false // hierarchical
        );
  }
}

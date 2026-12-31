// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.view;

import android.os.Build;
import android.view.accessibility.AccessibilityNodeInfo;
import io.flutter.Build.API_LEVELS;

/**
 * Configurator for the {@link AccessibilityBridge.Role#CELL} and {@link
 * AccessibilityBridge.Role#COLUMN_HEADER} roles. Reports heading state and, when directly inside a
 * table row, the cell's position within its enclosing table as collection item info.
 */
public class CellRoleConfigurator extends BaseRoleConfigurator {
  static boolean isCell(AccessibilityBridge.SemanticsNode node) {
    return node.hasRole(AccessibilityBridge.Role.CELL)
        || node.hasRole(AccessibilityBridge.Role.COLUMN_HEADER);
  }

  @Override
  protected void configureRole(
      AccessibilityNodeInfo result, AccessibilityBridge.SemanticsNode node) {
    final boolean isColumnHeader = node.hasRole(AccessibilityBridge.Role.COLUMN_HEADER);
    if (isColumnHeader && Build.VERSION.SDK_INT >= API_LEVELS.API_28) {
      result.setHeading(true);
    }

    final AccessibilityBridge.SemanticsNode row = node.parent;
    if (row == null || !row.hasRole(AccessibilityBridge.Role.ROW)) {
      // Cells and column headers may be orphaned or nested inside another cell (for example,
      // TableCell wrapping a Semantics(role: columnHeader)). Leave BaseRoleConfigurator's output
      // and the columnHeader heading check above in place without emitting nested item info.
      return;
    }
    final AccessibilityBridge.SemanticsNode table = row.parent;
    if (table == null || !table.hasRole(AccessibilityBridge.Role.TABLE)) {
      return;
    }

    // TODO(https://github.com/flutter/flutter/issues/190542): Indices are computed as 0-based
    // ordinal positions among direct traversal-order rows and cells to avoid changing the
    // semantics wire protocol or dart:ui API. This matches DataTable and dense Tables, but does
    // not preserve sparse or trailing empty rows and columns (and dropped blank corner cells in
    // plain Table can shift later headers by column index) without plumbing
    // SemanticsNode.indexInParent.
    // Direct ROW, CELL, and COLUMN_HEADER nodes with Flag.IS_HIDDEN intentionally retain their
    // logical ordinal slots so offscreen scrolled rows and cells keep their positions.
    final int rowIndex = findRowIndex(table, row);
    if (rowIndex < 0) {
      return;
    }
    final int columnIndex = findColumnIndex(row, node);
    if (columnIndex < 0) {
      return;
    }

    // TableCell wraps its child in a CELL node, so a Semantics(role: columnHeader) inside a
    // TableCell appears as a sole COLUMN_HEADER child of the positioned CELL. Ignore IS_HIDDEN
    // children because AccessibilityBridge omits them from the exposed Android accessibility tree.
    final AccessibilityBridge.SemanticsNode soleChild =
        node.hasRole(AccessibilityBridge.Role.CELL) && node.childrenInTraversalOrder.size() == 1
            ? node.childrenInTraversalOrder.get(0)
            : null;
    final boolean hasSoleColumnHeaderChild =
        soleChild != null
            && soleChild.hasRole(AccessibilityBridge.Role.COLUMN_HEADER)
            && !soleChild.hasFlag(AccessibilityBridge.Flag.IS_HIDDEN);
    final boolean isHeading =
        isColumnHeader
            || node.hasFlag(AccessibilityBridge.Flag.IS_HEADER)
            || node.headingLevel > 0
            || hasSoleColumnHeaderChild;

    if (Build.VERSION.SDK_INT >= API_LEVELS.API_28) {
      result.setHeading(isHeading);
    }

    // TODO(https://github.com/flutter/flutter/issues/192849): Support colSpan and rowSpan > 1
    // (see https://github.com/flutter/flutter/pull/177102).
    if (Build.VERSION.SDK_INT < API_LEVELS.API_33) {
      result.setCollectionItemInfo(obtainCollectionItemInfo(rowIndex, columnIndex, isHeading));
    } else {
      result.setCollectionItemInfo(
          new AccessibilityNodeInfo.CollectionItemInfo(
              rowIndex, // row index
              1, // row span
              columnIndex, // column index
              1, // column span
              isHeading // is heading
              ));
    }
  }

  private static int findRowIndex(
      AccessibilityBridge.SemanticsNode table, AccessibilityBridge.SemanticsNode targetRow) {
    int index = 0;
    for (AccessibilityBridge.SemanticsNode child : table.childrenInTraversalOrder) {
      if (!child.hasRole(AccessibilityBridge.Role.ROW)) {
        continue;
      }
      if (child == targetRow) {
        return index;
      }
      index++;
    }
    return -1;
  }

  private static int findColumnIndex(
      AccessibilityBridge.SemanticsNode row, AccessibilityBridge.SemanticsNode targetCell) {
    int index = 0;
    for (AccessibilityBridge.SemanticsNode child : row.childrenInTraversalOrder) {
      if (!isCell(child)) {
        continue;
      }
      if (child == targetCell) {
        return index;
      }
      index++;
    }
    return -1;
  }

  @SuppressWarnings("deprecation")
  private static AccessibilityNodeInfo.CollectionItemInfo obtainCollectionItemInfo(
      int rowIndex, int columnIndex, boolean isHeading) {
    return AccessibilityNodeInfo.CollectionItemInfo.obtain(
        rowIndex, // row index
        1, // row span
        columnIndex, // column index
        1, // column span
        isHeading // is heading
        );
  }
}

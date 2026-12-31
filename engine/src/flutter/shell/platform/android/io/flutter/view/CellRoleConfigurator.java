// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.view;

import android.os.Build;
import android.view.accessibility.AccessibilityNodeInfo;
import io.flutter.Build.API_LEVELS;

/**
 * Configurator for the {@link AccessibilityBridge.Role#CELL} and {@link
 * AccessibilityBridge.Role#COLUMN_HEADER} roles. Reports a cell's position within its enclosing
 * table as collection item info.
 */
public class CellRoleConfigurator extends BaseRoleConfigurator {
  @Override
  @SuppressWarnings("deprecation")
  protected void configureRole(
      AccessibilityNodeInfo result, AccessibilityBridge.SemanticsNode node) {
    final boolean isColumnHeader = node.hasRole(AccessibilityBridge.Role.COLUMN_HEADER);
    if (isColumnHeader && Build.VERSION.SDK_INT >= API_LEVELS.API_28) {
      result.setHeading(true);
    }

    final AccessibilityBridge.SemanticsNode row = node.parent;
    if (row == null || !row.hasRole(AccessibilityBridge.Role.ROW)) {
      // Cells may also be nested inside another cell (for example, TableCell wrapping a
      // columnHeader), in which case there is no table position to report here. Leave whatever
      // BaseRoleConfigurator and the columnHeader heading check above computed in place.
      return;
    }
    final AccessibilityBridge.SemanticsNode table = row.parent;
    if (table == null || !table.hasRole(AccessibilityBridge.Role.TABLE)) {
      return;
    }

    final int rowIndex = row.indexInParent;
    final int columnIndex = node.indexInParent;
    if (rowIndex < 0
        || columnIndex < 0
        || rowIndex == Integer.MAX_VALUE
        || columnIndex == Integer.MAX_VALUE) {
      return;
    }

    // TableCell wraps its child in a CELL node, so a Semantics(role: columnHeader) inside a
    // TableCell appears as a sole COLUMN_HEADER child of the positioned CELL.
    final boolean hasSoleColumnHeaderChild =
        node.hasRole(AccessibilityBridge.Role.CELL)
            && node.childrenInTraversalOrder.size() == 1
            && node.childrenInTraversalOrder.get(0).hasRole(AccessibilityBridge.Role.COLUMN_HEADER);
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
      result.setCollectionItemInfo(
          AccessibilityNodeInfo.CollectionItemInfo.obtain(
              rowIndex, // row index
              1, // row span
              columnIndex, // column index
              1, // column span
              isHeading // is heading
              ));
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
}

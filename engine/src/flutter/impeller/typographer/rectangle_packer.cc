// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/typographer/rectangle_packer.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "flutter/fml/logging.h"

namespace impeller {

// Pack rectangles and track the current silhouette
// Based, in part, on Jukka Jylanki's work at http://clb.demon.fi
// and ported from Skia's implementation
// https://github.com/google/skia/blob/b5de4b8ae95c877a9ecfad5eab0765bc22550301/src/gpu/RectanizerSkyline.cpp
class SkylineRectanglePacker final : public RectanglePacker {
 public:
  SkylineRectanglePacker(int w, int h) : RectanglePacker(w, h) { Reset(); }

  ~SkylineRectanglePacker() final {}

  void Reset() final {
    area_so_far_ = 0;
    skyline_.clear();
    skyline_.push_back(SkylineSegment{0, 0, width()});
  }

  bool AddRect(int w, int h, IPoint16* loc) final;

  Scalar PercentFull() const final {
    return area_so_far_ / (static_cast<float>(width()) * height());
  }

 private:
  struct SkylineSegment {
    int x_;
    int y_;
    int width_;
  };

  std::vector<SkylineSegment> skyline_;

  int32_t area_so_far_ = 0;

  // Can a width x height rectangle fit in the free space represented by
  // the skyline segments >= 'skyline_index'? If so, return true and fill in
  // 'y' with the y-location at which it fits (the x location is pulled from
  // 'skyline_index's segment.
  bool RectangleFits(size_t skyline_index, int width, int height, int* y) const;
  // Update the skyline structure to include a width x height rect located
  // at x,y.
  void AddSkylineLevel(size_t skylineIndex,
                       int x,
                       int y,
                       int width,
                       int height);
};

bool SkylineRectanglePacker::AddRect(int p_width, int p_height, IPoint16* loc) {
  if (static_cast<unsigned>(p_width) > static_cast<unsigned>(width()) ||
      static_cast<unsigned>(p_height) > static_cast<unsigned>(height())) {
    return false;
  }

  // Find position for new rectangle (minimizing y first, then skyline segment
  // width). Exploits strictly-increasing x_ and monotonic y >= seg.y_ to prune
  // dominated candidates early while preserving bit-exact placement.
  const int max_x = width() - p_width;
  const int max_y = height() - p_height;
  int bestWidth = width() + 1;
  int bestX = 0;
  int bestY = height() + 1;
  int bestIndex = -1;
  const SkylineSegment* segs = skyline_.data();
  const size_t seg_count = skyline_.size();
  for (size_t i = 0; i < seg_count; ++i) {
    const int seg_x = segs[i].x_;
    if (seg_x > max_x) {
      break;
    }
    const int seg_y = segs[i].y_;
    const int seg_w = segs[i].width_;
    if (seg_y > max_y || seg_y > bestY ||
        (seg_y == bestY && seg_w >= bestWidth)) {
      continue;
    }
    int y = seg_y;
    int width_left = p_width - seg_w;
    size_t j = i + 1;
    bool fits = true;
    while (width_left > 0) {
      FML_CHECK(j < seg_count);
      if (segs[j].y_ > y) {
        y = segs[j].y_;
        if (y > max_y || y > bestY || (y == bestY && seg_w >= bestWidth)) {
          fits = false;
          break;
        }
      }
      width_left -= segs[j].width_;
      ++j;
    }
    if (fits) {
      bestIndex = static_cast<int>(i);
      bestWidth = seg_w;
      bestX = seg_x;
      bestY = y;
    }
  }

  // add rectangle to skyline
  if (-1 != bestIndex) {
    AddSkylineLevel(bestIndex, bestX, bestY, p_width, p_height);
    loc->x_ = bestX;
    loc->y_ = bestY;

    area_so_far_ += p_width * p_height;
    return true;
  }

  loc->x_ = 0;
  loc->y_ = 0;
  return false;
}

bool SkylineRectanglePacker::RectangleFits(size_t skyline_index,
                                           int p_width,
                                           int p_height,
                                           int* ypos) const {
  int x = skyline_[skyline_index].x_;
  if (x + p_width > width()) {
    return false;
  }

  int widthLeft = p_width;
  size_t i = skyline_index;
  int y = skyline_[skyline_index].y_;
  while (widthLeft > 0) {
    y = std::max(y, skyline_[i].y_);
    if (y + p_height > height()) {
      return false;
    }
    widthLeft -= skyline_[i].width_;
    i++;
    FML_CHECK(i < skyline_.size() || widthLeft <= 0);
  }

  *ypos = y;
  return true;
}

void SkylineRectanglePacker::AddSkylineLevel(size_t skyline_index,
                                             int x,
                                             int y,
                                             int p_width,
                                             int p_height) {
  const int new_y = y + p_height;
  const int right = x + p_width;
  FML_DCHECK(right <= width());
  FML_DCHECK(new_y <= height());

  if (p_width == 0) {
    skyline_.insert(skyline_.begin() + skyline_index,
                    SkylineSegment{x, new_y, 0});
    if (skyline_index + 1 < skyline_.size() &&
        skyline_[skyline_index].y_ == skyline_[skyline_index + 1].y_) {
      skyline_[skyline_index].width_ += skyline_[skyline_index + 1].width_;
      skyline_.erase(skyline_.begin() + skyline_index + 1);
    }
    if (skyline_index > 0 &&
        skyline_[skyline_index - 1].y_ == skyline_[skyline_index].y_) {
      skyline_[skyline_index - 1].width_ += skyline_[skyline_index].width_;
      skyline_.erase(skyline_.begin() + skyline_index);
    }
    return;
  }

  // Find the range [skyline_index, end_idx) of segments completely subsumed by
  // [x, right).
  size_t end_idx = skyline_index;
  while (end_idx < skyline_.size() && skyline_[end_idx].x_ < right &&
         skyline_[end_idx].x_ + skyline_[end_idx].width_ <= right) {
    ++end_idx;
  }

  if (end_idx == skyline_index) {
    // New rectangle is strictly narrower than skyline_[skyline_index]: shrink
    // the right remainder in place, and fast-path same-height extension of the
    // left neighbor with zero vector shift.
    skyline_[skyline_index].x_ = right;
    skyline_[skyline_index].width_ -= p_width;
    if (skyline_index > 0 && skyline_[skyline_index - 1].y_ == new_y) {
      skyline_[skyline_index - 1].width_ += p_width;
      if (skyline_[skyline_index - 1].y_ == skyline_[skyline_index].y_) {
        skyline_[skyline_index - 1].width_ += skyline_[skyline_index].width_;
        skyline_.erase(skyline_.begin() + skyline_index);
      }
      return;
    }
    skyline_.insert(skyline_.begin() + skyline_index,
                    SkylineSegment{x, new_y, p_width});
    if (skyline_index + 1 < skyline_.size() &&
        skyline_[skyline_index].y_ == skyline_[skyline_index + 1].y_) {
      skyline_[skyline_index].width_ += skyline_[skyline_index + 1].width_;
      skyline_.erase(skyline_.begin() + skyline_index + 1);
    }
    return;
  }

  // Partially shrink the first segment after the subsumed range, if overlapped.
  if (end_idx < skyline_.size() && skyline_[end_idx].x_ < right) {
    const int shrink = right - skyline_[end_idx].x_;
    skyline_[end_idx].x_ = right;
    skyline_[end_idx].width_ -= shrink;
  }

  // Overwrite skyline_[skyline_index] in place and batch-erase any remaining
  // subsumed segments in a single shift.
  skyline_[skyline_index] = SkylineSegment{x, new_y, p_width};
  if (end_idx > skyline_index + 1) {
    skyline_.erase(skyline_.begin() + skyline_index + 1,
                   skyline_.begin() + end_idx);
  }

  // Local 2-edge merge: only boundaries adjacent to skyline_index can now share
  // an equal y_. Merge right first, then left.
  if (skyline_index + 1 < skyline_.size() &&
      skyline_[skyline_index].y_ == skyline_[skyline_index + 1].y_) {
    skyline_[skyline_index].width_ += skyline_[skyline_index + 1].width_;
    skyline_.erase(skyline_.begin() + skyline_index + 1);
  }
  if (skyline_index > 0 &&
      skyline_[skyline_index - 1].y_ == skyline_[skyline_index].y_) {
    skyline_[skyline_index - 1].width_ += skyline_[skyline_index].width_;
    skyline_.erase(skyline_.begin() + skyline_index);
  }
}

std::shared_ptr<RectanglePacker> RectanglePacker::Factory(int width,
                                                          int height) {
  return std::make_shared<SkylineRectanglePacker>(width, height);
}

}  // namespace impeller

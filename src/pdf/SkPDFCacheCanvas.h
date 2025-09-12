// Copyright 2025 Google LLC
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef SkPDFCacheCanvas_DEFINED
#define SkPDFCacheCanvas_DEFINED

#include <vector>

#include "include/core/SkDrawable.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkRect.h"
#include "include/core/SkSize.h"
#include "src/core/SkRecord.h"

// A group is a drawable representing a contiguous subsequence of the original recording
// plus a flag indicating whether any shader was used within that subsequence.
struct SkPDFCacheCanvas_Group {
    sk_sp<SkDrawable> fDrawable;  // never nullptr
    bool fUsesShader = false;     // true if any op in this group used a shader
    SkMatrix fInitialMatrix;      // CTM before first op in this group
};

// SkPDFCacheCanvas is a utility to split a drawable into multiple drawables,
// each replaying a contiguous subset of the original commands. The resulting
// sequence of drawables draws identically to the original when replayed in order.
// Additionally, no two adjacent groups will both have fUsesShader == false.
class SkPDFCacheCanvas {
public:
    // Record the provided drawable and split it into groups.
    // size supplies the bounds used for recording (canvas dimensions).
    static std::vector<SkPDFCacheCanvas_Group> Split(const sk_sp<SkDrawable>& drawable, const SkISize& size);

private:
    static bool paintUsesShader(const SkPaint* paint); // helper
    static bool opUsesShader(const SkRecord& record, int index); // per-op analysis
    static std::vector<SkPDFCacheCanvas_Group> analyzeAndSplitRecord(const sk_sp<SkRecord>& record,
                                                                    const SkRect& bounds);
};

#endif  // SkPDFCacheCanvas_DEFINED

// Copyright 2026 Google LLC
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef SkPDFEmbeddedObject_DEFINED
#define SkPDFEmbeddedObject_DEFINED

#include "include/core/SkData.h"
#include "include/core/SkRefCnt.h"
#include "src/pdf/SkPDFTypes.h"

#include <cstddef>
#include <cstdint>
#include <vector>

class SkPDFDocument;

/** A caller-supplied, already-serialized PDF body fragment.
 *
 *  Skia does not parse PDF.  This class scans the fragment only far enough to (a) find the
 *  boundaries of each indirect object, so that stream data is never mistaken for syntax, and
 *  (b) record the byte position of every object number, so that the fragment's internal
 *  references can be renumbered into the output document's object table.  Nothing in the
 *  content stream or the resource dictionary is interpreted; the only dictionary key read is
 *  /Length, which is the only way to know where a stream's opaque bytes end.
 *
 *  The accepted byte contract is documented on SkPDF::MakeEmbeddedObjectDrawable().
 */
class SkPDFEmbeddedFragment : public SkRefCnt {
public:
    /** Scans and validates `data`.  Returns nullptr if it does not satisfy the byte contract. */
    static sk_sp<SkPDFEmbeddedFragment> Make(sk_sp<SkData> data);

    /** The number of indirect objects in the fragment. */
    int objectCount() const { return static_cast<int>(fObjects.size()); }

    /** The fragment's bytes, as handed in. */
    const SkData* data() const { return fData.get(); }

    /** Writes every object of the fragment into `doc`, renumbering internal references.
     *  Returns the reference to object 1 (the Form XObject), or an invalid reference on
     *  failure.  Must only be called once per document; SkPDFDocument::embedFragment()
     *  memoizes it.
     */
    SkPDFIndirectReference emit(SkPDFDocument* doc) const;

    // The byte range of one indirect object's body: what sits between "n 0 obj" and "endobj".
    struct Object {
        size_t fBodyBegin;
        size_t fBodyEnd;
        size_t fFirstPatch;  // index into the patch list
        size_t fPatchCount;
    };

    // The byte range of one object number inside an "n 0 R" reference, and the number it holds.
    struct Patch {
        size_t fOffset;
        size_t fLength;
        int fObjectNumber;  // 1-based, within the fragment
    };

private:
    SkPDFEmbeddedFragment(sk_sp<SkData> data,
                          std::vector<Object> objects,
                          std::vector<Patch> patches)
            : fData(std::move(data))
            , fObjects(std::move(objects))
            , fPatches(std::move(patches)) {}

    const sk_sp<SkData> fData;
    const std::vector<Object> fObjects;
    const std::vector<Patch> fPatches;
};

#endif  // SkPDFEmbeddedObject_DEFINED

/*
 * Copyright 2016 Google Inc.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
#ifndef SkPDFDocumentPriv_DEFINED
#define SkPDFDocumentPriv_DEFINED

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkDocument.h"
#include "include/core/SkPoint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkScalar.h"
#include "include/core/SkShader.h"  // complete type needed: fFallbackShaderKeepAlive holds sk_sp<SkShader>
#include "include/core/SkSpan.h"  // IWYU pragma: keep
#include "include/core/SkStream.h"
#include "include/core/SkString.h"
#include "include/core/SkTypes.h"
#include "include/docs/SkPDFDocument.h"
#include "include/private/base/SkMutex.h"
#include "include/private/base/SkSemaphore.h"
#include "src/base/SkUTF.h"
#include "src/core/SkTHash.h"
#include "src/pdf/SkPDFBitmap.h"
#include "src/pdf/SkPDFFont.h"
#include "src/pdf/SkPDFGraphicState.h"
#include "src/pdf/SkPDFShader.h"
#include "src/pdf/SkPDFTag.h"
#include "src/pdf/SkPDFTypes.h"
#include "src/pdf/SkUUID.h"
#include "src/core/SkChecksum.h"  // added for matrix hashing

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <vector>
#include <memory>

//enable to use caching for shaders using xformobjects (for each different ctm). disabled because
//of performance impact and not being supported by all viewers (for example macOS Preview app
//doesn't seem to support it)
//also doesn't really save any file size, because of new fall-back shader caching.
//#define SK_PDF_CACHING_USE_SHADER_XFORM_CACHE

class SkDescriptor;
class SkExecutor;
class SkPDFDevice;
struct SkAdvancedTypefaceMetrics;
struct SkBitmapKey;
class SkMatrix;
class SkDrawable; // forward declare for cache
class SkPDFEmbeddedFragment; // forward declare for embedded object support

namespace SkPDFGradientShader {
struct Key;
struct KeyHash;
}  // namespace SkPDFGradientShader

const char* SkPDFGetElemIdKey();

// Logically part of SkPDFDocument, but separate to keep similar functionality together.
class SkPDFOffsetMap {
public:
    void markStartOfDocument(const SkWStream*);
    void markStartOfObject(int referenceNumber, const SkWStream*);
    int objectCount() const;
    int emitCrossReferenceTable(SkWStream* s) const;
private:
    std::vector<int> fOffsets;
    size_t fBaseOffset = SIZE_MAX;
};


struct SkPDFNamedDestination {
    sk_sp<SkData> fName;
    SkPoint fPoint;
    SkPDFIndirectReference fPage;
};


struct SkPDFLink {
    enum class Type {
        kNone,
        kUrl,
        kNamedDestination,
    };

    SkPDFLink(Type type, SkData* data, const SkRect& rect, int elemId)
        : fType(type)
        , fData(sk_ref_sp(data))
        , fRect(rect)
        , fElemId(elemId) {}
    const Type fType;
    // The url or named destination, depending on |fType|.
    const sk_sp<SkData> fData;
    const SkRect fRect;
    const int fElemId;
};


/** Concrete implementation of SkDocument that creates PDF files. This
    class does not produced linearized or optimized PDFs; instead it
    it attempts to use a minimum amount of RAM. */
class SkPDFDocument : public SkDocument {
public:
    SkPDFDocument(SkWStream*, SkPDF::Metadata);
    ~SkPDFDocument() override;
    SkCanvas* onBeginPage(SkScalar, SkScalar) override;
    void onEndPage() override;
    void onClose(SkWStream*) override;
    void onAbort() override;

    /**
       Serialize the object, as well as any other objects it
       indirectly refers to.  If any any other objects have been added
       to the SkPDFObjNumMap without serializing them, they will be
       serialized as well.

       It might go without saying that objects should not be changed
       after calling serialize, since those changes will be too late.
     */
    SkPDFIndirectReference emit(const SkPDFObject&, SkPDFIndirectReference);
    SkPDFIndirectReference emit(const SkPDFObject& o) { return this->emit(o, this->reserveRef()); }

    template <typename T>
    void emitStream(const SkPDFDict& dict, T writeStream, SkPDFIndirectReference ref) {
        SkAutoMutexExclusive lock(fMutex);
        SkWStream* stream = this->beginObject(ref);
        dict.emitObject(stream);
        stream->writeText(" stream\n");
        writeStream(stream);
        stream->writeText("\nendstream");
        this->endObject();
    }

    const SkPDF::Metadata& metadata() const { return fMetadata; }

    SkPDFIndirectReference getPage(size_t pageIndex) const;
    bool hasCurrentPage() const { return bool(fPageDevice); }
    SkPDFIndirectReference currentPage() const {
        return SkASSERT(this->hasCurrentPage() && !fPageRefs.empty()), fPageRefs.back();
    }

    // Create a new marked-content identifier (MCID) to be used with a marked-content sequence
    // parented by the structure element (StructElem) with the given element identifier (elemId).
    // Returns a false Mark if if elemId does not refer to a StructElem.
    SkPDFStructTree::Mark createMarkForElemId(int elemId);

    // Create a key to use with /StructParent in a content item (usually an annotation) which refers
    // to the structure element (StructElem) with the given element identifier (elemId).
    // Returns -1 if elemId does not refer to a StructElem.
    int createStructParentKeyForElemId(int elemId, SkPDFIndirectReference contentItemRef);

    void addStructElemTitle(int elemId, SkSpan<const char>);

    std::unique_ptr<SkPDFArray> getAnnotations();

    SkPDFIndirectReference reserveRef() { return SkPDFIndirectReference{fNextObjectNumber++}; }

    // Returns a tag to prepend to a PostScript name of a subset font. Includes the '+'.
    SkString nextFontSubsetTag();

    SkExecutor* executor() const { return fExecutor; }
    void incrementJobCount();
    void signalJobComplete();
    size_t currentPageIndex() { return fPages.size(); }
    size_t pageCount() { return fPageRefs.size(); }

    const SkMatrix& currentPageTransform() const;

    // Provide PDF-specific implementation of drawable caching.
    sk_sp<SkDrawable> cacheDrawable(sk_sp<SkDrawable> drawable) override;

    // Draw a cached form XObject reference onto the canvas if possible.
    bool drawCachedForm(SkPDFIndirectReference form, SkCanvas* canvas);

    // Splice a caller-supplied, already-serialized PDF fragment into this document and return
    // the reference to its Form XObject (object 1 of the fragment).  Writes the fragment's
    // objects the first time it is seen; later calls with the same bytes reuse that reference,
    // so the same fragment placed on several pages is embedded once.
    SkPDFIndirectReference embedFragment(const sk_sp<SkPDFEmbeddedFragment>& fragment);

    // Canonicalized objects
    skia_private::THashMap<SkPDFImageShaderKey,
                           SkPDFIndirectReference,
                           SkPDFImageShaderKey::Hash> fImageShaderMap;
    skia_private::THashMap<SkPDFFallbackShaderKey,
                           SkPDFIndirectReference,
                           SkPDFFallbackShaderKey::Hash> fFallbackShaderMap;
    // fFallbackShaderMap keys cached fallback shaders by their SkShader* address
    // (SkPDFFallbackShaderKey::fShaderHash). Addresses are recycled once a shader is freed, so
    // we pin a strong ref to every cached fallback shader for the document's lifetime. That keeps
    // each cached shader alive at a distinct address, making the pointer-identity key collision-free.
    std::vector<sk_sp<SkShader>> fFallbackShaderKeepAlive;
    skia_private::THashMap<SkPDFGradientShader::Key,
                           SkPDFIndirectReference,
                           SkPDFGradientShader::KeyHash> fGradientPatternMap;
    skia_private::THashMap<SkBitmapKey, SkPDFIndirectReference> fPDFBitmapMap;
    skia_private::THashMap<SkPDFIccProfileKey,
                           SkPDFIndirectReference,
                           SkPDFIccProfileKey::Hash> fICCProfileMap;
    skia_private::THashMap<uint32_t, std::unique_ptr<SkAdvancedTypefaceMetrics>> fTypefaceMetrics;
    skia_private::THashMap<uint32_t, std::vector<SkString>> fType1GlyphNames;
    skia_private::THashMap<uint32_t, std::vector<SkUnichar>> fToUnicodeMap;
    skia_private::THashMap<uint32_t, skia_private::THashMap<SkGlyphID, SkString>> fToUnicodeMapEx;
    skia_private::THashMap<uint32_t, SkPDFIndirectReference> fFontDescriptors;
    skia_private::THashMap<uint32_t, SkPDFIndirectReference> fType3FontDescriptors;
    skia_private::THashTable<sk_sp<SkPDFStrike>, const SkDescriptor&, SkPDFStrike::Traits> fStrikes;
    skia_private::THashMap<SkPDFStrokeGraphicState,
                           SkPDFIndirectReference,
                           SkPDFStrokeGraphicState::Hash> fStrokeGSMap;
    skia_private::THashMap<SkPDFFillGraphicState,
                           SkPDFIndirectReference,
                           SkPDFFillGraphicState::Hash> fFillGSMap;
    SkPDFIndirectReference fInvertFunction;
    SkPDFIndirectReference fNoSmaskGraphicState;
    std::vector<std::unique_ptr<SkPDFLink>> fCurrentPageLinks;
    std::vector<SkPDFNamedDestination> fNamedDestinations;

    // Cache for user provided drawables -> Form XObjects
    struct CachedDrawableEntry {
        struct Segment {
            bool fUsesShader;               // true if original segment used shaders
            SkPDFIndirectReference fForm;   // valid iff !fUsesShader (base cached form without shader) or unused for shader segments
            sk_sp<SkDrawable> fDrawable;    // original segment drawable (kept for shader segments or fallback)
            SkRect fBounds;                 // bounds of this segment
            // For shader segments, cache a Form XObject per unique draw matrix so repeated draws
            // with identical transforms reuse PDF content. Key = hash of SkM44 matrix.
            skia_private::THashMap<uint32_t, SkPDFIndirectReference> fMatrixFormMap; // only used when fUsesShader==true
        };
        SkRect                  fBounds;        // Original overall bounds in user space
        SkPoint                 fOffset;        // translation applied before inserting each form (original bounds left/top)
        SkMatrix                fConcatMatrix;  // Matrix to concat before drawing (currently identity)
        sk_sp<SkDrawable>       fOriginal;      // Keep original alive
        std::vector<Segment>    fSegments;      // Ordered segments composing the drawable
    };
    // Entries are heap-allocated (std::unique_ptr) so the CachedDrawableEntry objects keep a stable
    // address even when the map rehashes. THashMap::set()/find() only guarantee the *returned
    // pointer-to-value* until the next set(); by storing unique_ptrs, a rehash moves the pointer,
    // not the entry, so a raw CachedDrawableEntry* obtained from get() stays valid for the
    // document's lifetime. Callers (PDFCachedDrawableSegments) additionally re-look-up by genID.
    skia_private::THashMap<uint32_t, std::unique_ptr<CachedDrawableEntry>> fCachedDrawables; // key: generationID

    // Fragments already spliced into this document, keyed by the address of their bytes. Every
    // embedded fragment is pinned in fEmbeddedFragmentKeepAlive for the document's lifetime, so
    // a freed fragment can never hand its address to a different one and produce a stale hit.
    skia_private::THashMap<const SkData*, SkPDFIndirectReference> fEmbeddedFragments;
    std::vector<sk_sp<SkPDFEmbeddedFragment>> fEmbeddedFragmentKeepAlive;

    CachedDrawableEntry* findCachedDrawable(uint32_t genID) {
        std::unique_ptr<CachedDrawableEntry>* found = fCachedDrawables.find(genID);
        return found ? found->get() : nullptr;
    }
    CachedDrawableEntry* insertCachedDrawable(uint32_t genID, CachedDrawableEntry entry) {
        std::unique_ptr<CachedDrawableEntry>* stored =
                fCachedDrawables.set(genID, std::make_unique<CachedDrawableEntry>(std::move(entry)));
        return stored->get();
    }

private:
    SkPDFOffsetMap fOffsetMap;
    SkCanvas fCanvas;
    std::vector<std::unique_ptr<SkPDFDict>> fPages;
    std::vector<SkPDFIndirectReference> fPageRefs;

    sk_sp<SkPDFDevice> fPageDevice;
    std::atomic<int> fNextObjectNumber = {1};
    std::atomic<int> fJobCount = {0};
    uint32_t fNextFontSubsetTag = {0};
    SkUUID fUUID;
    SkPDFIndirectReference fInfoDict;
    SkPDFIndirectReference fXMP;
    const SkPDF::Metadata fMetadata;
    const SkScalar fRasterScale;
    const SkScalar fInverseRasterScale;
    SkExecutor *const fExecutor;

    // For tagged PDFs.
    SkPDFStructTree fStructTree;

    SkMutex fMutex;
    SkSemaphore fSemaphore;

    void waitForJobs();
    SkWStream* beginObject(SkPDFIndirectReference);
    void endObject();
};

#endif  // SkPDFDocumentPriv_DEFINED

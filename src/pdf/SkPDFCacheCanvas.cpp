#include "SkPDFCacheCanvas.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "src/core/SkRecord.h"
#include "src/core/SkRecorder.h"
#include "src/core/SkRecordDraw.h"
#include "src/core/SkRecordedDrawable.h"
#include "src/core/SkPicturePriv.h"
#include "src/core/SkRecords.h"

#include <utility>

namespace {

// Drawable that replays a subset [fFrom, fTo) of an SkRecord.
class SkRangeRecordedDrawable final : public SkDrawable {
public:
    SkRangeRecordedDrawable(sk_sp<SkRecord> record,
                            std::unique_ptr<SkDrawableList> drawableList,
                            int from, int to, const SkRect& bounds, bool usesShader)
        : fRecord(std::move(record))
        , fDrawableList(std::move(drawableList))
        , fFrom(from)
        , fTo(to)
        , fBounds(bounds)
        , fUsesShader(usesShader) {}

    bool usesShader() const { return fUsesShader; }

protected:
    SkRect onGetBounds() override { return fBounds; }
    size_t onApproximateBytesUsed() override { return sizeof(*this); }
    void onDraw(SkCanvas* canvas) override {
        SkRecords::Draw draw(canvas, /*drawablePicts*/nullptr, fDrawableList ? fDrawableList->begin() : nullptr,
                             fDrawableList ? fDrawableList->count() : 0);
        for (int i = fFrom; i < fTo; ++i) {
            fRecord->visit(i, draw);
        }
    }
    sk_sp<SkPicture> onMakePictureSnapshot() override {
        // Simulate by recording a new picture of the subset.
        SkPictureRecorder rec;
        SkCanvas* c = rec.beginRecording(fBounds);
        this->draw(c);
        return rec.finishRecordingAsPicture();
    }
private:
    sk_sp<SkRecord>                 fRecord;
    std::unique_ptr<SkDrawableList> fDrawableList; // May be null.
    int fFrom; // inclusive
    int fTo;   // exclusive
    SkRect fBounds;
    bool fUsesShader;
};

} // namespace

bool SkPDFCacheCanvas::paintUsesShader(const SkPaint* paint) {
    return paint && paint->getShader();
}

bool SkPDFCacheCanvas::opUsesShader(const SkRecord& record, int index) {
    struct Visitor {
        bool usesShader = false;
        void operator()(const SkRecords::NoOp&) {}
        void operator()(const SkRecords::Restore&) {}
        void operator()(const SkRecords::Save&) {}
        void operator()(const SkRecords::SaveLayer& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
        void operator()(const SkRecords::SaveBehind&) {}
        void operator()(const SkRecords::SetMatrix&) {}
        void operator()(const SkRecords::SetM44&) {}
        void operator()(const SkRecords::Translate&) {}
        void operator()(const SkRecords::Scale&) {}
        void operator()(const SkRecords::Concat&) {}
        void operator()(const SkRecords::Concat44&) {}
        void operator()(const SkRecords::ClipPath&) {}
        void operator()(const SkRecords::ClipRRect&) {}
        void operator()(const SkRecords::ClipRect&) {}
        void operator()(const SkRecords::ClipRegion&) {}
        void operator()(const SkRecords::ClipShader& op) { if (op.shader) usesShader = true; }
        void operator()(const SkRecords::ResetClip&) {}
        void operator()(const SkRecords::DrawArc& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawDrawable&) { usesShader = true; /* conservative */ }
        void operator()(const SkRecords::DrawImage& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawImageLattice& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawImageRect& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawDRRect& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawOval& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawBehind& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawPaint& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawPath& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawPatch& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawPicture& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; /* conservative: nested */ }
        void operator()(const SkRecords::DrawPoints& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawRRect& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawRect& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawRegion& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawTextBlob& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawSlug& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawAtlas& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawVertices& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawMesh& op) { if (SkPDFCacheCanvas::paintUsesShader(&op.paint)) usesShader = true; }
        void operator()(const SkRecords::DrawShadowRec&) {}
        void operator()(const SkRecords::DrawAnnotation&) {}
        void operator()(const SkRecords::DrawEdgeAAQuad&) {}
        void operator()(const SkRecords::DrawEdgeAAImageSet& op) { if (op.paint && SkPDFCacheCanvas::paintUsesShader(op.paint)) usesShader = true; }
    } v;
    record.visit(index, v);
    return v.usesShader;
}

std::vector<SkPDFCacheCanvas_Group> SkPDFCacheCanvas::analyzeAndSplitRecord(sk_sp<SkRecord> record,
                                                                            const SkRect& bounds) {
    std::vector<SkPDFCacheCanvas_Group> result;
    if (!record || record->count() == 0) {
        return result;
    }

    const int n = record->count();
    int groupStart = 0;
    bool groupShader = SkPDFCacheCanvas::opUsesShader(*record, 0);

    auto flushGroup = [&](int endExclusive) {
        if (endExclusive <= groupStart) return;
        auto subset = sk_sp<SkRangeRecordedDrawable>(new SkRangeRecordedDrawable(record, nullptr,
                                                                                 groupStart, endExclusive,
                                                                                 bounds, groupShader));
        SkPDFCacheCanvas_Group g;
        g.fDrawable = subset;
        g.fUsesShader = groupShader;
        result.push_back(std::move(g));
    };

    for (int i = 1; i < n; ++i) {
        bool uses = SkPDFCacheCanvas::opUsesShader(*record, i);
        if (uses != groupShader) { // true->false or false->true
            flushGroup(i);
            groupStart = i;
            groupShader = uses;
        } else if (!uses) {
            // continue accumulating non-shader ops in same group
        }
    }
    flushGroup(n);

    // Invariant check (debug): ensure no two adjacent groups both have fUsesShader=false.
#ifdef SK_DEBUG
    for (size_t i = 1; i < result.size(); ++i) {
        SkASSERT(!(result[i-1].fUsesShader == false && result[i].fUsesShader == false));
    }
#endif

    return result;
}

std::vector<SkPDFCacheCanvas_Group> SkPDFCacheCanvas::Split(sk_sp<SkDrawable> drawable, const SkISize& size) {
    std::vector<SkPDFCacheCanvas_Group> empty;
    if (!drawable) return empty;

    SkRect bounds = SkRect::MakeWH(SkIntToScalar(size.width()), SkIntToScalar(size.height()));
    auto record = sk_make_sp<SkRecord>();
    {
        SkRecorder recorder(record.get(), bounds);
        drawable->draw(&recorder);
    }
    return analyzeAndSplitRecord(std::move(record), bounds);
}

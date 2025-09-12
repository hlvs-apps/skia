#include "SkPDFCacheCanvas.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkM44.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "src/core/SkPicturePriv.h"
#include "src/core/SkRecord.h"
#include "src/core/SkRecordDraw.h"
#include "src/core/SkRecordedDrawable.h"
#include "src/core/SkRecorder.h"
#include "src/core/SkRecords.h"

#include <utility>

namespace {

// CTM visitor used to update matrix state per op.
struct CTMVisitor {
    SkMatrix* ctm;
    void operator()(const SkRecords::Restore& op) const { *ctm = op.matrix; }
    void operator()(const SkRecords::SetMatrix& op) const { *ctm = op.matrix; }
    void operator()(const SkRecords::SetM44& op) const { *ctm = op.matrix.asM33(); }
    void operator()(const SkRecords::Concat44& op) const { ctm->preConcat(op.matrix.asM33()); }
    void operator()(const SkRecords::Concat& op) const { ctm->preConcat(op.matrix); }
    void operator()(const SkRecords::Scale& op) const { ctm->preScale(op.sx, op.sy); }
    void operator()(const SkRecords::Translate& op) const { ctm->preTranslate(op.dx, op.dy); }
    void operator()(const SkRecords::Save&) const {}
    void operator()(const SkRecords::SaveLayer&) const {}
    void operator()(const SkRecords::SaveBehind&) const {}
    // Catch-all for ops that do not modify the CTM.
    template <typename T> void operator()(const T&) {}
};

// Drawable that replays a subset [fFrom, fTo) of an SkRecord.
class SkRangeRecordedDrawable final : public SkDrawable {
public:
    SkRangeRecordedDrawable(sk_sp<SkRecord> record,
                            std::unique_ptr<SkDrawableList> drawableList,
                            const int from,
                            const int to,
                            const SkRect& bounds,
                            const bool usesShader,
                            const SkMatrix& initialMatrix)
            : fRecord(std::move(record))
            , fDrawableList(std::move(drawableList))
            , fFrom(from)
            , fTo(to)
            , fBounds(bounds)
            , fUsesShader(usesShader)
            , fInitialMatrix(initialMatrix) {}

    bool usesShader() const { return fUsesShader; }

protected:
    SkRect onGetBounds() override { return fBounds; }
    size_t onApproximateBytesUsed() override { return sizeof(*this); }
    void onDraw(SkCanvas* canvas) override {
        // Apply initial CTM prior to replaying subset.
        SkAutoCanvasRestore acr(canvas, true);
        canvas->concat(fInitialMatrix);
        SkRecords::Draw draw(canvas,
                             /*drawablePicts*/ nullptr,
                             fDrawableList ? fDrawableList->begin() : nullptr,
                             fDrawableList ? fDrawableList->count() : 0,
                             /*initialCTM*/ nullptr);  // we've already concatenated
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
    sk_sp<SkRecord> fRecord;
    std::unique_ptr<SkDrawableList> fDrawableList;  // May be null.
    int fFrom;                                      // inclusive
    int fTo;                                        // exclusive
    SkRect fBounds;
    bool fUsesShader;
    SkMatrix fInitialMatrix;  // CTM prior to first op in subset
};

}  // namespace

bool SkPDFCacheCanvas::paintUsesShader(const SkPaint* paint) { return paint && paint->getShader(); }

bool SkPDFCacheCanvas::opUsesShader(const SkRecord& record, const int index) {
    struct Visitor {
        bool usesShader = false;
        void operator()(const SkRecords::NoOp&) const {}
        void operator()(const SkRecords::Restore&) const {}
        void operator()(const SkRecords::Save&) const {}
        void operator()(const SkRecords::SaveLayer& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::SaveBehind&) const {}
        void operator()(const SkRecords::SetMatrix&) const {}
        void operator()(const SkRecords::SetM44&) const {}
        void operator()(const SkRecords::Translate&) const {}
        void operator()(const SkRecords::Scale&) const {}
        void operator()(const SkRecords::Concat&) const {}
        void operator()(const SkRecords::Concat44&) const {}
        void operator()(const SkRecords::ClipPath&) const {}
        void operator()(const SkRecords::ClipRRect&) const {}
        void operator()(const SkRecords::ClipRect&) const {}
        void operator()(const SkRecords::ClipRegion&) const {}
        void operator()(const SkRecords::ClipShader& op) {
            if (op.shader) usesShader = true;
        }
        void operator()(const SkRecords::ResetClip&) const {}
        void operator()(const SkRecords::DrawArc& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawDrawable&) { usesShader = true; /* conservative */ }
        void operator()(const SkRecords::DrawImage& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawImageLattice& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawImageRect& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawDRRect& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawOval& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawBehind& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawPaint& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawPath& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawPatch& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawPicture& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true; /* conservative: nested */
        }
        void operator()(const SkRecords::DrawPoints& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawRRect& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawRect& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawRegion& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawTextBlob& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawSlug& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawAtlas& op) {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawVertices& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawMesh& op) {
            if (paintUsesShader(&op.paint)) usesShader = true;
        }
        void operator()(const SkRecords::DrawShadowRec&) const {}
        void operator()(const SkRecords::DrawAnnotation&) const {}
        void operator()(const SkRecords::DrawEdgeAAQuad&) const {}
        auto operator()(const SkRecords::DrawEdgeAAImageSet& op) -> void {
            if (op.paint && paintUsesShader(op.paint)) usesShader = true;
        }
    } v;
    record.visit(index, v);
    return v.usesShader;
}

std::vector<SkPDFCacheCanvas_Group> SkPDFCacheCanvas::analyzeAndSplitRecord(
        const sk_sp<SkRecord>& record, const SkRect& bounds) {
    std::vector<SkPDFCacheCanvas_Group> result;
    if (!record || record->count() == 0) {
        return result;
    }

    const int n = record->count();
    int groupStart = 0;
    bool groupShader = opUsesShader(*record, 0);
    SkMatrix groupInitialMatrix = SkMatrix::I();

    // Track current CTM like SkRecordDraw.
    SkMatrix currentCTM = SkMatrix::I();

    auto flushGroup = [&](const int endExclusive) {
        if (endExclusive <= groupStart) return;
        const auto subset = sk_sp(new SkRangeRecordedDrawable(record,
                                                              nullptr,
                                                              groupStart,
                                                              endExclusive,
                                                              bounds,
                                                              groupShader,
                                                              groupInitialMatrix));
        SkPDFCacheCanvas_Group g;
        g.fDrawable = subset;
        g.fUsesShader = groupShader;
        g.fInitialMatrix = groupInitialMatrix;
        result.push_back(std::move(g));
    };

    for (int i = 0; i < n; ++i) {
        if (i == 0) {
            // first op: groupInitialMatrix already identity.
        } else {
            if (const bool uses = opUsesShader(*record, i); uses != groupShader) {
                flushGroup(i);
                groupStart = i;
                groupShader = uses;
                groupInitialMatrix = currentCTM;  // CTM before executing i-th op
            }
        }
        // Update CTM after potential group boundary decision.
        record->visit(i, CTMVisitor{&currentCTM});
    }
    flushGroup(n);

#ifdef SK_DEBUG
    for (size_t i = 1; i < result.size(); ++i) {
        SkASSERT(!(result[i - 1].fUsesShader == false && result[i].fUsesShader == false));
    }
#endif

    return result;
}

std::vector<SkPDFCacheCanvas_Group> SkPDFCacheCanvas::Split(const sk_sp<SkDrawable>& drawable,
                                                            const SkISize& size) {
    std::vector<SkPDFCacheCanvas_Group> empty;
    if (!drawable) return empty;

    const SkRect bounds = SkRect::MakeWH(SkIntToScalar(size.width()), SkIntToScalar(size.height()));
    auto record = sk_make_sp<SkRecord>();
    {
        SkRecorder recorder(record.get(), bounds);
        drawable->draw(&recorder);
    }
    return analyzeAndSplitRecord(std::move(record), bounds);
}

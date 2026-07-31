// Copyright 2026 Google LLC
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Places a caller-supplied Form XObject fragment onto SkPDF pages in a number of ways.  The
// harness (pdf_embed_test.py) builds the fragment with mupdf, runs this program, renders both
// this program's output and an independently-placed reference with mupdf, and requires the
// rasters to be identical.
//
// Usage: pdf_embed_test <fragment.bin> <page-width> <page-height> <output-dir>

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkDocument.h"
#include "include/core/SkDrawable.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkStream.h"
#include "include/docs/SkPDFDocument.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::string gOutDir;
SkScalar gW = 0;
SkScalar gH = 0;
sk_sp<SkData> gFragment;

int gFailures = 0;

void fail(const char* what) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++gFailures;
}

sk_sp<SkDrawable> makeDrawable() {
    auto drawable = SkPDF::MakeEmbeddedObjectDrawable(gFragment, SkRect::MakeWH(gW, gH));
    if (!drawable) {
        fail("MakeEmbeddedObjectDrawable returned null for the harness fragment");
        std::exit(1);
    }
    return drawable;
}

// Writes a single-page document and runs `body` on its canvas.
template <typename Fn> void writePage(const char* name, SkScalar w, SkScalar h, Fn body) {
    const std::string path = gOutDir + "/" + name + ".pdf";
    SkFILEWStream stream(path.c_str());
    if (!stream.isValid()) {
        fail("could not open output file");
        return;
    }
    auto doc = SkPDF::MakeDocument(&stream);
    SkCanvas* canvas = doc->beginPage(w, h);
    body(canvas);
    doc->endPage();
    doc->close();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s <fragment.bin> <width> <height> <outdir>\n", argv[0]);
        return 2;
    }
    gFragment = SkData::MakeFromFileName(argv[1]);
    if (!gFragment || gFragment->isEmpty()) {
        fail("could not read the fragment");
        return 1;
    }
    gW = static_cast<SkScalar>(std::atof(argv[2]));
    gH = static_cast<SkScalar>(std::atof(argv[3]));
    gOutDir = argv[4];

    auto drawable = makeDrawable();

    // 1. Straight through: the page should come out byte-for-byte equivalent in raster terms
    //    to the source page it was lifted from.
    writePage("identity", gW, gH, [&](SkCanvas* canvas) {
        canvas->drawDrawable(drawable.get());
    });

    // 2. Translation, through the drawDrawable matrix.
    writePage("translate", 2 * gW, gH, [&](SkCanvas* canvas) {
        SkMatrix m = SkMatrix::Translate(gW, 0);
        canvas->drawDrawable(drawable.get(), &m);
    });

    // 3. Quarter turn, through the canvas matrix.
    writePage("rot90", gH, gW, [&](SkCanvas* canvas) {
        canvas->translate(gH, 0);
        canvas->rotate(90);
        canvas->drawDrawable(drawable.get());
    });

    // 4. Scale.
    writePage("scale2", 2 * gW, 2 * gH, [&](SkCanvas* canvas) {
        canvas->scale(2, 2);
        canvas->drawDrawable(drawable.get());
    });

    // 5. Per-element opacity, which the consumer expresses as a layer.
    writePage("alpha50", gW, gH, [&](SkCanvas* canvas) {
        canvas->saveLayerAlphaf(nullptr, 0.5f);
        canvas->drawDrawable(drawable.get());
        canvas->restore();
    });

    // 6. Rotation about the page centre, expressed two different ways.  Both must land in the
    //    same place: one goes through the canvas matrix, the other through drawDrawable's.
    auto rotated30 = [&](SkCanvas* canvas, bool viaCanvas) {
        SkMatrix m = SkMatrix::Translate(gW / 2, gH / 2);
        m.preRotate(30);
        m.preTranslate(-gW / 2, -gH / 2);
        if (viaCanvas) {
            canvas->concat(m);
            canvas->drawDrawable(drawable.get());
        } else {
            canvas->drawDrawable(drawable.get(), &m);
        }
    };
    writePage("rot30_canvas", gW, gH, [&](SkCanvas* c) { rotated30(c, true); });
    writePage("rot30_matrix", gW, gH, [&](SkCanvas* c) { rotated30(c, false); });

    // 7. Clipped placement.
    writePage("clipped", gW, gH, [&](SkCanvas* canvas) {
        canvas->clipRect(SkRect::MakeWH(gW / 2, gH));
        canvas->drawDrawable(drawable.get());
    });

    // 8. Several pages, several drawables over the same bytes: embedded once, referenced many.
    {
        const std::string path = gOutDir + "/multipage.pdf";
        SkFILEWStream stream(path.c_str());
        auto doc = SkPDF::MakeDocument(&stream);
        auto second = SkPDF::MakeEmbeddedObjectDrawable(gFragment, SkRect::MakeWH(gW, gH));
        auto cached = doc->cacheDrawable(drawable);
        for (int page = 0; page < 3; ++page) {
            SkCanvas* canvas = doc->beginPage(gW, gH);
            canvas->drawDrawable(drawable.get());
            canvas->drawDrawable(second.get());
            if (cached) {
                canvas->drawDrawable(cached.get());
            }
            doc->endPage();
        }
        doc->close();
    }

    // 9. Malformed input is reported, not silently dropped.
    {
        static const char kTruncated[] = "1 0 obj\n<< /Length 10 >>\nstream\nabc\n";
        if (SkPDF::MakeEmbeddedObjectDrawable(
                    SkData::MakeWithCopy(kTruncated, sizeof(kTruncated) - 1),
                    SkRect::MakeWH(10, 10))) {
            fail("a truncated fragment was accepted");
        }
        if (SkPDF::MakeEmbeddedObjectDrawable(nullptr, SkRect::MakeWH(10, 10))) {
            fail("a null fragment was accepted");
        }
    }

    return gFailures == 0 ? 0 : 1;
}

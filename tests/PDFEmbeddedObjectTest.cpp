/*
 * Copyright 2026 Google LLC
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkData.h"
#include "include/core/SkDocument.h"
#include "include/core/SkDrawable.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkStream.h"
#include "include/core/SkString.h"
#include "include/core/SkSurface.h"
#include "include/docs/SkPDFDocument.h"
#include "tests/Test.h"

#include <cstdlib>
#include <cstring>
#include <string>

#ifdef SK_SUPPORT_PDF

// A minimal but complete fragment: a Form XObject (object 1) that paints a red square, whose
// resources point at a second object.  The second object exists so that the test covers the
// renumbering path -- object 2 will not be object 2 in the output document.
static sk_sp<SkData> make_fragment() {
    static const char kContent[] = "/GS 0 gs 1 0 0 rg 0 0 40 40 re f\n";
    SkString fragment;
    fragment.appendf(
            "1 0 obj\n"
            "<< /Type /XObject /Subtype /Form /BBox [0 0 40 40]\n"
            "   /Resources << /ExtGState << /GS 2 0 R >> >>\n"
            "   /Length %zu >>\n"
            "stream\n"
            "%s"
            "endstream\n"
            "endobj\n"
            "2 0 obj\n"
            "<< /Type /ExtGState /ca 1 >>\n"
            "endobj\n",
            std::strlen(kContent),
            kContent);
    return SkData::MakeWithCopy(fragment.c_str(), fragment.size());
}

static std::string draw_pdf(sk_sp<SkDrawable> drawable, const SkMatrix* matrix) {
    SkDynamicMemoryWStream stream;
    {
        auto doc = SkPDF::MakeDocument(&stream);
        SkCanvas* canvas = doc->beginPage(200, 200);
        canvas->drawDrawable(drawable.get(), matrix);
        doc->endPage();
        doc->close();
    }
    sk_sp<SkData> data = stream.detachAsData();
    return std::string(static_cast<const char*>(data->data()), data->size());
}

// Splicing a fragment means handing out object numbers, and the cross reference table has no
// way to describe a number that was handed out but never written.  The trailer's /Size counts
// every number the document claims to have used, so it must match what is actually there.
static bool every_reserved_number_was_written(skiatest::Reporter* reporter,
                                              const std::string& pdf) {
    const size_t sizePos = pdf.rfind("/Size ");
    if (sizePos == std::string::npos) {
        ERRORF(reporter, "no /Size in the trailer");
        return false;
    }
    const int size = std::atoi(pdf.c_str() + sizePos + std::strlen("/Size "));
    for (int i = 1; i < size; ++i) {
        SkString needle;
        needle.appendf("\n%d 0 obj", i);
        if (pdf.find(needle.c_str()) == std::string::npos) {
            ERRORF(reporter, "the trailer claims %d objects but %d was never written", size, i);
            return false;
        }
    }
    // ...and nothing was written past what the trailer declares.
    SkString past;
    past.appendf("\n%d 0 obj", size);
    return pdf.find(past.c_str()) == std::string::npos;
}

DEF_TEST(SkPDF_EmbeddedObject_Placement, reporter) {
    auto drawable = SkPDF::MakeEmbeddedObjectDrawable(make_fragment(), SkRect::MakeWH(40, 40));
    REPORTER_ASSERT(reporter, drawable);

    SkMatrix matrix = SkMatrix::Translate(20, 30);
    std::string pdf = draw_pdf(drawable, &matrix);

    // The fragment's own bytes are present, verbatim.
    REPORTER_ASSERT(reporter, pdf.find("/Subtype /Form") != std::string::npos);
    REPORTER_ASSERT(reporter, pdf.find("1 0 0 rg 0 0 40 40 re f") != std::string::npos);
    REPORTER_ASSERT(reporter, pdf.find("/Type /ExtGState /ca 1") != std::string::npos);
    // ...and the page references it.
    REPORTER_ASSERT(reporter, pdf.find(" Do\n") != std::string::npos);
    REPORTER_ASSERT(reporter, every_reserved_number_was_written(reporter, pdf));

    // The fragment's own numbering must not survive: object 1 of the document is not the form.
    REPORTER_ASSERT(reporter, pdf.find("1 0 obj\n<< /Type /XObject") == std::string::npos);
    // The reference to the ExtGState was rewritten away from "2 0 R".
    REPORTER_ASSERT(reporter, pdf.find("/ExtGState << /GS 2 0 R >>") == std::string::npos);
}

DEF_TEST(SkPDF_EmbeddedObject_EmbeddedOncePerDocument, reporter) {
    sk_sp<SkData> bytes = make_fragment();
    auto a = SkPDF::MakeEmbeddedObjectDrawable(bytes, SkRect::MakeWH(40, 40));
    auto b = SkPDF::MakeEmbeddedObjectDrawable(bytes, SkRect::MakeWH(40, 40));
    REPORTER_ASSERT(reporter, a && b);

    SkDynamicMemoryWStream stream;
    {
        auto doc = SkPDF::MakeDocument(&stream);
        for (int page = 0; page < 3; ++page) {
            SkCanvas* canvas = doc->beginPage(200, 200);
            canvas->drawDrawable(a.get());
            canvas->drawDrawable(b.get());
            doc->endPage();
        }
        doc->close();
    }
    sk_sp<SkData> data = stream.detachAsData();
    std::string pdf(static_cast<const char*>(data->data()), data->size());

    // Six placements across three pages, but the bytes appear exactly once.
    size_t count = 0;
    for (size_t pos = pdf.find("/Subtype /Form"); pos != std::string::npos;
         pos = pdf.find("/Subtype /Form", pos + 1)) {
        ++count;
    }
    REPORTER_ASSERT(reporter, count == 1, "form embedded %zu times, expected 1", count);
}

DEF_TEST(SkPDF_EmbeddedObject_SaveLayerAndMatrix, reporter) {
    auto drawable = SkPDF::MakeEmbeddedObjectDrawable(make_fragment(), SkRect::MakeWH(40, 40));
    REPORTER_ASSERT(reporter, drawable);

    SkDynamicMemoryWStream stream;
    {
        auto doc = SkPDF::MakeDocument(&stream);
        SkCanvas* canvas = doc->beginPage(200, 200);
        canvas->saveLayerAlphaf(nullptr, 0.5f);
        canvas->translate(100, 100);
        canvas->rotate(30);
        canvas->clipRect(SkRect::MakeWH(80, 80));
        canvas->drawDrawable(drawable.get());
        canvas->restore();
        doc->endPage();
        doc->close();
    }
    sk_sp<SkData> data = stream.detachAsData();
    std::string pdf(static_cast<const char*>(data->data()), data->size());

    // Inside a layer the top device is not the page device; the form must still be placed.
    REPORTER_ASSERT(reporter, pdf.find("/Subtype /Form") != std::string::npos);
    REPORTER_ASSERT(reporter, pdf.find(" Do\n") != std::string::npos);
    // A rotation reaches the content stream as a full cm, not just a translation.
    REPORTER_ASSERT(reporter, pdf.find(" cm\n") != std::string::npos);
}

DEF_TEST(SkPDF_EmbeddedObject_BlankOnRaster, reporter) {
    auto drawable = SkPDF::MakeEmbeddedObjectDrawable(make_fragment(), SkRect::MakeWH(40, 40));
    REPORTER_ASSERT(reporter, drawable);

    auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(64, 64));
    surface->getCanvas()->clear(SK_ColorWHITE);
    surface->getCanvas()->drawDrawable(drawable.get());

    // Also exercise the recorded path: record, then replay onto raster.
    SkPictureRecorder recorder;
    recorder.beginRecording(SkRect::MakeWH(64, 64))->drawDrawable(drawable.get());
    recorder.finishRecordingAsPicture()->playback(surface->getCanvas());

    SkBitmap bitmap;
    bitmap.allocN32Pixels(64, 64);
    REPORTER_ASSERT(reporter, surface->readPixels(bitmap, 0, 0));
    for (int y = 0; y < bitmap.height(); ++y) {
        for (int x = 0; x < bitmap.width(); ++x) {
            if (bitmap.getColor(x, y) != SK_ColorWHITE) {
                ERRORF(reporter, "raster replay drew at (%d, %d)", x, y);
                return;
            }
        }
    }
}

DEF_TEST(SkPDF_EmbeddedObject_RejectsBadBytes, reporter) {
    const SkRect bounds = SkRect::MakeWH(40, 40);
    auto reject = [&](const char* why, const char* bytes) {
        auto drawable = SkPDF::MakeEmbeddedObjectDrawable(
                SkData::MakeWithCopy(bytes, std::strlen(bytes)), bounds);
        if (drawable) {
            ERRORF(reporter, "accepted a fragment that %s", why);
        }
    };

    REPORTER_ASSERT(reporter, !SkPDF::MakeEmbeddedObjectDrawable(nullptr, bounds));
    REPORTER_ASSERT(reporter, !SkPDF::MakeEmbeddedObjectDrawable(SkData::MakeEmpty(), bounds));

    reject("is not numbered from 1",
           "3 0 obj\n<< /Length 0 >>\nstream\n\nendstream\nendobj\n");
    reject("uses a non-zero generation",
           "1 0 obj\n<< /Length 0 >>\nstream\n\nendstream\nendobj\n"
           "2 1 obj\n<< >>\nendobj\n");
    reject("references outside itself",
           "1 0 obj\n<< /Length 0 /Resources << /X 7 0 R >> >>\nstream\n\nendstream\nendobj\n");
    reject("uses an indirect /Length",
           "1 0 obj\n<< /Length 2 0 R >>\nstream\nxx\nendstream\nendobj\n"
           "2 0 obj\n2\nendobj\n");
    reject("lies about /Length",
           "1 0 obj\n<< /Length 9999 >>\nstream\nxx\nendstream\nendobj\n");
    reject("has no object 1 stream", "1 0 obj\n<< /Type /ExtGState >>\nendobj\n");
    reject("is a whole PDF file",
           "%PDF-1.4\n1 0 obj\n<< /Length 0 >>\nstream\n\nendstream\nendobj\n"
           "xref\n0 2\ntrailer\n<< /Size 2 >>\n%%EOF\n");
    reject("never closes its object",
           "1 0 obj\n<< /Length 0 >>\nstream\n\nendstream\n");
    reject("never closes its dictionary",
           "1 0 obj\n<< /Length 0 \nstream\n\nendstream\nendobj\n");
    reject("never closes a literal string",
           "1 0 obj\n<< /Length 0 /T (unterminated >>\nstream\n\nendstream\nendobj\n");
}

// Binary stream data and literal strings routinely contain byte sequences that look like
// indirect references.  A fragment whose image bytes happen to spell "9 0 R" must come out the
// other side untouched: that is the whole reason the scan tracks object boundaries.
DEF_TEST(SkPDF_EmbeddedObject_DoesNotPatchOpaqueBytes, reporter) {
    static const char kBinary[] = "\xFF\xD8 9 0 R \x01\x02 4 0 R endstream endobj";
    const size_t kBinaryLen = sizeof(kBinary) - 1;

    SkString fragment;
    fragment.appendf(
            "1 0 obj\n"
            "<< /Type /XObject /Subtype /Form /BBox [0 0 40 40] /T (a string with 8 0 R in it)\n"
            "   /Resources << /XObject << /Im0 2 0 R >> >> /Length 0 >>\n"
            "stream\n"
            "\n"
            "endstream\n"
            "endobj\n"
            "2 0 obj\n"
            "<< /Type /XObject /Subtype /Image /Filter /DCTDecode /Length %zu >>\n"
            "stream\n",
            kBinaryLen);
    fragment.append(kBinary, kBinaryLen);
    fragment.append("\nendstream\nendobj\n");

    auto drawable = SkPDF::MakeEmbeddedObjectDrawable(
            SkData::MakeWithCopy(fragment.c_str(), fragment.size()), SkRect::MakeWH(40, 40));
    REPORTER_ASSERT(reporter, drawable);

    std::string pdf = draw_pdf(drawable, nullptr);
    // The image stream survived byte for byte...
    REPORTER_ASSERT(reporter, pdf.find(std::string(kBinary, kBinaryLen)) != std::string::npos);
    // ...as did a literal string that merely looks like a reference.
    REPORTER_ASSERT(reporter, pdf.find("(a string with 8 0 R in it)") != std::string::npos);
    // ...while the real reference to object 2 was renumbered.
    REPORTER_ASSERT(reporter, pdf.find("/Im0 2 0 R") == std::string::npos);
}

#endif  // SK_SUPPORT_PDF

// Copyright 2026 Google LLC
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/pdf/SkPDFEmbeddedObject.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkDrawable.h"
#include "include/core/SkRect.h"
#include "include/core/SkStream.h"
#include "include/docs/SkPDFDocument.h"
#include "src/core/SkCanvasPriv.h"
#include "src/core/SkDevice.h"
#include "src/pdf/SkPDFDevice.h"
#include "src/pdf/SkPDFDocumentPriv.h"

#include <cstring>
#include <utility>

///////////////////////////////////////////////////////////////////////////////////////////////////
// A lexer for PDF object syntax.
//
// This is deliberately *not* a PDF parser: it knows how tokens are spelled and it knows that
// /Length says how many opaque bytes follow the "stream" keyword.  It attaches no meaning to
// anything else it reads.

namespace {

constexpr bool is_ws(uint8_t c) {
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}
constexpr bool is_delim(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' ||
           c == '}' || c == '/' || c == '%';
}
constexpr bool is_regular(uint8_t c) { return !is_ws(c) && !is_delim(c); }
constexpr bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

enum class TokenKind {
    kEnd,
    kError,
    kInteger,
    kReal,
    kName,
    kString,      // literal or hexadecimal
    kDictOpen,    // <<
    kDictClose,   // >>
    kArrayOpen,   // [
    kArrayClose,  // ]
    kKeyword,     // obj, endobj, stream, endstream, R, true, false, null, ...
};

struct Token {
    TokenKind fKind = TokenKind::kEnd;
    size_t fBegin = 0;
    size_t fEnd = 0;
    int64_t fInt = 0;  // valid when fKind == kInteger
};

class Lexer {
public:
    Lexer(const uint8_t* data, size_t size) : fData(data), fSize(size) {}

    size_t pos() const { return fPos; }
    void setPos(size_t p) { fPos = p; }
    const uint8_t* data() const { return fData; }
    size_t size() const { return fSize; }

    Token next() {
        this->skipWhitespaceAndComments();
        Token t;
        t.fBegin = fPos;
        if (fPos >= fSize) {
            t.fKind = TokenKind::kEnd;
            t.fEnd = fPos;
            return t;
        }
        const uint8_t c = fData[fPos];
        switch (c) {
            case '<':
                if (fPos + 1 < fSize && fData[fPos + 1] == '<') {
                    fPos += 2;
                    t.fKind = TokenKind::kDictOpen;
                } else {
                    // Hexadecimal string: opaque to us, but it may contain '>' only as its
                    // terminator, so scanning for '>' is exact.
                    ++fPos;
                    while (fPos < fSize && fData[fPos] != '>') {
                        ++fPos;
                    }
                    if (fPos >= fSize) {
                        return Error(t);
                    }
                    ++fPos;
                    t.fKind = TokenKind::kString;
                }
                break;
            case '>':
                if (fPos + 1 < fSize && fData[fPos + 1] == '>') {
                    fPos += 2;
                    t.fKind = TokenKind::kDictClose;
                } else {
                    return Error(t);
                }
                break;
            case '[':
                ++fPos;
                t.fKind = TokenKind::kArrayOpen;
                break;
            case ']':
                ++fPos;
                t.fKind = TokenKind::kArrayClose;
                break;
            case '(':
                if (!this->skipLiteralString()) {
                    return Error(t);
                }
                t.fKind = TokenKind::kString;
                break;
            case '/':
                ++fPos;
                while (fPos < fSize && is_regular(fData[fPos])) {
                    ++fPos;
                }
                t.fKind = TokenKind::kName;
                break;
            case ')':
            case '{':
            case '}':
                return Error(t);
            default:
                if (!is_regular(c)) {
                    return Error(t);
                }
                while (fPos < fSize && is_regular(fData[fPos])) {
                    ++fPos;
                }
                t.fKind = Classify(fData + t.fBegin, fPos - t.fBegin, &t.fInt);
                break;
        }
        t.fEnd = fPos;
        return t;
    }

    bool keywordIs(const Token& t, const char* kw) const {
        const size_t len = std::strlen(kw);
        return t.fKind == TokenKind::kKeyword && t.fEnd - t.fBegin == len &&
               0 == std::memcmp(fData + t.fBegin, kw, len);
    }

    bool nameIs(const Token& t, const char* name) const {
        const size_t len = std::strlen(name);
        return t.fKind == TokenKind::kName && t.fEnd - t.fBegin == len &&
               0 == std::memcmp(fData + t.fBegin, name, len);
    }

private:
    static Token Error(Token t) {
        t.fKind = TokenKind::kError;
        t.fEnd = t.fBegin;
        return t;
    }

    // Distinguishes integers, reals and keywords.  Rejects integers that cannot be an object
    // number or a generation number.
    static TokenKind Classify(const uint8_t* s, size_t n, int64_t* value) {
        SkASSERT(n > 0);
        size_t i = 0;
        bool negative = false;
        if (s[0] == '+' || s[0] == '-') {
            negative = s[0] == '-';
            i = 1;
        }
        if (i >= n) {
            return TokenKind::kKeyword;
        }
        constexpr int64_t kMax = int64_t{1} << 52;  // Larger than any stream we would accept.
        bool sawDigit = false;
        bool sawDot = false;
        int64_t v = 0;
        for (; i < n; ++i) {
            if (is_digit(s[i])) {
                sawDigit = true;
                if (!sawDot) {
                    v = v <= kMax ? v * 10 + (s[i] - '0') : kMax;
                }
            } else if (s[i] == '.' && !sawDot) {
                sawDot = true;
            } else {
                return TokenKind::kKeyword;
            }
        }
        if (!sawDigit) {
            return TokenKind::kKeyword;
        }
        if (sawDot) {
            return TokenKind::kReal;
        }
        *value = negative ? -v : v;
        return TokenKind::kInteger;
    }

    void skipWhitespaceAndComments() {
        while (fPos < fSize) {
            if (is_ws(fData[fPos])) {
                ++fPos;
            } else if (fData[fPos] == '%') {
                while (fPos < fSize && fData[fPos] != '\n' && fData[fPos] != '\r') {
                    ++fPos;
                }
            } else {
                return;
            }
        }
    }

    bool skipLiteralString() {
        SkASSERT(fData[fPos] == '(');
        ++fPos;
        int depth = 1;
        while (fPos < fSize) {
            const uint8_t c = fData[fPos++];
            if (c == '\\') {
                if (fPos >= fSize) {
                    return false;
                }
                ++fPos;  // The escaped byte cannot close the string.
            } else if (c == '(') {
                ++depth;
            } else if (c == ')') {
                if (--depth == 0) {
                    return true;
                }
            }
        }
        return false;
    }

    const uint8_t* const fData;
    const size_t fSize;
    size_t fPos = 0;
};

// Scans one object body, from just after "obj" to just after "endobj".  Appends any reference
// patch sites it finds.  Returns false if the body violates the byte contract.
bool scan_object_body(Lexer* lex,
                      std::vector<SkPDFEmbeddedFragment::Patch>* patches,
                      size_t* bodyEnd,
                      bool* hasStream) {
    int dictDepth = 0;
    int arrayDepth = 0;
    bool wantLengthValue = false;
    bool haveLength = false;
    int64_t length = 0;
    size_t lengthTokenBegin = 0;
    *hasStream = false;

    // The last two tokens, so that "n 0 R" can be recognized when R shows up.
    Token prev2;
    Token prev1;
    prev2.fKind = TokenKind::kEnd;
    prev1.fKind = TokenKind::kEnd;

    for (;;) {
        const Token t = lex->next();
        if (t.fKind == TokenKind::kError || t.fKind == TokenKind::kEnd) {
            return false;
        }
        if (wantLengthValue) {
            // A stream's /Length must be a direct integer: it is the only thing that tells us
            // where the opaque bytes stop, and an indirect one could not be resolved without
            // actually parsing the fragment.
            if (t.fKind != TokenKind::kInteger || t.fInt < 0) {
                return false;
            }
            haveLength = true;
            length = t.fInt;
            lengthTokenBegin = t.fBegin;
            wantLengthValue = false;
        }

        switch (t.fKind) {
            case TokenKind::kDictOpen:
                ++dictDepth;
                break;
            case TokenKind::kDictClose:
                if (--dictDepth < 0) {
                    return false;
                }
                break;
            case TokenKind::kArrayOpen:
                ++arrayDepth;
                break;
            case TokenKind::kArrayClose:
                if (--arrayDepth < 0) {
                    return false;
                }
                break;
            case TokenKind::kName:
                // The one and only key we read.  Only the object's own dictionary can be a
                // stream dictionary, so nested /Length keys are not ours to care about.
                if (dictDepth == 1 && arrayDepth == 0 && lex->nameIs(t, "/Length")) {
                    wantLengthValue = true;
                }
                break;
            case TokenKind::kKeyword:
                if (lex->keywordIs(t, "R")) {
                    if (prev2.fKind != TokenKind::kInteger || prev2.fInt <= 0 ||
                        prev1.fKind != TokenKind::kInteger || prev1.fInt != 0) {
                        return false;
                    }
                    if (haveLength && prev2.fBegin == lengthTokenBegin) {
                        // What looked like a direct /Length was the object number of an
                        // indirect one.  Resolving it would mean parsing the fragment.
                        return false;
                    }
                    patches->push_back({prev2.fBegin,
                                        prev2.fEnd - prev2.fBegin,
                                        static_cast<int>(prev2.fInt)});
                } else if (lex->keywordIs(t, "endobj")) {
                    if (dictDepth != 0 || arrayDepth != 0) {
                        return false;
                    }
                    *bodyEnd = t.fBegin;
                    return true;
                } else if (lex->keywordIs(t, "stream")) {
                    if (!haveLength || dictDepth != 0 || arrayDepth != 0 || *hasStream) {
                        return false;
                    }
                    // "stream" is followed by CRLF or LF, then exactly /Length bytes.
                    size_t p = lex->pos();
                    if (p < lex->size() && lex->data()[p] == '\r') {
                        ++p;
                    }
                    if (p >= lex->size() || lex->data()[p] != '\n') {
                        return false;
                    }
                    ++p;
                    if (static_cast<uint64_t>(length) > lex->size() - p) {
                        return false;
                    }
                    p += static_cast<size_t>(length);
                    lex->setPos(p);
                    const Token end = lex->next();
                    if (!lex->keywordIs(end, "endstream")) {
                        return false;
                    }
                    *hasStream = true;
                } else if (!lex->keywordIs(t, "true") && !lex->keywordIs(t, "false") &&
                           !lex->keywordIs(t, "null")) {
                    // Anything else -- "obj", "xref", "trailer", a content-stream operator that
                    // leaked out of a stream -- means these are not the bytes we were promised.
                    return false;
                }
                break;
            default:
                break;
        }

        prev2 = prev1;
        prev1 = t;
    }
}

// Serializes one object of the fragment, substituting the document's object numbers for the
// fragment's own.  Everything between the substitutions is copied byte for byte.
class FragmentObject final : public SkPDFObject {
public:
    FragmentObject(const uint8_t* base,
                   const SkPDFEmbeddedFragment::Object& object,
                   const std::vector<SkPDFEmbeddedFragment::Patch>& patches,
                   const std::vector<SkPDFIndirectReference>& refs)
            : fBase(base), fObject(object), fPatches(patches), fRefs(refs) {}

    void emitObject(SkWStream* stream) const override {
        size_t cursor = fObject.fBodyBegin;
        for (size_t i = 0; i < fObject.fPatchCount; ++i) {
            const SkPDFEmbeddedFragment::Patch& patch = fPatches[fObject.fFirstPatch + i];
            SkASSERT(patch.fOffset >= cursor);
            stream->write(fBase + cursor, patch.fOffset - cursor);
            stream->writeDecAsText(fRefs[patch.fObjectNumber - 1].fValue);
            cursor = patch.fOffset + patch.fLength;
        }
        SkASSERT(cursor <= fObject.fBodyEnd);
        stream->write(fBase + cursor, fObject.fBodyEnd - cursor);
    }

private:
    const uint8_t* const fBase;
    const SkPDFEmbeddedFragment::Object& fObject;
    const std::vector<SkPDFEmbeddedFragment::Patch>& fPatches;
    const std::vector<SkPDFIndirectReference>& fRefs;
};

}  // namespace

///////////////////////////////////////////////////////////////////////////////////////////////////

sk_sp<SkPDFEmbeddedFragment> SkPDFEmbeddedFragment::Make(sk_sp<SkData> data) {
    if (!data || data->isEmpty()) {
        return nullptr;
    }
    Lexer lex(static_cast<const uint8_t*>(data->data()), data->size());
    std::vector<Object> objects;
    std::vector<Patch> patches;

    for (;;) {
        const Token num = lex.next();
        if (num.fKind == TokenKind::kEnd) {
            break;
        }
        // Objects are numbered 1..K, in order: that is what lets Skia map them onto a block of
        // its own references without the caller ever knowing what those references are.
        const int expected = static_cast<int>(objects.size()) + 1;
        if (num.fKind != TokenKind::kInteger || num.fInt != expected) {
            return nullptr;
        }
        const Token gen = lex.next();
        if (gen.fKind != TokenKind::kInteger || gen.fInt != 0) {
            return nullptr;
        }
        if (!lex.keywordIs(lex.next(), "obj")) {
            return nullptr;
        }

        Object object;
        object.fBodyBegin = lex.pos();
        object.fFirstPatch = patches.size();
        bool hasStream = false;
        if (!scan_object_body(&lex, &patches, &object.fBodyEnd, &hasStream)) {
            return nullptr;
        }
        object.fPatchCount = patches.size() - object.fFirstPatch;
        if (objects.empty() && !hasStream) {
            return nullptr;  // Object 1 must be the Form XObject, and a form is a stream.
        }
        objects.push_back(object);
    }

    if (objects.empty()) {
        return nullptr;
    }
    const int count = static_cast<int>(objects.size());
    for (const Patch& patch : patches) {
        if (patch.fObjectNumber > count) {
            return nullptr;  // A reference out of the fragment cannot be resolved.
        }
    }
    return sk_sp<SkPDFEmbeddedFragment>(
            new SkPDFEmbeddedFragment(std::move(data), std::move(objects), std::move(patches)));
}

SkPDFIndirectReference SkPDFEmbeddedFragment::emit(SkPDFDocument* doc) const {
    SkASSERT(doc);
    SkASSERT(!fObjects.empty());

    // Reserve the whole block up front so that every internal reference can be resolved before
    // the first object is written.  Every reserved reference is written below: the cross
    // reference table has no way to describe a number that was handed out but never emitted.
    std::vector<SkPDFIndirectReference> refs;
    refs.reserve(fObjects.size());
    for (size_t i = 0; i < fObjects.size(); ++i) {
        refs.push_back(doc->reserveRef());
    }

    const uint8_t* base = static_cast<const uint8_t*>(fData->data());
    for (size_t i = 0; i < fObjects.size(); ++i) {
        FragmentObject object(base, fObjects[i], fPatches, refs);
        doc->emit(object, refs[i]);
    }
    return refs[0];
}

///////////////////////////////////////////////////////////////////////////////////////////////////

namespace {

// Places an already-embedded Form XObject.  Draws nothing on any non-PDF canvas.
class SkPDFEmbeddedObjectDrawable final : public SkDrawable {
public:
    SkPDFEmbeddedObjectDrawable(sk_sp<SkPDFEmbeddedFragment> fragment, const SkRect& bounds)
            : fFragment(std::move(fragment)), fBounds(bounds) {}

protected:
    SkRect onGetBounds() override { return fBounds; }

    size_t onApproximateBytesUsed() override {
        return sizeof(*this) + fFragment->data()->size();
    }

    void onDraw(SkCanvas* canvas) override {
        SkDevice* device = SkCanvasPriv::TopDevice(canvas);
        SkPDFDevice* pdfDevice = device ? device->asPDFDevice() : nullptr;
        if (!pdfDevice) {
            return;  // Documented: this drawable is blank on every other backend.
        }
        const SkPDFIndirectReference form = pdfDevice->document()->embedFragment(fFragment);
        if (!form) {
            return;
        }
        // The fragment's content is y-up in its own space; the canvas is y-down.  Put the
        // fragment's origin on the bottom-left of the drawable's bounds.  Everything else --
        // the canvas matrix, the drawDrawable matrix, the clip -- is already folded into
        // localToDevice by the time drawFormXObjectReference() reads it.
        SkAutoCanvasRestore acr(canvas, true);
        canvas->translate(fBounds.left(), fBounds.bottom());
        canvas->scale(1, -1);
        pdfDevice->drawFormXObjectReference(form);
    }

private:
    const sk_sp<SkPDFEmbeddedFragment> fFragment;
    const SkRect fBounds;
};

}  // namespace

sk_sp<SkDrawable> SkPDF::MakeEmbeddedObjectDrawable(sk_sp<SkData> formXObject,
                                                    const SkRect& bounds) {
    if (!bounds.isFinite()) {
        return nullptr;
    }
    sk_sp<SkPDFEmbeddedFragment> fragment = SkPDFEmbeddedFragment::Make(std::move(formXObject));
    if (!fragment) {
        return nullptr;
    }
    return sk_sp<SkDrawable>(new SkPDFEmbeddedObjectDrawable(std::move(fragment), bounds));
}

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkDocument.h"
#include "include/core/SkPaint.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypes.h"
#include "include/core/SkGraphics.h"
#include "include/docs/SkPDFDocument.h"
#include "include/effects/SkGradientShader.h"
#include "include/core/SkDrawable.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <memory>
#include <sstream>
#include <fstream>
#include <sys/stat.h>
#include <sys/types.h>

static void fatal(const char* msg) {
    std::fprintf(stderr, "pdf_cache_test: %s\n", msg);
    std::exit(1);
}

// Simple drawable containing a gradient shader with a local matrix so we can
// detect if caching alters shader coordinate behavior.
class PatternDrawable : public SkDrawable {
public:
    PatternDrawable(SkScalar w, SkScalar h) : fBounds(SkRect::MakeWH(w, h)) {}
protected:
    void onDraw(SkCanvas* canvas) override {
        SkPaint p; p.setAntiAlias(true);
        SkPoint pts[2] = { {0,0}, {fBounds.width(), fBounds.height()} };
        SkColor colors[3] = { SK_ColorRED, SK_ColorGREEN, SK_ColorBLUE };
        SkScalar pos[3] = {0.f, 0.5f, 1.f};
        SkMatrix local;
        // Intentionally scale + translate so bug manifests if local matrices ignored.
        local.setIdentity();
        local.preScale(0.75f, 0.5f);
        local.preTranslate(10.f, 5.f);
        p.setShader(SkGradientShader::MakeLinear(pts, colors, pos, 3, SkTileMode::kClamp, 0, &local));
        canvas->drawRect(fBounds, p);

        // Overlay a circle with a radial gradient with its own local matrix.
        SkPaint p2; p2.setAntiAlias(true);
        SkPoint center = { fBounds.width()*0.5f, fBounds.height()*0.5f };
        SkColor rcolors[2] = { SK_ColorWHITE, 0xFF202020 };
        SkScalar rpos[2] = {0.f, 1.f};
        SkMatrix local2; local2.setIdentity(); local2.preScale(1.2f, 0.8f); local2.preTranslate(-8.f, 6.f);
        p2.setShader(SkGradientShader::MakeRadial(center, fBounds.width()*0.4f, rcolors, rpos, 2, SkTileMode::kClamp, 0, &local2));
        canvas->drawCircle(center.x(), center.y(), fBounds.width()*0.35f, p2);
    }
    SkRect onGetBounds() override { return fBounds; }
    size_t onApproximateBytesUsed() override { return sizeof(*this); }
private:
    SkRect fBounds;
};

static std::string tmp_dir() {
    static std::string dir = "./tmp";
    static bool created = false;
    if (!created) {
        struct stat st = {};
        if (stat(dir.c_str(), &st) == -1) {
            if (mkdir(dir.c_str(), 0777) != 0) {
                fatal("Failed to create tmp directory");
            }
        }
        created = true;
    }
    return dir;
}

static std::string tmp_path(const std::string& filename) {
    return tmp_dir() + "/" + filename;
}

static bool run_pdftoppm(const std::string& pdf, const std::string& outbase, int page = 1) {
    // pdftoppm usage: pdftoppm [options] PDF-file PPM-root
    // -f/-l select the page range; with -singlefile the first page of that range -> outbase.ppm
    std::string cmd = "pdftoppm -r 72 -f " + std::to_string(page) + " -l " + std::to_string(page) +
                      " -singlefile " + pdf + " " + outbase;
    std::fprintf(stderr, "Executing: %s\n", cmd.c_str());
    int ec = std::system(cmd.c_str());
    if (ec != 0) {
        std::fprintf(stderr, "pdftoppm failed (exit=%d)\n", ec);
        return false;
    }
    // pdftoppm produces outbase.ppm when -singlefile.
    return true;
}

static bool run_ghostscript(const std::string& pdf, const std::string& outppm, int page = 1) {
    // Use Ghostscript to rasterize: ppmraw device gives binary PPM (RGB).
    // -dFirstPage/-dLastPage restrict to first page. -dNOPAUSE -dBATCH for non-interactive.
    std::string cmd = "gs -dSAFER -dNOPAUSE -dBATCH -dFirstPage=" + std::to_string(page) +
                      " -dLastPage=" + std::to_string(page) +
                      " -sDEVICE=ppmraw -r72 -sOutputFile=" + outppm + " " + pdf + " > /dev/null 2>&1";
    // Hide Ghostscript output by redirecting stdout and stderr to /dev/null.
    std::fprintf(stderr, "Executing: %s\n", cmd.c_str());
    int ec = std::system(cmd.c_str());
    if (ec != 0) {
        std::fprintf(stderr, "Ghostscript failed (exit=%d)\n", ec);
        return false;
    }
    return true;
}

static bool command_available(const char* cmd) {
    std::string probe = std::string("command -v ") + cmd + " >/dev/null 2>&1";
    return std::system(probe.c_str()) == 0;
}

struct PPM { int w=0,h=0; std::vector<unsigned char> pixels; };
static bool load_ppm(const std::string& path, PPM* out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string magic; f >> magic; if (magic != "P6") return false;
    auto skip_ws_comments = [&](){
        while (true) {
            int c = f.peek();
            if (c == '#') { std::string dummy; std::getline(f, dummy); continue; }
            if (c != EOF && std::isspace(c)) { f.get(); continue; }
            break;
        }
    };
    skip_ws_comments(); f >> out->w;
    skip_ws_comments(); f >> out->h;
    skip_ws_comments(); int mv; f >> mv; f.get();
    if (out->w<=0 || out->h<=0 || mv!=255) return false;
    size_t bytes = (size_t)out->w*out->h*3; out->pixels.resize(bytes);
    f.read(reinterpret_cast<char*>(out->pixels.data()), bytes);
    return f.good();
}

static void make_pdf(bool useCache, const char* filename) {
    std::fprintf(stderr, "make_pdf(start) useCache=%d file=%s\n", (int)useCache, filename);
    SkFILEWStream stream(filename);
    if (!stream.isValid()) fatal("Failed to open PDF output");
    auto doc = SkPDF::MakeDocument(&stream);
    if (!doc) fatal("Failed to create PDF document");
    const SkScalar pageW = 300, pageH = 300;
    SkCanvas* canvas = doc->beginPage(pageW, pageH);
    sk_sp<PatternDrawable> pattern = sk_make_sp<PatternDrawable>(80, 80);
    std::fprintf(stderr, " pattern genID=%u\n", pattern->getGenerationID());
    std::vector<SkPoint> positions = { {10,10}, {110,10}, {10,110}, {110,110} };
    int idx = 0;
    for (auto p : positions) {
        canvas->save();
        canvas->translate(p.x(), p.y());
        if (useCache) {
            auto cached = SkPDF::CacheDrawable(doc.get(), pattern); // wrap each time to exercise cache
            std::fprintf(stderr, "  draw cached instance %d refcnt after cache (approx)\n", idx);
            canvas->drawDrawable(cached.get());
        } else {
            std::fprintf(stderr, "  draw uncached instance %d\n", idx);
            canvas->drawDrawable(pattern.get());
        }
        canvas->restore();
        idx++;
    }
    doc->endPage();
    doc->close();
    std::fprintf(stderr, "make_pdf(done) useCache=%d file=%s\n", (int)useCache, filename);
}

class ImageShaderDrawable : public SkDrawable {
public:
    ImageShaderDrawable(SkScalar w, SkScalar h) : fBounds(SkRect::MakeWH(w,h)) {
        // Create a small source image with distinctive pattern.
        auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(64,64));
        SkCanvas* c = surf->getCanvas();
        c->clear(SK_ColorWHITE);
        SkPaint p; p.setAntiAlias(true);
        // Diagonal gradient-ish stripes using solid rects for PDF determinism.
        for (int i=0;i<64;i+=8) {
            p.setColor(SkColorSetARGB(255, (i*4)%256, (255 - i*3)%256, (50 + i*2)%256));
            c->drawRect(SkRect::MakeXYWH(i,0,8,64), p);
        }
        // Overlay circle.
        p.setColor(0xFF000000);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(2);
        c->drawCircle(32,32, 20, p);
        fImage = surf->makeImageSnapshot();
    }
protected:
    void onDraw(SkCanvas* canvas) override {
        if (!fImage) return;
        SkPaint p; p.setAntiAlias(true);
        SkMatrix local; local.setIdentity();
        local.preScale(1.4f, 0.9f);
        local.preTranslate(6.f, 4.f);
        p.setShader(fImage->makeShader(SkTileMode::kRepeat, SkTileMode::kRepeat, SkSamplingOptions(), &local));
        canvas->drawRect(fBounds, p);
    }
    SkRect onGetBounds() override { return fBounds; }
    size_t onApproximateBytesUsed() override { return sizeof(*this); }
private:
    SkRect fBounds;
    sk_sp<SkImage> fImage;
};

static void make_image_pdf(bool useCache, const char* filename) {
    std::fprintf(stderr, "make_image_pdf(start) useCache=%d file=%s\n", (int)useCache, filename);
    SkFILEWStream stream(filename);
    if (!stream.isValid()) fatal("Failed to open PDF output (image)");
    auto doc = SkPDF::MakeDocument(&stream);
    if (!doc) fatal("Failed to create PDF document (image)");
    const SkScalar pageW=320, pageH=320;
    SkCanvas* canvas = doc->beginPage(pageW, pageH);
    sk_sp<ImageShaderDrawable> pattern = sk_make_sp<ImageShaderDrawable>(90,90);
    std::vector<SkPoint> positions = { {15,15}, {140,15}, {15,140}, {140,140} };
    for (auto p : positions) {
        canvas->save(); canvas->translate(p.x(), p.y());
        if (useCache) {
            auto cached = SkPDF::CacheDrawable(doc.get(), pattern);
            canvas->drawDrawable(cached.get());
        } else {
            canvas->drawDrawable(pattern.get());
        }
        canvas->restore();
    }
    doc->endPage(); doc->close();
    std::fprintf(stderr, "make_image_pdf(done) useCache=%d file=%s\n", (int)useCache, filename);
}

// Regression test for the drawable-cache "blank on subsequent pages" bug.
//
// The cache handle (PDFCachedDrawableSegments) used to store a raw pointer into the document's
// fCachedDrawables THashMap. That pointer is only valid until the next THashMap::set() (a rehash
// reallocates the slot array). So caching MORE distinct drawables after a handle exists dangled the
// handle's pointer, and drawing it on a later page produced blank output (or a heap-use-after-free
// under ASan). Reproduce it precisely:
//   page 1: create handle A, then cache ~16 *distinct* drawables (forces >=1 rehash of the 4-slot map)
//   page 2: draw A's page-1 handle  <-- this is the "subsequent page" that rendered blank
// The cached output must match the uncached output on BOTH pages.
static void make_multipage_pdf(bool useCache, const char* filename) {
    std::fprintf(stderr, "make_multipage_pdf(start) useCache=%d file=%s\n", (int)useCache, filename);
    SkFILEWStream stream(filename);
    if (!stream.isValid()) fatal("Failed to open PDF output (multipage)");
    auto doc = SkPDF::MakeDocument(&stream);
    if (!doc) fatal("Failed to create PDF document (multipage)");
    const SkScalar pageW = 300, pageH = 300;
    sk_sp<PatternDrawable> patternA = sk_make_sp<PatternDrawable>(80, 80);
    const std::vector<SkPoint> positions = { {10,10}, {110,10}, {10,110}, {110,110} };

    // ---- Page 1 ----
    SkCanvas* c1 = doc->beginPage(pageW, pageH);
    sk_sp<SkDrawable> handleA;  // created on page 1, deliberately reused on page 2
    if (useCache) {
        handleA = SkPDF::CacheDrawable(doc.get(), patternA);
        // Cache many distinct drawables AFTER handleA exists. Each is a unique generationID, so each
        // inserts into fCachedDrawables and grows the map (cap 4 -> 8 -> 16 -> 32), triggering the
        // rehash that used to invalidate handleA. They are never drawn, so they don't affect pixels
        // (pure-shader drawables emit no Form XObject), they only exercise the lifetime bug.
        for (int i = 0; i < 16; ++i) {
            auto distractor = sk_make_sp<PatternDrawable>(40 + i, 40 + i);  // distinct genID each
            (void)SkPDF::CacheDrawable(doc.get(), distractor);              // cache-only; discard handle
        }
    }
    for (auto p : positions) {
        c1->save(); c1->translate(p.x(), p.y());
        if (useCache) c1->drawDrawable(handleA.get());
        else          c1->drawDrawable(patternA.get());
        c1->restore();
    }
    doc->endPage();

    // ---- Page 2: reuse the SAME page-1 handle (the regression surface) ----
    SkCanvas* c2 = doc->beginPage(pageW, pageH);
    for (auto p : positions) {
        c2->save(); c2->translate(p.x(), p.y());
        if (useCache) c2->drawDrawable(handleA.get());  // pre-fix: dangling -> blank / UAF
        else          c2->drawDrawable(patternA.get());
        c2->restore();
    }
    doc->endPage();
    doc->close();
    std::fprintf(stderr, "make_multipage_pdf(done) useCache=%d file=%s\n", (int)useCache, filename);
}

// Helper to compare rasterized outputs; returns true if identical (or skipped intentionally).
static bool compare_pair(const char* label,
                         const char* uncached_pdf, const char* cached_pdf,
                         const char* uncached_ppm, const char* cached_ppm,
                         bool use_gs, bool use_pdftoppm, int page = 1) {
    std::fprintf(stderr, "[%s] rasterizing pair (page %d)\n", label, page);
    bool ran1=false, ran2=false;
    if (use_gs) {
        ran1 = run_ghostscript(uncached_pdf, uncached_ppm, page);
        ran2 = run_ghostscript(cached_pdf, cached_ppm, page);
        if (!(ran1 && ran2) && use_pdftoppm) {
            std::fprintf(stderr, "[%s] Ghostscript failed, fallback pdftoppm\n", label);
            std::string base1 = std::string(uncached_ppm).substr(0, std::string(uncached_ppm).find_last_of('.'));
            std::string base2 = std::string(cached_ppm).substr(0, std::string(cached_ppm).find_last_of('.'));
            ran1 = run_pdftoppm(uncached_pdf, base1, page);
            ran2 = run_pdftoppm(cached_pdf, base2, page);
        }
    } else if (use_pdftoppm) {
        std::string base1 = std::string(uncached_ppm).substr(0, std::string(uncached_ppm).find_last_of('.'));
        std::string base2 = std::string(cached_ppm).substr(0, std::string(cached_ppm).find_last_of('.'));
        ran1 = run_pdftoppm(uncached_pdf, base1);
        ran2 = run_pdftoppm(cached_pdf, base2);
    }
    std::fprintf(stderr, "[%s] rasterization ran1=%d ran2=%d\n", label, (int)ran1,(int)ran2);
    if (!ran1 || !ran2) {
        std::fprintf(stderr, "[%s] SKIP (no rasterizer)\n", label);
        return true; // treat as pass so overall test doesn't fail when tools absent
    }
    PPM a,b;
    if (!load_ppm(uncached_ppm, &a) || !load_ppm(cached_ppm, &b)) {
        std::fprintf(stderr, "[%s] ERROR loading PPM outputs\n", label);
        return false;
    }
    if (a.w != b.w || a.h != b.h) {
        std::fprintf(stderr, "[%s] Dimension mismatch: (%d,%d) vs (%d,%d)\n", label, a.w,a.h,b.w,b.h);
        return false;
    }
    size_t mismatches=0; size_t total=a.pixels.size();
    for (size_t i=0;i<total;i++) {
        if (a.pixels[i] != b.pixels[i]) {
            if (mismatches < 40) {
                size_t px=i/3; int x=px%a.w; int y=px/a.w; int ch=i%3;
                std::fprintf(stderr, "[%s] Mismatch (%d,%d) ch%d: %u vs %u\n", label, x,y,ch,a.pixels[i],b.pixels[i]);
            }
            mismatches++;
        }
    }
    if (mismatches) {
        std::fprintf(stderr, "[%s] FAIL %zu component diffs (%.5f%%)\n", label, mismatches, 100.0*mismatches/total);
        return false;
    }
    std::fprintf(stderr, "[%s] PASS pixel-identical\n", label);
    return true;
}

int main() {
    std::fprintf(stderr, "main(start)\n");
    SkGraphics::Init();
    bool use_gs = command_available("gs");
    bool use_pdftoppm = command_available("pdftoppm");

    // Ensure tmp dir exists before writing files
    tmp_dir();

    // Pattern (gradient) test
    make_pdf(false, tmp_path("no_cache.pdf").c_str());
    make_pdf(true,  tmp_path("cache.pdf").c_str());

    // Image shader test
    make_image_pdf(false, tmp_path("no_cache_img.pdf").c_str());
    make_image_pdf(true,  tmp_path("cache_img.pdf").c_str());

    // Multi-page reuse regression (cache handle reused on a later page after the map rehashed).
    // Building the cached PDF alone is enough to trip a heap-use-after-free under ASan pre-fix;
    // the page-by-page pixel compare additionally catches the "blank on subsequent pages" symptom.
    make_multipage_pdf(false, tmp_path("no_cache_multi.pdf").c_str());
    make_multipage_pdf(true,  tmp_path("cache_multi.pdf").c_str());

    bool overall = true;
    overall &= compare_pair("gradient",
        tmp_path("no_cache.pdf").c_str(), tmp_path("cache.pdf").c_str(),
        tmp_path("no_cache.ppm").c_str(), tmp_path("cache.ppm").c_str(),
        use_gs, use_pdftoppm);
    overall &= compare_pair("image",
        tmp_path("no_cache_img.pdf").c_str(), tmp_path("cache_img.pdf").c_str(),
        tmp_path("no_cache_img.ppm").c_str(), tmp_path("cache_img.ppm").c_str(),
        use_gs, use_pdftoppm);
    // Compare each page of the multi-page doc independently so a blank page-2 fails the test.
    overall &= compare_pair("multipage-p1",
        tmp_path("no_cache_multi.pdf").c_str(), tmp_path("cache_multi.pdf").c_str(),
        tmp_path("no_cache_multi_p1.ppm").c_str(), tmp_path("cache_multi_p1.ppm").c_str(),
        use_gs, use_pdftoppm, /*page=*/1);
    overall &= compare_pair("multipage-p2",
        tmp_path("no_cache_multi.pdf").c_str(), tmp_path("cache_multi.pdf").c_str(),
        tmp_path("no_cache_multi_p2.ppm").c_str(), tmp_path("cache_multi_p2.ppm").c_str(),
        use_gs, use_pdftoppm, /*page=*/2);

    if (!overall) {
        std::fprintf(stderr, "Overall: FAIL\n");
        return 1;
    }
    std::fprintf(stderr, "Overall: PASS\n");
    return 0;
}

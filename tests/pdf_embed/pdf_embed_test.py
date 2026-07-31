#!/usr/bin/env python3
# Copyright 2026 Google LLC
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.
"""End-to-end test for SkPDF::MakeEmbeddedObjectDrawable.

mupdf (via PyMuPDF) plays the part of the downstream consumer.  Every page of a real
user-supplied PDF goes through the whole set of checks:

  1. mupdf turns the page into a Form XObject and serializes it, plus everything the form
     depends on, into the byte-fragment format the Skia API accepts.
  2. The C++ program places that fragment onto SkPDF pages in several ways.
  3. mupdf renders Skia's output and an independently-placed reference, and the rasters must
     come out identical -- not similar, identical.

It also checks the properties the whole feature exists for: the page's image and font streams
survive byte for byte, and its text is still text.

The default source document, assets/Graphics-wpf.pdf, is a PDFsharp sample taken from the
PDFTest corpus (https://github.com/sambitdash/PDFTest/blob/master/files/Graphics-wpf.pdf).
Its five pages cover curves, shapes, paths, text with several embedded fonts, and images.

Usage: pdf_embed_test.py <path-to-pdf_embed_test-binary> [workdir] [source.pdf]
"""

import math
import os
import re
import struct
import subprocess
import sys

import pymupdf

DEFAULT_SOURCE = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "assets", "Graphics-wpf.pdf")
DPI = 144                  # rendering resolution for the comparisons
SCALE = DPI / 72.0

W = H = 0.0                # the page being tested, in points; set by run_page()
FRAGMENT_PATH = None

FAILURES = []
PAGE = ""                  # which page's checks are running, for the summary


def check(ok, what):
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        FAILURES.append(PAGE + what)
    return ok


# --------------------------------------------------------------------------------------------
# 1. Source page -> Form XObject fragment.
#
# This is the consumer's side of the byte contract: mupdf produces the form, and the consumer
# serializes it and its dependencies as objects numbered 1..K.

REF_RE = re.compile(rb"(?<![0-9.])(\d+) 0 R\b")


def collect_objects(doc, root):
    """Breadth-first over the indirect references reachable from `root`."""
    order, seen, queue = [], {root}, [root]
    while queue:
        xref = queue.pop(0)
        order.append(xref)
        body = doc.xref_object(xref, compressed=True).encode("latin-1")
        for m in REF_RE.finditer(body):
            n = int(m.group(1))
            if n not in seen and 0 < n < doc.xref_length():
                seen.add(n)
                queue.append(n)
    return order


def serialize_fragment(doc, form_xref):
    """Emits the fragment: object 1 wraps mupdf's form, objects 2..K are the graph it needs."""
    order = collect_objects(doc, form_xref)
    # Object 1 is ours (the wrapper); mupdf's objects start at 2.
    number = {xref: i + 2 for i, xref in enumerate(order)}

    out = bytearray()

    wrapper = b"/X0 Do\n"
    out += (
        b"1 0 obj\n"
        b"<< /Type /XObject /Subtype /Form /BBox [0 0 %d %d]\n"
        b"   /Resources << /XObject << /X0 %d 0 R >> >>\n"
        b"   /Length %d >>\nstream\n" % (int(W), int(H), number[form_xref], len(wrapper))
    ) + wrapper + b"endstream\nendobj\n"

    for xref in order:
        body = doc.xref_object(xref, compressed=True).encode("latin-1")
        body = REF_RE.sub(lambda m: b"%d 0 R" % number[int(m.group(1))], body)
        out += b"%d 0 obj\n" % number[xref]
        if doc.xref_is_stream(xref):
            raw = doc.xref_stream_raw(xref)
            # /Length must be a direct integer, and must be the truth.
            body = re.sub(rb"/Length\s+\d+( 0 R)?", b"", body)
            body = body.rstrip()
            assert body.endswith(b">>"), body[-40:]
            body = body[:-2] + b" /Length %d >>" % len(raw)
            out += body + b"\nstream\n" + raw + b"\nendstream\nendobj\n"
        else:
            out += body + b"\nendobj\n"
    return bytes(out), number


def make_fragment(src_path, pageno, frag_path):
    src = pymupdf.open(src_path)
    tmp = pymupdf.open()
    page = tmp.new_page(width=W, height=H)
    # mupdf's own page-to-Form-XObject conversion.
    page.show_pdf_page(pymupdf.Rect(0, 0, W, H), src, pageno)
    tmp_path = frag_path + ".tmp.pdf"
    tmp.save(tmp_path, garbage=0, deflate=True)
    tmp.close()

    tmp = pymupdf.open(tmp_path)
    # The form the page itself draws; it may reference further forms, which the fragment
    # serializer will pick up as dependencies.
    forms = [x for (x, _name, invoker, _bbox) in tmp[0].get_xobjects()
             if invoker == 0 and
             "/Subtype/Form" in tmp.xref_object(x, compressed=True).replace(" ", "")]
    assert len(forms) == 1, "expected exactly one form on the page, got %r" % forms
    fragment, _ = serialize_fragment(tmp, forms[0])
    tmp.close()
    src.close()

    with open(frag_path, "wb") as f:
        f.write(fragment)
    return fragment


# --------------------------------------------------------------------------------------------
# 4. Reference documents: the same fragment, placed by an independently computed matrix.


def num(v):
    """A PDF real, spelled the way Skia spells it.

    A port of SkFloatToDecimal (src/utils/SkFloatToDecimal.cpp).  The reference has to emit
    the same digits Skia does, not merely a close value: for an irrational matrix, two
    serializers that round differently in the ninth digit hand mupdf two different doubles,
    and the raster then differs by a pixel here and there along antialiased edges -- which
    would say nothing about whether the fragment was placed correctly.
    """
    f = struct.unpack("<f", struct.pack("<f", v))[0]  # SkScalar is a float
    if f == 0.0 or not math.isfinite(f):
        return b"0"
    sign = b""
    if f < 0.0:
        sign, f = b"-", -f

    _, binary_exponent = math.frexp(f)
    decimal_exponent = math.floor(0.3010299956639812 * binary_exponent)  # log10(2)
    decimal_shift = decimal_exponent - 8
    power = 10.0 ** (-decimal_shift)
    d = int(f * power + 0.5)
    if d > 167772159:  # floor(pow(10, 1 + log10(1 << 24))): one fewer digit for 24-bit floats
        decimal_shift = decimal_exponent - 7
        d = int(f * (power * 0.1) + 0.5)
    while d % 10 == 0:
        d //= 10
        decimal_shift += 1

    digits = str(d).encode()
    if decimal_shift >= 0:
        return sign + digits + b"0" * decimal_shift
    before = len(digits) + decimal_shift
    if before > 0:
        return sign + digits[:before] + b"." + digits[before:]
    return sign + b"." + b"0" * -before + digits


def nums(vs):
    return b" ".join(num(v) for v in vs)


def write_reference(path, page_w, page_h, cm, alpha=None, clip=None):
    """A minimal PDF placing the fragment with the given cm, written by hand."""
    with open(FRAGMENT_PATH, "rb") as f:
        fragment = f.read()

    # The fragment's objects are numbered 1..K; put them at 4..K+3 and keep 1..3 for the
    # catalog, the page tree and the page.
    base = 3
    k = len(re.findall(rb"^(\d+) 0 obj", fragment, re.M))
    body = re.sub(rb"(?<![0-9.])(\d+) 0 (R|obj)\b",
                  lambda m: b"%d 0 %s" % (int(m.group(1)) + base, m.group(2)),
                  fragment)
    form = base + 1              # the fragment's Form XObject
    gs_num = base + k + 1        # the alpha graphic state, when there is one
    group_num = base + k + 2     # the transparency group, when there is one
    contents_num = base + k + 3

    placement_ops = b"%s cm\n/Fm0 Do\n" % nums(cm)

    extra = b""
    content = b"q\n"
    if clip:
        content += b"%s re W n\n" % nums(clip)
    if alpha is None:
        content += placement_ops
        resources = b"<< /XObject << /Fm0 %d 0 R >> >>" % form
    else:
        # Skia expresses per-element opacity as a layer, which reaches PDF as a transparency
        # group drawn through a constant-alpha graphic state.  Say the same thing here.
        content += b"/GSa gs\n/Gr0 Do\n"
        resources = (b"<< /XObject << /Gr0 %d 0 R >> /ExtGState << /GSa %d 0 R >> >>"
                     % (group_num, gs_num))
        extra = b"%d 0 obj\n<< /Type /ExtGState /ca %s /CA %s >>\nendobj\n" % (
            gs_num, num(alpha), num(alpha))
        extra += (b"%d 0 obj\n<< /Type /XObject /Subtype /Form /BBox [0 0 %s %s]\n"
                  b"   /Group << /S /Transparency /I true >>\n"
                  b"   /Resources << /XObject << /Fm0 %d 0 R >> >> /Length %d >>\n"
                  b"stream\n%sendstream\nendobj\n"
                  % (group_num, num(page_w), num(page_h), form, len(placement_ops),
                     placement_ops))
    content += b"Q\n"

    objects = [
        b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
        b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n",
        b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %s %s] /Resources %s "
        b"/Contents %d 0 R >>\nendobj\n" % (num(page_w), num(page_h), resources, contents_num),
    ]
    contents = b"%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n" % (
        contents_num, len(content), content)

    out = bytearray(b"%PDF-1.7\n")
    offsets = {}
    for chunk in objects + [body, extra, contents]:
        for m in re.finditer(rb"^(\d+) 0 obj", chunk, re.M):
            offsets[int(m.group(1))] = len(out) + m.start()
        out += chunk

    highest = max(offsets)
    xref_at = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (highest + 1)
    for n in range(1, highest + 1):
        out += b"%010d 00000 n \n" % offsets.get(n, 0)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (
        highest + 1, xref_at)
    with open(path, "wb") as f:
        f.write(bytes(out))


def mat(*v):
    return list(v)


def mul(a, b):
    """PDF matrix product: apply `a`, then `b`."""
    a0, a1, a2, a3, a4, a5 = a
    b0, b1, b2, b3, b4, b5 = b
    return [a0 * b0 + a1 * b2, a0 * b1 + a1 * b3,
            a2 * b0 + a3 * b2, a2 * b1 + a3 * b3,
            a4 * b0 + a5 * b2 + b4, a4 * b1 + a5 * b3 + b5]


def flip(h):
    """Skia device space (y down, origin top left) -> PDF page space, for a page of height h."""
    return mat(1, 0, 0, -1, 0, h)


def placement(skia_m, page_h, bounds_left=0.0, bounds_bottom=H):
    """Total fragment-space -> PDF-page-space matrix for a placement.

    Three steps, composed independently of Skia: the drawable puts the fragment's origin on
    the bottom-left of its bounds with the fragment's y-axis pointing up; the canvas matrix
    maps that into Skia's device space; the page flip maps device space into PDF page space.
    """
    frag_to_local = mat(1, 0, bounds_left, 0, -1, bounds_bottom)  # sx skx tx sky sy ty
    sx, skx, tx, sky, sy, ty = skia_concat(skia_m, frag_to_local)
    device = mat(sx, sky, skx, sy, tx, ty)  # the same map, spelled as a PDF matrix
    return mul(device, flip(page_h))


def skia_concat(a, b):
    """SkMatrix a * b, both as [sx skx tx sky sy ty] (no perspective)."""
    a0, a1, a2, a3, a4, a5 = a
    b0, b1, b2, b3, b4, b5 = b
    return [a0 * b0 + a1 * b3, a0 * b1 + a1 * b4, a0 * b2 + a1 * b5 + a2,
            a3 * b0 + a4 * b3, a3 * b1 + a4 * b4, a3 * b2 + a4 * b5 + a5]


def skia_identity():
    return [1, 0, 0, 0, 1, 0]


def skia_translate(x, y):
    return [1, 0, x, 0, 1, y]


def skia_scale(s):
    return [s, 0, 0, 0, s, 0]


def rot30():
    """A rotation about the middle of the page: the same one the C++ side applies."""
    return skia_concat(skia_concat(skia_translate(W / 2, H / 2), skia_rotate(30)),
                       skia_translate(-W / 2, -H / 2))


def skia_rotate(deg):
    # SkMatrix::RotateDeg snaps a nearly-zero sine or cosine to exactly zero
    # (SkScalarSinSnapToZero, tolerance SK_ScalarNearlyZero), so a quarter turn is exact.
    def snap(v):
        return 0.0 if abs(v) <= 1.0 / (1 << 12) else v
    c, s = snap(math.cos(math.radians(deg))), snap(math.sin(math.radians(deg)))
    return [c, -s, 0, s, c, 0]


CM_RE = re.compile(rb"(-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) cm")


def emitted_ctm(path):
    """The matrix the page's content stream has in force where it draws the form."""
    doc = pymupdf.open(path)
    content = doc[0].read_contents()
    doc.close()
    head = content[:content.index(b" Do")]
    assert b"Q" not in head, "unbalanced state before the placement: %r" % head
    mats = [[float(g) for g in m.groups()] for m in CM_RE.finditer(head)]
    assert mats, "no cm before the placement: %r" % head
    # The last cm is applied to the content first.
    total = mats[-1]
    for m in reversed(mats[:-1]):
        total = mul(total, m)
    return total


def render(path, page=0, scale=SCALE):
    doc = pymupdf.open(path)
    pix = doc[page].get_pixmap(matrix=pymupdf.Matrix(scale, scale), colorspace=pymupdf.csRGB,
                               alpha=False)
    data = pix.samples
    size = (pix.width, pix.height)
    doc.close()
    return size, data


def raster_diff(a_path, b_path, a_page=0, b_page=0, scale=SCALE):
    """(width, height, differing pixels, worst channel delta), or None on a size mismatch."""
    (aw, ah), a = render(a_path, a_page, scale)
    (bw, bh), b = render(b_path, b_page, scale)
    if (aw, ah) != (bw, bh):
        return None
    if a == b:
        return (aw, ah, 0, 0)
    diff = sum(1 for i in range(0, len(a), 3) if a[i:i+3] != b[i:i+3])
    worst = max(abs(a[i] - b[i]) for i in range(len(a)))
    return (aw, ah, diff, worst)


def compare(name, a_path, b_path, a_page=0, b_page=0, scale=SCALE):
    d = raster_diff(a_path, b_path, a_page, b_page, scale)
    if d is None:
        return check(False, "%s: raster sizes differ" % name)
    w, h, diff, worst = d
    if diff == 0:
        return check(True, "%s: %dx%d rasters identical" % (name, w, h))
    return check(False, "%s: %d/%d pixels differ, worst channel delta %d"
                 % (name, diff, w * h, worst))


# --------------------------------------------------------------------------------------------
# 6. What the fragment carries.


def fragment_streams(fragment):
    """Every stream body in the fragment, as raw bytes.

    The fragment is written by this harness, so its /Length values are known to be direct
    integers and the bodies can simply be sliced out.
    """
    streams = []
    for m in re.finditer(rb"/Length (\d+)[^>]*>>\s*stream\r?\n", fragment):
        begin = m.end()
        streams.append(fragment[begin:begin + int(m.group(1))])
    return streams


def source_page_streams(doc, pageno):
    """The image and embedded-font-program streams of a source page, as stored.

    Returns {label: raw bytes}.  These are the streams whose survival is the point of the
    feature: an image that came in as DCTDecode must leave as the same DCTDecode bytes, and a
    subsetted font program must not be rebuilt.
    """
    wanted = {}
    for image in doc[pageno].get_images(full=True):
        wanted["image %d" % image[0]] = image[0]
    for font in doc[pageno].get_fonts(full=True):
        descriptor = doc.xref_get_key(font[0], "FontDescriptor")
        candidates = [font[0]]
        if descriptor[0] == "xref":
            candidates.append(int(descriptor[1].split()[0]))
        # A composite font hides its descriptor one level down, in DescendantFonts.
        descendants = doc.xref_get_key(font[0], "DescendantFonts")
        if descendants[0] == "array":
            for m in re.finditer(r"(\d+) 0 R", descendants[1]):
                candidates.append(int(m.group(1)))
                nested = doc.xref_get_key(int(m.group(1)), "FontDescriptor")
                if nested[0] == "xref":
                    candidates.append(int(nested[1].split()[0]))
        for x in candidates:
            for m in re.finditer(r"/FontFile[23]?\s+(\d+) 0 R", doc.xref_object(x)):
                wanted["font program %s" % m.group(1)] = int(m.group(1))

    streams = {}
    for label, xref in wanted.items():
        try:
            streams[label] = doc.xref_stream_raw(xref)
        except Exception as e:  # pragma: no cover - diagnostics only
            print("    (could not read %s: %s)" % (label, e))
    return streams


# --------------------------------------------------------------------------------------------


def run_page(binary, workdir, src_path, pageno, rect):
    global W, H, FRAGMENT_PATH, PAGE
    W, H = rect.width, rect.height
    PAGE = "page %d: " % (pageno + 1)
    pagedir = os.path.join(workdir, "page%d" % (pageno + 1))
    os.makedirs(pagedir, exist_ok=True)
    FRAGMENT_PATH = os.path.join(pagedir, "fragment.bin")

    fragment = make_fragment(src_path, pageno, FRAGMENT_PATH)
    print("\n=== page %d: %g x %g pt, fragment %d bytes in %d objects"
          % (pageno + 1, W, H, len(fragment),
             len(re.findall(rb"^(\d+) 0 obj", fragment, re.M))))

    result = subprocess.run([binary, FRAGMENT_PATH, str(W), str(H), pagedir])
    check(result.returncode == 0, "the Skia program reported success")

    out = lambda n: os.path.join(pagedir, n + ".pdf")
    ref = lambda n: os.path.join(pagedir, n + "_ref.pdf")

    print("\nfidelity: the page carried through Skia against the page it came from")
    # mupdf's own page-to-form document is the fair reference: it holds exactly the fragment
    # Skia was given, drawn through a form, with no Skia involved.
    mupdf_form = FRAGMENT_PATH + ".tmp.pdf"
    compare("identity vs mupdf's own page-to-form document", out("identity"), mupdf_form)
    # Against the original page there can be a hair of difference, but it belongs to mupdf's
    # page-to-form step, not to Skia: the same difference is there before Skia sees the bytes.
    control = raster_diff(mupdf_form, src_path, b_page=pageno)
    skia = raster_diff(out("identity"), src_path, b_page=pageno)
    check(control is not None and skia is not None and skia[2] <= control[2],
          "identity vs the original page: %d differing pixels, and mupdf's own conversion "
          "already accounts for %d" % (skia[2] if skia else -1, control[2] if control else -1))

    print("\ntransforms: Skia's placement against an independently computed matrix")
    cases = [
        ("translate", 2 * W, H, skia_translate(W, 0), None, None),
        ("rot90", H, W, skia_concat(skia_translate(H, 0), skia_rotate(90)), None, None),
        ("scale2", 2 * W, 2 * H, skia_scale(2), None, None),
        ("alpha50", W, H, skia_identity(), 0.5, None),
        ("clipped", W, H, skia_identity(), None, (0, 0, W / 2, H)),
    ]
    for name, pw, ph, m, alpha, clip in cases:
        cm = placement(m, ph, 0.0, H)
        # The clip is expressed in Skia's y-down space; move it into PDF page space.
        pdf_clip = None
        if clip:
            x0, y0, x1, y1 = clip
            pdf_clip = (x0, ph - y1, x1 - x0, y1 - y0)
        write_reference(ref(name), pw, ph, cm, alpha=alpha, clip=pdf_clip)
        compare(name, out(name), ref(name))

    print("\na rotation that is not a quarter turn")
    # Skia composes matrices in float32, so the last couple of digits of an irrational matrix
    # depend on the order it multiplies in.  Comparing the matrix numerically says what the
    # raster cannot: that the placement is the one that was asked for.
    expected = placement(rot30(), H, 0.0, H)
    for which in ("rot30_canvas", "rot30_matrix"):
        got = emitted_ctm(out(which))
        worst = max(abs(a - b) for a, b in zip(got, expected))
        check(worst < 1e-4, "%s: placed with the expected matrix (worst term off by %.2g)"
              % (which, worst))
    compare("rot30 through the canvas matrix vs through drawDrawable's",
            out("rot30_canvas"), out("rot30_matrix"))

    print("\nreuse: one fragment, three pages")
    for page in (1, 2):
        compare("multipage page %d vs page 0" % page, out("multipage"), out("multipage"),
                a_page=page, b_page=0)
    with open(out("multipage"), "rb") as f:
        multipage = f.read()
    check(multipage.count(b"/Subtype /Form") + multipage.count(b"/Subtype/Form") ==
          fragment.count(b"/Subtype /Form") + fragment.count(b"/Subtype/Form"),
          "the fragment's forms appear once, not once per placement")

    print("\nthe point of the exercise")
    with open(out("identity"), "rb") as f:
        placed = f.read()

    # Nothing the fragment carried was rewritten on the way through: every stream body in the
    # fragment, whatever it holds, appears verbatim in the output.
    streams = fragment_streams(fragment)
    intact = sum(1 for s in streams if s in placed)
    check(bool(streams) and intact == len(streams),
          "all %d of the fragment's streams are byte identical in the output (%d found)"
          % (len(streams), intact))

    src_doc = pymupdf.open(src_path)
    out_doc = pymupdf.open(out("identity"))

    # ...and those bytes are still the ones the *source document* stored, so an image that
    # arrived as JPEG leaves as the same JPEG and a subsetted font is not rebuilt.
    originals = source_page_streams(src_doc, pageno)
    if originals:
        missing = [label for label, raw in originals.items() if raw not in placed]
        check(not missing, "the page's %d image/font streams survive byte for byte%s"
              % (len(originals), "" if not missing else "; missing " + ", ".join(missing)))
    else:
        print("  --   the page has no image or embedded font streams")

    src_text = src_doc[pageno].get_text().strip()
    out_text = out_doc[0].get_text().strip()
    check(bool(src_text) and src_text == out_text,
          "text is still text (%d chars): %r"
          % (len(out_text), out_text.replace("\n", " ")[:52]))
    check(len(out_doc[0].get_images()) == len(src_doc[pageno].get_images()),
          "the page's %d image(s) are still images"
          % len(src_doc[pageno].get_images()))
    src_doc.close()
    out_doc.close()


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    binary = os.path.abspath(sys.argv[1])
    workdir = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else "tmp"
    src_path = os.path.abspath(sys.argv[3]) if len(sys.argv) > 3 else DEFAULT_SOURCE
    os.makedirs(workdir, exist_ok=True)

    doc = pymupdf.open(src_path)
    rects = [page.rect for page in doc]
    doc.close()
    print("source: %s, %d page(s)" % (src_path, len(rects)))

    for pageno, rect in enumerate(rects):
        before = len(FAILURES)
        run_page(binary, workdir, src_path, pageno, rect)
        print("\npage %d: %s" % (pageno + 1,
                                 "all checks passed" if len(FAILURES) == before
                                 else "%d failure(s)" % (len(FAILURES) - before)))

    print()
    if FAILURES:
        print("%d failure(s) over %d page(s):" % (len(FAILURES), len(rects)))
        for f in FAILURES:
            print("  - " + f)
        return 1
    print("all checks passed on all %d pages" % len(rects))
    return 0


if __name__ == "__main__":
    sys.exit(main())

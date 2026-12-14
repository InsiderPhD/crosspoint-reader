#!/usr/bin/env python3
"""Generates the PDF fixtures for the PDF -> EPUB host test (test/run_pdf_to_epub_test.sh).

The fixtures are committed, so the test itself needs only a C++ compiler; rerun this (needs
reportlab and pikepdf) only to change them. Each fixture X.pdf has an X.expect file:
  +text      must appear in the book's text (tags stripped, whitespace collapsed)
  -text      must not appear
  toc:text   must appear as a table-of-contents label
  status:s   conversion must end with this status (default: ok)
"""
import os
import sys
import zlib

import pikepdf
from reportlab.lib.pagesizes import A5
from reportlab.lib.styles import getSampleStyleSheet
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import BaseDocTemplate, Frame, PageTemplate, Paragraph, PageBreak
from reportlab.pdfgen import canvas

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures")

LOREM = ("The quick brown fox jumps over the lazy dog while the reader turns another page of the "
         "converted book. Streaming conversion keeps the memory footprint small and predictable. ")


def write(name, data, expect):
    with open(os.path.join(OUT, name + ".pdf"), "wb") as f:
        f.write(data)
    with open(os.path.join(OUT, name + ".expect"), "w") as f:
        f.write("\n".join(expect) + "\n")


class BookDoc(BaseDocTemplate):
    def __init__(self, path, **kw):
        super().__init__(path, pagesize=A5, **kw)
        frame = Frame(self.leftMargin, self.bottomMargin, self.width, self.height, id="body")
        self.addPageTemplates([PageTemplate(id="p", frames=[frame], onPage=self.decorate)])
        self.headings = 0

    @staticmethod
    def decorate(canv, doc):
        canv.saveState()
        canv.setFont("Helvetica", 8)
        canv.drawCentredString(A5[0] / 2, A5[1] - 30, "The Test Book")
        canv.drawCentredString(A5[0] / 2, 25, "Page %d" % doc.page)
        canv.restoreState()

    def afterFlowable(self, flowable):
        if isinstance(flowable, Paragraph) and flowable.style.name in ("Heading1", "Heading2"):
            level = 0 if flowable.style.name == "Heading1" else 1
            key = "h%d" % self.headings
            self.headings += 1
            self.canv.bookmarkPage(key)
            self.canv.addOutlineEntry(flowable.getPlainText(), key, level=level)


def prose(path, font=None, extra=""):
    styles = getSampleStyleSheet()
    body = styles["BodyText"]
    if font:
        body.fontName = font
        styles["Heading1"].fontName = font
        styles["Heading2"].fontName = font
    story = []
    for ch in range(1, 4):
        story.append(Paragraph("Chapter %d Begins" % ch, styles["Heading1"]))
        for sec in range(1, 3):
            story.append(Paragraph("Section %d.%d" % (ch, sec), styles["Heading2"]))
            for k in range(4):
                text = ("Paragraph %d of section %d.%d opens here. " % (k + 1, ch, sec)) + LOREM * 3
                if k == 1:
                    text += extra
                text += "It ends with marker %d%d%d." % (ch, sec, k)
                story.append(Paragraph(text, body))
        story.append(PageBreak())
    BookDoc(path, title="Streaming Test", author="Test Author").build(story)


def prose_expect():
    e = ["+Paragraph 1 of section 1.1 opens here.", "+It ends with marker 323.", "+Chapter 2 Begins",
         "-Page 3", "-The Test Book", "toc:Chapter 1 Begins", "toc:Section 3.2"]
    return e


class NumberedDoc(BaseDocTemplate):
    """Page numbers only, set close to the text (about one line below or above the frame) in the
    styles books use: "— 501 —" centred, a bare number at the outer margin, or at the top."""

    def __init__(self, path, **kw):
        super().__init__(path, pagesize=A5, bottomMargin=40, topMargin=40, **kw)
        frame = Frame(self.leftMargin, self.bottomMargin, self.width, self.height, id="body",
                      topPadding=0, bottomPadding=0)
        self.addPageTemplates([PageTemplate(id="p", frames=[frame], onPage=self.decorate)])

    @staticmethod
    def decorate(canv, doc):
        n = 500 + doc.page
        canv.saveState()
        canv.setFont("Helvetica", 10)
        if doc.page % 3 == 0:
            canv.drawRightString(A5[0] - doc.rightMargin, A5[1] - 40 + 6, "%d" % n)
        elif doc.page % 2:
            canv.drawCentredString(A5[0] / 2, 40 - 9, "\u2014 %d \u2014" % n)
        else:
            canv.drawString(doc.leftMargin, 40 - 9, "%d" % n)
        canv.restoreState()


def page_numbers(path):
    body = getSampleStyleSheet()["BodyText"]
    story = [Paragraph(("Numbered paragraph %d. " % k) + LOREM * 4, body) for k in range(30)]
    NumberedDoc(path, title="Numbered").build(story)


def page_numbers_expect():
    return ["+Numbered paragraph 0.", "+Numbered paragraph 29."] + ["-%d" % n for n in range(501, 510)]


def raw_pdf(objects, trailer_extra="", root=1):
    """objects: list of bytes bodies (object i+1). Returns bytes with a correct xref."""
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = []
    for i, body in enumerate(objects):
        offsets.append(len(out))
        out += b"%d 0 obj\n" % (i + 1) + body + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    for off in offsets:
        out += b"%010d 00000 n \n" % off
    out += b"trailer\n<< /Size %d /Root %d 0 R %s >>\nstartxref\n%d\n%%%%EOF\n" % (
        len(objects) + 1, root, trailer_extra.encode(), xref)
    return bytes(out), offsets, xref


def stream(content, extra=b"", compress=False, hexencode=False):
    filt = b""
    if compress:
        content = zlib.compress(content)
        filt = b"/Filter /FlateDecode"
    elif hexencode:
        content = content.hex().encode() + b">"
        filt = b"/Filter /ASCIIHexDecode"
    return b"<< /Length %d %s %s >>\nstream\n" % (len(content), filt, extra) + content + b"\nendstream"


def page_objs(contents, fonts, extra_objects=(), resources_extra=b""):
    """Catalog 1, Pages 2, Page 3, content 4, then fonts and extras."""
    font_refs = b" ".join(b"/F%d %d 0 R" % (i + 1, 5 + i) for i in range(len(fonts)))
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents 4 0 R "
        b"/Resources << /Font << " + font_refs + b" >> " + resources_extra + b" >> >>",
        contents,
    ] + list(fonts) + list(extra_objects)
    return objs


def handmade():
    helv = (b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding << /Type /Encoding "
            b"/BaseEncoding /WinAnsiEncoding /Differences [1 /fi 2 /quotedblleft 3 /quotedblright] >> >>")
    content = (b"BT /F1 11 Tf 40 540 Td (Text with a \\001nal ligature and \\002quotes\\003.) Tj "
               b"0 -14 Td [(Ker) 30 (ned) -300 (words) -400 (spaced) -300 (apart.)] TJ "
               b"0 -14 Td (This line ends with a hyphenated conver-) Tj "
               b"0 -14 Td (sion that should be joined.) Tj "
               b"0 -40 Td (A new paragraph after a gap.) Tj ET")
    objs = page_objs(stream(content, hexencode=True), [helv])
    data, _, _ = raw_pdf(objs)
    return data


def cid_font():
    tounicode = (b"/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
                 b"1 begincodespacerange <0000> <FFFF> endcodespacerange\n"
                 b"2 beginbfrange <0001> <001A> <0061> <0030> <0039> <0030> endbfrange\n"
                 b"2 beginbfchar <0040> <0020> <0041> <00660069> endbfchar\n"
                 b"endcmap CMapName currentdict /CMap defineresource pop end end")
    font = (b"<< /Type /Font /Subtype /Type0 /BaseFont /Fake-Bold /Encoding /Identity-H "
            b"/DescendantFonts [6 0 R] /ToUnicode 7 0 R >>")
    cid = (b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Fake-Bold /CIDSystemInfo << /Registry (Adobe) "
           b"/Ordering (Identity) /Supplement 0 >> /DW 500 /W [1 [500 500] 64 [250]] >>")

    def enc(s):
        out = b""
        for ch in s:
            if ch == " ":
                out += b"\x00\x40"
            elif ch.isdigit():
                out += bytes([0, 0x30 + int(ch)])
            else:
                out += bytes([0, ord(ch) - 0x60])
        return out
    text = enc("hello cid world") + b"\x00\x41" + enc("ve 2026")
    content = b"BT /F1 12 Tf 40 540 Td <" + text.hex().encode() + b"> Tj ET"
    objs = page_objs(stream(content, compress=True), [font], [cid, stream(tounicode, compress=True)])
    data, _, _ = raw_pdf(objs)
    return data


def form_xobject():
    helv = b"<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>"
    form = stream(b"BT /F1 12 Tf 0 0 Td (Text inside a form XObject.) Tj ET",
                  extra=b"/Type /XObject /Subtype /Form /BBox [0 0 400 100] "
                        b"/Resources << /Font << /F1 5 0 R >> >>")
    content = b"BT /F1 12 Tf 40 540 Td (Text on the page.) Tj ET q 1 0 0 1 40 400 cm /X1 Do Q"
    objs = page_objs(stream(content, compress=True), [helv], [form], resources_extra=b"/XObject << /X1 6 0 R >>")
    data, _, _ = raw_pdf(objs)
    return data


def incremental():
    base = handmade()
    # Append an update that replaces the page's content stream (object 4).
    xref_pos = int(base.rsplit(b"startxref", 1)[1].split()[0])
    out = bytearray(base)
    new_off = len(out)
    out += b"4 0 obj\n" + stream(b"BT /F1 11 Tf 40 540 Td (Replaced by an incremental update.) Tj ET") + b"\nendobj\n"
    xref2 = len(out)
    out += b"xref\n4 1\n%010d 00000 n \ntrailer\n<< /Size 6 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (
        new_off, xref_pos, xref2)
    return bytes(out)


def broken_xref():
    data = bytearray(handmade())
    # Point startxref at garbage: the converter must rebuild the table by scanning.
    pos = data.rfind(b"startxref")
    tail = b"startxref\n99999\n%%EOF\n"
    return bytes(data[:pos]) + tail


def no_text():
    path = os.path.join(OUT, "_tmp.pdf")
    c = canvas.Canvas(path, pagesize=A5)
    c.rect(50, 50, 200, 200, fill=1)
    c.showPage()
    c.save()
    data = open(path, "rb").read()
    os.remove(path)
    return data


def pages_pdf(contents, fonts):
    """A raw PDF with one page per content stream. Catalog 1, Pages 2, fonts, then page/content pairs."""
    first = 3 + len(fonts)
    kids = b" ".join(b"%d 0 R" % (first + 2 * i) for i in range(len(contents)))
    font_refs = b" ".join(b"/F%d %d 0 R" % (i + 1, 3 + i) for i in range(len(fonts)))
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>",
            b"<< /Type /Pages /Kids [" + kids + b"] /Count %d >>" % len(contents)] + list(fonts)
    for i, content in enumerate(contents):
        objs.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents %d 0 R "
                    b"/Resources << /Font << " % (first + 2 * i + 1) + font_refs + b" >> >> >>")
        objs.append(stream(content, compress=True))
    data, _, _ = raw_pdf(objs)
    return data


def ligature_fillers():
    """Ligatures followed by the "filler" space some producers set underneath them: the pen goes
    back into the ligature, draws a space or two there, and comes out where the word carries on.
    Every glyph is 500 wide here, the ligatures 556 and the space 250, so the positions below can
    be checked by hand (10 pt: 5 pt a letter)."""
    widths = b" ".join(b"556" if c <= 3 else b"250" if c == 32 else b"500" for c in range(1, 123))
    font = (b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 1 /LastChar 122 /Widths [" + widths +
            b"] /Encoding << /Type /Encoding /BaseEncoding /WinAnsiEncoding /Differences [1 /fi /fl /ff] >> >>")
    content = (
        b"BT /F1 10 Tf "
        # The next show operator starts 5.56 pt inside the "fi" (which ends at 73.06) and its two
        # spaces bring the pen out 0.22 pt past it.
        b"1 0 0 1 40 540 Tm (The de\\001) Tj 1 0 0 1 67.5 540 Tm [( )-39( )-39(nite part.)] TJ "
        # The same inside one TJ array: back 5.37, a space, on 2.45.
        b"1 0 0 1 40 520 Tm [(A \\001)537( )-245(nal list.)] TJ "
        # The ligature drawn with negative character spacing, so the pen stops short of its ink
        # (which ends at 67.16); the next letter lands at 67.3.
        b"1 0 0 1 40 500 Tm (Some) Tj -0.9 Tc ( \\002) Tj 0 Tc 1 0 0 1 63 500 Tm [( )-180(ow here.)] TJ "
        # Real spaces after a ligature stay: in the string, and at the start of the next one.
        b"1 0 0 1 40 480 Tm (A sti\\003 drink.) Tj "
        b"1 0 0 1 40 460 Tm (Take o\\003) Tj ( the lid.) Tj "
        b"1 0 0 1 40 440 Tm [(Turn o\\003)-250(each lamp.)] TJ "
        # So do word spaces that start a little inside the letter before them: after a kern, and
        # under tight tracking (the next letter is then 1.3 pt past the one before the space).
        b"1 0 0 1 40 420 Tm [(Once again.)120( The end.)] TJ "
        b"1 0 0 1 40 400 Tm -0.6 Tc (Tight words here.) Tj 0 Tc "
        b"1 0 0 1 40 380 Tm -0.6 Tc (Split) Tj ( across runs.) Tj 0 Tc "
        # And a space that starts well inside a letter that is no ligature (the pen is at 82.5
        # after "IV"): a font whose widths are estimated puts the next run there by mistake.
        b"1 0 0 1 40 360 Tm (Ultima IV) Tj 1 0 0 1 80.5 360 Tm ( is here.) Tj ET")
    return pages_pdf([content], [font])


def ligature_fillers_expect():
    return ["+The definite part.", "+A final list.", "+Some flow here.", "+A stiff drink.", "+Take off the lid.",
            "+Turn off each lamp.", "+Once again. The end.", "+Tight words here.", "+Split across runs.",
            "+Ultima IV is here."]


def running_heads():
    """A book whose running headers carry the page number and sit close to the text (1.57 line
    spacings above it, in a smaller size): "2 FIELD NOTES" on left-hand pages, "Starting Out 3"
    on right-hand ones, roman numerals in the preface. Chapters open without a header, under the
    chapter's number or, for the third, under a heading that starts with the page's own number
    and must stay. A footer line repeats on every page but the first."""
    helv = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"

    def text(x, y, size, s):
        return b"/F1 %d Tf 1 0 0 1 %d %d Tm (%s) Tj " % (size, x, y, s.encode())

    def body(page, top, lines=12):
        out = b""
        for i in range(lines):
            out += text(40, top - i * 12.7, 10, "Page %d line %d of the body text runs on to fill out the measure." % (
                page, i + 1))
        return out + text(40, top - (lines - 1) * 12.7 - 17, 7, "Field Notes Press")

    def header(left, right):
        return text(40, 560, 7, left) + text(250, 560, 7, right)

    pages = []
    pages.append(b"BT " + text(60, 400, 24, "Field Notes") + text(60, 370, 10, "A fixture in three chapters") +
                 text(60, 357, 10, "for the running header rules") + b"ET")
    pages.append(b"BT " + text(40, 540, 11, "PREFACE") + body(2, 500) + b"ET")
    pages.append(b"BT " + text(40, 560, 7, "PREFACE") + text(360, 560, 7, "iii") + body(3, 540) + b"ET")
    pages.append(b"BT " + header("iv", "PREFACE") + body(4, 540) + b"ET")
    number = 0  # the printed page number
    for chapter, (title, length) in enumerate((("Starting Out", 7), ("Going On", 5), ("Closing Remarks", 4)), 1):
        for k in range(length):
            number += 1
            page = len(pages) + 1
            if k == 0 and chapter == 3:
                pages.append(b"BT " + text(40, 540, 12, "%d %s" % (number, title)) + body(page, 500) + b"ET")
            elif k == 0:
                pages.append(b"BT " + text(370, 540, 12, "%d" % chapter) + text(40, 505, 18, title) +
                             body(page, 465, lines=8) + b"ET")
            elif number % 2 == 0:
                pages.append(b"BT " + header("%d" % number, "FIELD NOTES") + body(page, 540) + b"ET")
            else:
                pages.append(b"BT " + text(40, 560, 7, title) + text(360, 560, 7, "%d" % number) + body(page, 540) +
                             b"ET")
    return pages_pdf(pages, [helv])


def running_heads_expect():
    e = ["+Field Notes", "+Page 2 line 1 of", "+Page 20 line 12 of", "+Starting Out", "+Going On",
         "+13 Closing Remarks", "-FIELD NOTES", "-Field Notes Press", "-PREFACE iii", "-iv PREFACE",
         "-Closing Remarks 15"]
    e += ["-Starting Out %d" % n for n in (3, 5, 7)] + ["-Going On %d" % n for n in (9, 11)]
    return e


def flat_tree():
    """A page tree as some producers write it for a whole book: every page in one /Kids array, here
    held in an object of its own, with a nested /Pages node in the middle. 270 pages, so the
    converter has to read the array in more than one window; MediaBox and Resources are inherited."""
    syllables = [c + v for c in "bdfgklmnprstvz" for v in "aeiou"]

    def word(i):
        return syllables[i % 70] + syllables[(i // 70) % 70] + "n"

    flat_before, nested, flat_after = 262, 3, 5
    total = flat_before + nested + flat_after
    first_page = 6  # catalog, root, kids array, font, nested node, then page/content pairs
    refs = [b"%d 0 R" % (first_page + 2 * i) for i in range(total)]
    kids = refs[:flat_before] + [b"5 0 R"] + refs[flat_before + nested:]
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>",
            b"<< /Type /Pages /Kids 3 0 R /Count %d /MediaBox [0 0 420 595] "
            b"/Resources << /Font << /F1 4 0 R >> >> >>" % total,
            b"[" + b" ".join(kids) + b"]",
            b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
            b"<< /Type /Pages /Parent 2 0 R /Kids [" + b" ".join(refs[flat_before:flat_before + nested]) +
            b"] /Count %d >>" % nested]
    for i in range(total):
        parent = 5 if flat_before <= i < flat_before + nested else 2
        objs.append(b"<< /Type /Page /Parent %d 0 R /Contents %d 0 R >>" % (parent, first_page + 2 * i + 1))
        objs.append(stream(b"BT /F1 10 Tf 40 500 Td (The %s ledger opens here.) Tj 0 -13 Td "
                           b"(Its keeper wrote of %s at length.) Tj ET" % (word(i).encode(), word(i).encode())))
    data, _, _ = raw_pdf(objs)
    return data, ["+The %s ledger opens here." % word(i) for i in (0, 255, 256, 261, 262, 264, 265, 269)]


def sparse_xref_stream():
    """A cross-reference stream as a file has after many small saves: every object number in use
    is a subsection of its own in /Index (the objects have odd numbers only), 154 of them, so the
    array is longer than the window the converter reads it through."""
    syllables = [c + v for c in "bdfgklmnprstvz" for v in "aeiou"]
    pages = 75
    bodies = {1: b"<< /Type /Catalog /Pages 3 0 R >>",
              3: b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % (7 + 4 * i) for i in range(pages)) +
                 b"] /Count %d /MediaBox [0 0 420 595] /Resources << /Font << /F1 5 0 R >> >> >>" % pages,
              5: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}
    for i in range(pages):
        word = (syllables[i % 70] + syllables[(i // 70) % 70] + "r").encode()
        bodies[7 + 4 * i] = b"<< /Type /Page /Parent 3 0 R /Contents %d 0 R >>" % (9 + 4 * i)
        bodies[9 + 4 * i] = stream(b"BT /F1 10 Tf 40 500 Td (A note on %s begins this leaf.) Tj 0 -13 Td "
                                   b"(More about %s follows below it.) Tj ET" % (word, word))
    out = bytearray(b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    offsets = {}
    for num in sorted(bodies):
        offsets[num] = len(out)
        out += b"%d 0 obj\n" % num + bodies[num] + b"\nendobj\n"
    xref_num = max(bodies) + 2
    offsets[xref_num] = len(out)
    rows = b"".join(b"\x01" + offsets[n].to_bytes(4, "big") + b"\x00\x00" for n in sorted(offsets))
    index = b" ".join(b"%d 1" % n for n in sorted(offsets))
    data = zlib.compress(rows)
    out += (b"%d 0 obj\n<< /Type /XRef /Size %d /W [1 4 2] /Index [" % (xref_num, xref_num + 1) + index +
            b"] /Root 1 0 R /Filter /FlateDecode /Length %d >>\nstream\n" % len(data) + data +
            b"\nendstream\nendobj\nstartxref\n%d\n%%%%EOF\n" % offsets[xref_num])
    return bytes(out), ["+A note on babar begins this leaf.", "+A note on lebar begins this leaf.",
                        "+More about zubar follows below it.", "+More about buber follows below it."]


def cid_widths():
    """Composite fonts with a /W array of 3000 widths: one list in the font dictionary, and an
    array object of ranges and a list. The letters (CIDs 3000-3025, A-Z) are 1000 wide, every
    other glyph 9 and the default 250, so runs placed 20 pt apart at 10 pt join into one word
    only when the widths at the far end of the array were read."""
    tounicode = (b"/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
                 b"1 begincodespacerange <0000> <FFFF> endcodespacerange\n"
                 b"1 beginbfrange <0BB8> <0BD1> <0041> endbfrange\n"
                 b"endcmap CMapName currentdict /CMap defineresource pop end end")
    info = b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >>"
    listed = b"0 [" + b"9 " * 3000 + b"1000 " * 26 + b"]"
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>",
            b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents 4 0 R "
            b"/Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> >>",
            None,
            b"<< /Type /Font /Subtype /Type0 /BaseFont /Listed /Encoding /Identity-H "
            b"/DescendantFonts [7 0 R] /ToUnicode 9 0 R >>",
            b"<< /Type /Font /Subtype /Type0 /BaseFont /Ranged /Encoding /Identity-H "
            b"/DescendantFonts [8 0 R] /ToUnicode 9 0 R >>",
            b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Listed " + info + b" /DW 250 /W [" + listed + b"] >>",
            b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Ranged " + info + b" /DW 250 /W 10 0 R >>",
            stream(tounicode, compress=True),
            b"[0 2999 9 3000 [" + b"1000 " * 13 + b"] 3013 3025 1000 4000 4010 500]"]

    def run(x, y, text):
        return b"1 0 0 1 %d %d Tm <%s> Tj " % (x, y, b"".join(b"%04X" % (3000 + ord(c) - 65) for c in text))

    objs[3] = stream(b"BT /F1 10 Tf " + run(40, 500, "AB") + run(60, 500, "CD") +  # CD starts where AB ends
                     run(40, 480, "EF") + run(65, 480, "GH") +                     # a 5 pt gap: a space
                     b"/F2 10 Tf " + run(40, 460, "IJ") + run(60, 460, "KL") +
                     run(40, 440, "MN") + run(60, 440, "XZ") + b"ET", compress=True)
    data, _, _ = raw_pdf(objs)
    return data, ["+ABCD", "+EF GH", "+IJKL", "+MNXZ", "-AB CD", "-IJ KL", "-MN XZ"]


def damaged_objects():
    """What a part-downloaded or badly repaired file looks like to the object loader. The second
    and third of four pages have cross-reference offsets into 64 KB of zero bytes, where a loader
    that skips them as whitespace reads on to the next object each time; and the outline object
    holds an array of 6000 numbers, which a parser has to stop building somewhere."""
    helv = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"

    def page(n):
        return (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents %d 0 R "
                b"/Resources << /Font << /F1 3 0 R >> >> >>" % n)

    def text(s):
        return stream(b"BT /F1 12 Tf 40 540 Td (" + s + b") Tj 0 -15 Td (and a second line under it.) Tj ET")

    objs = [b"<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>",
            b"<< /Type /Pages /Kids [5 0 R 7 0 R 9 0 R 11 0 R] /Count 4 >>",
            helv,
            b"<< /Type /Outlines /Count 0 /Junk [" + b"0 " * 6000 + b"] >>",
            page(6), text(b"The first page survives"),
            page(8), text(b"The second page is lost"),
            page(10), text(b"The third page is lost"),
            page(12), text(b"The last page survives")]
    lost = {7, 8, 9, 10}  # object numbers whose bytes the zeros replace
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = {}
    for i, body in enumerate(objs):
        if i + 1 in lost:
            continue
        offsets[i + 1] = len(out)
        out += b"%d 0 obj\n" % (i + 1) + body + b"\nendobj\n"
    hole = len(out)
    out += bytes(65536)
    for k, num in enumerate(sorted(lost)):
        offsets[num] = hole + 16 + 4000 * k
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for num in range(1, len(objs) + 1):
        out += b"%010d 00000 n \n" % offsets[num]
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    return bytes(out), ["+The first page survives", "+The last page survives", "-page is lost", "maxread:65536"]


def named_dests():
    """An outline whose entries point at named destinations, in every form they come in: a name
    tree with four leaves (values as an array, as a reference to one, as a dictionary with /D;
    one leaf's /Names in an object of its own; the last leaf out of key order, as a careless
    writer leaves it), reached through /Dest and through a GoTo action, and the PDF 1.1 /Dests
    dictionary for a destination given as a name."""
    helv = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
    titles = ["Alpha Start", "Bravo Part", "Charlie Part", "Delta Part", "Echo Part", "Foxtrot Part"]
    targets = [b"/Dest (alpha)", b"/Dest (bravo)", b"/A << /S /GoTo /D (charlie) >>", b"/Dest /delta",
               b"/Dest (echo)", b"/Dest (aardvark)"]
    first_item, last_item = 5, 4 + len(titles)
    root, first_page = last_item + 1, last_item + 9

    def page_ref(i):
        return b"%d 0 R" % (first_page + 2 * i)

    def dest(i):
        return b"[" + page_ref(i) + b" /XYZ 0 560 0]"

    def item(n, title, target):
        prev = b"/Prev %d 0 R " % (n - 1) if n > first_item else b""
        nxt = b"/Next %d 0 R " % (n + 1) if n < last_item else b""
        return b"<< /Title (" + title.encode() + b") /Parent 4 0 R " + prev + nxt + target + b" >>"

    filler = b" ".join(b"/n%03d %s" % (k, dest(0)) for k in range(40))
    objs = [b"<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R /Names << /Dests %d 0 R >> /Dests %d 0 R >>" % (
                root, root + 7),
            b"<< /Type /Pages /Kids [" + b" ".join(page_ref(i) for i in range(len(titles))) +
            b"] /Count %d >>" % len(titles),
            helv,
            b"<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count %d >>" % (first_item, last_item, len(titles))]
    objs += [item(first_item + k, title, target) for k, (title, target) in enumerate(zip(titles, targets))]
    objs += [b"<< /Kids [%d 0 R %d 0 R %d 0 R %d 0 R] >>" % (root + 1, root + 2, root + 3, root + 4),
             b"<< /Limits [(alpha) (bravo)] /Names [(alpha) " + dest(0) + b" (bravo) %d 0 R] >>" % (root + 5),
             b"<< /Limits [(charlie) (charlie)] /Names [(charlie) << /D [" + page_ref(2) + b" /Fit] >>] >>",
             b"<< /Limits [(echo) (echo)] /Names %d 0 R >>" % (root + 6),
             b"<< /Limits [(aardvark) (aardvark)] /Names [(aardvark) " + dest(5) + b"] >>",
             dest(1),
             b"[(echo) " + dest(4) + b"]",
             b"<< " + filler + b" /delta " + dest(3) + b" /zulu " + dest(0) + b" >>"]
    assert len(objs) == first_page - 1
    for i, title in enumerate(titles):
        objs.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 595] /Contents %d 0 R "
                    b"/Resources << /Font << /F1 3 0 R >> >> >>" % (first_page + 2 * i + 1))
        body = b"".join(b"0 -13 Td (Line %d under the %s heading runs on for a while.) Tj " % (k + 1, title.encode())
                        for k in range(6))
        objs.append(stream(b"BT /F1 16 Tf 40 540 Td (" + title.encode() + b") Tj /F1 10 Tf 0 -12 Td " + body + b"ET"))
    data, _, _ = raw_pdf(objs)
    return data, ["toc:" + t for t in titles] + ["+Line 6 under the Foxtrot Part heading"]


def main():
    os.makedirs(OUT, exist_ok=True)
    tmp = os.path.join(OUT, "_prose.pdf")

    prose(tmp)
    write("prose", open(tmp, "rb").read(), prose_expect())

    with pikepdf.open(tmp) as pdf:
        pdf.save(os.path.join(OUT, "_objstm.pdf"), object_stream_mode=pikepdf.ObjectStreamMode.generate,
                 compress_streams=True)
    write("prose_objstm", open(os.path.join(OUT, "_objstm.pdf"), "rb").read(), prose_expect())
    os.remove(os.path.join(OUT, "_objstm.pdf"))

    with pikepdf.open(tmp) as pdf:
        pdf.save(os.path.join(OUT, "_enc.pdf"), encryption=pikepdf.Encryption(owner="o", user="", R=4))
    write("encrypted", open(os.path.join(OUT, "_enc.pdf"), "rb").read(), ["status:encrypted"])
    os.remove(os.path.join(OUT, "_enc.pdf"))
    os.remove(tmp)

    pdfmetrics.registerFont(TTFont("DejaVu", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"))
    prose(tmp, font="DejaVu", extra="Ünïcödé café naïve — “double” ‘single’ Ελληνικά. ")
    write("truetype", open(tmp, "rb").read(),
          ["+Ünïcödé café naïve — “double” ‘single’ Ελληνικά.", "+It ends with marker 111.", "toc:Section 2.1"])
    os.remove(tmp)

    write("handmade", handmade(),
          ["+Text with a final ligature and “quotes”.", "+Kerned words spaced apart.",
           "+hyphenated conversion that should be joined.", "+A new paragraph after a gap."])
    write("cid", cid_font(), ["+hello cid worldfive 2026"])
    write("form", form_xobject(), ["+Text on the page.", "+Text inside a form XObject."])
    write("incremental", incremental(), ["+Replaced by an incremental update.", "-Kerned"])
    write("broken_xref", broken_xref(), ["+Kerned words spaced apart.", "+hyphenated conversion"])
    write("no_text", no_text(), ["status:no text"])

    page_numbers(tmp)
    write("page_numbers", open(tmp, "rb").read(), page_numbers_expect())
    os.remove(tmp)

    write("ligature_fillers", ligature_fillers(), ligature_fillers_expect())
    write("running_heads", running_heads(), running_heads_expect())
    for make in (flat_tree, sparse_xref_stream, cid_widths, damaged_objects, named_dests):
        write(make.__name__, *make())
    print("fixtures written to", OUT)


if __name__ == "__main__":
    sys.exit(main())

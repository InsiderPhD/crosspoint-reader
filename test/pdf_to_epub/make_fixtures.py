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
    print("fixtures written to", OUT)


if __name__ == "__main__":
    sys.exit(main())

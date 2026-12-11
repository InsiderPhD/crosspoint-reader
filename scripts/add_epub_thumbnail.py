#!/usr/bin/env python3
"""Embed a pre-sized device thumbnail (META-INF/thumbnail.jpg) in EPUB files.

The reader converts this small baseline JPEG for its library and Home covers
instead of decoding the book's full-size cover, which is the slow part of the
first library visit. The book's own cover is left untouched and still used for
the sleep screen. A cover sidecar (Title.jpg beside Title.epub) wins over both.

Requires Pillow:  python3 -m pip install Pillow

Usage:
  add_epub_thumbnail.py Book.epub                 # writes Book.thumb.epub beside it
  add_epub_thumbnail.py Books/ --recursive --in-place
"""

import argparse
import io
import os
import posixpath
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile

try:
    from PIL import Image, ImageOps
except ImportError:
    sys.exit("Pillow is required: python3 -m pip install Pillow")

THUMB_PATH = "META-INF/thumbnail.jpg"
# Largest thumbnail the firmware draws is 360x600 (the carousel Home theme).
DEFAULT_WIDTH = 360
DEFAULT_HEIGHT = 600

NS = {
    "c": "urn:oasis:names:tc:opendocument:xmlns:container",
    "opf": "http://www.idpf.org/2007/opf",
}


def find_cover_href(zf: zipfile.ZipFile):
    container = ET.fromstring(zf.read("META-INF/container.xml"))
    rootfile = container.find(".//c:rootfile", NS)
    if rootfile is None:
        return None
    opf_path = rootfile.get("full-path")
    opf = ET.fromstring(zf.read(opf_path))
    base = posixpath.dirname(opf_path)
    manifest = {item.get("id"): item for item in opf.iter("{%s}item" % NS["opf"])}

    def resolve(item):
        href = item.get("href") if item is not None else None
        return posixpath.normpath(posixpath.join(base, href)) if href else None

    # EPUB 3: properties="cover-image"
    for item in manifest.values():
        if "cover-image" in (item.get("properties") or "").split():
            return resolve(item)
    # EPUB 2: <meta name="cover" content="<item id>"/>
    for meta in opf.iter("{%s}meta" % NS["opf"]):
        if meta.get("name") == "cover" and meta.get("content") in manifest:
            return resolve(manifest[meta.get("content")])
    # Common fallback: an image item whose id or href says "cover".
    for item in manifest.values():
        media = item.get("media-type") or ""
        if media.startswith("image/") and "cover" in ((item.get("id") or "") + (item.get("href") or "")).lower():
            return resolve(item)
    return None


def make_thumbnail(data: bytes, width: int, height: int, quality: int) -> bytes:
    img = ImageOps.exif_transpose(Image.open(io.BytesIO(data)))
    if img.mode in ("RGBA", "LA", "P"):
        img = img.convert("RGBA")
        flat = Image.new("RGB", img.size, "white")
        flat.paste(img, mask=img.split()[-1])
        img = flat
    else:
        img = img.convert("RGB")
    img.thumbnail((width, height), Image.LANCZOS)
    out = io.BytesIO()
    # Baseline, not progressive: the device decodes progressive JPEGs at 1/8 only.
    img.save(out, "JPEG", quality=quality, optimize=True, progressive=False)
    return out.getvalue()


def process(src: str, dst: str, args) -> bool:
    with zipfile.ZipFile(src) as zf:
        cover = find_cover_href(zf)
        if not cover or cover not in zf.namelist():
            print(f"skip (no cover found): {src}")
            return False
        thumb = make_thumbnail(zf.read(cover), args.width, args.height, args.quality)

        fd, tmp = tempfile.mkstemp(suffix=".epub", dir=os.path.dirname(os.path.abspath(dst)))
        os.close(fd)
        try:
            with zipfile.ZipFile(tmp, "w") as out:
                # The mimetype entry must stay first and uncompressed.
                if "mimetype" in zf.namelist():
                    out.writestr(zipfile.ZipInfo("mimetype"), zf.read("mimetype"), zipfile.ZIP_STORED)
                for info in zf.infolist():
                    if info.filename in ("mimetype", THUMB_PATH):
                        continue
                    out.writestr(info, zf.read(info.filename), info.compress_type)
                out.writestr(THUMB_PATH, thumb, zipfile.ZIP_STORED)  # already compressed
            os.replace(tmp, dst)
        except BaseException:
            os.remove(tmp)
            raise
    print(f"ok ({len(thumb) // 1024} KB thumbnail): {dst}")
    return True


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("path", help="an EPUB file or a folder of them")
    p.add_argument("--recursive", action="store_true", help="include subfolders")
    p.add_argument("--in-place", action="store_true", help="replace each EPUB (atomically)")
    p.add_argument("--width", type=int, default=DEFAULT_WIDTH)
    p.add_argument("--height", type=int, default=DEFAULT_HEIGHT)
    p.add_argument("--quality", type=int, default=90)
    args = p.parse_args()

    if os.path.isdir(args.path):
        books = []
        for root, dirs, files in os.walk(args.path):
            books += [os.path.join(root, f) for f in files if f.lower().endswith(".epub")]
            if not args.recursive:
                break
    else:
        books = [args.path]

    done = 0
    for book in sorted(books):
        if book.endswith(".thumb.epub") and not args.in_place:
            continue
        dst = book if args.in_place else book[: -len(".epub")] + ".thumb.epub"
        try:
            done += process(book, dst, args)
        except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError) as e:
            print(f"error: {book}: {e}")
    print(f"{done} of {len(books)} books updated")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Prepare photos for Digital Photo Frame V3 and export EXIF metadata sidecars.

Usage:
  python -m pip install Pillow
  python tools/prepare_photos.py /path/to/originals /path/to/USB/Photos --geocode

Images are fitted without cropping to 1280x800 landscape, saved as baseline
JPEG (4:4:4 chroma, quality 92), with <image>.json metadata sidecars.
"""
from __future__ import annotations
import argparse
import json
import math
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any

from PIL import Image, ImageOps, ExifTags, ImageFile
ImageFile.LOAD_TRUNCATED_IMAGES = False

GPS_TAGS = ExifTags.GPSTAGS


def ratio(value: Any) -> float:
    try:
        if hasattr(value, "numerator") and hasattr(value, "denominator"):
            return float(value.numerator) / float(value.denominator or 1)
        if isinstance(value, (tuple, list)) and len(value) == 2:
            return float(value[0]) / float(value[1] or 1)
        return float(value)
    except (TypeError, ValueError, ZeroDivisionError):
        return 0.0


def dms_to_decimal(values: Any, ref: str) -> float | None:
    try:
        degrees, minutes, seconds = (ratio(v) for v in values)
        result = degrees + minutes / 60.0 + seconds / 3600.0
        if ref in ("S", "W"):
            result = -result
        return result
    except Exception:
        return None


def reverse_geocode(lat: float, lon: float) -> str | None:
    params = urllib.parse.urlencode({"latitude": lat, "longitude": lon, "localityLanguage": "en"})
    url = "https://api.bigdatacloud.net/data/reverse-geocode-client?" + params
    req = urllib.request.Request(url, headers={"User-Agent": "DigitalPhotoFrameV3/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=8) as response:
            data = json.loads(response.read().decode("utf-8"))
        locality = data.get("locality") or data.get("city") or data.get("principalSubdivision")
        region = data.get("principalSubdivision")
        country = data.get("countryName")
        parts = []
        for part in (locality, region, country):
            if part and part not in parts:
                parts.append(part)
        return ", ".join(parts) if parts else None
    except Exception as exc:
        print(f"  reverse geocoding skipped: {exc}")
        return None


def extract_metadata(image: Image.Image, do_geocode: bool) -> dict[str, Any]:
    meta: dict[str, Any] = {"location": "Location not recorded", "date_taken": "Date not available", "camera": ""}
    try:
        exif = image.getexif()
        exif_ifd = exif.get_ifd(ExifTags.IFD.Exif)
        gps_ifd = exif.get_ifd(ExifTags.IFD.GPSInfo)
        date = exif_ifd.get(36867) or exif.get(306)  # DateTimeOriginal / DateTime
        make = exif.get(271, "")
        model = exif.get(272, "")
        if date:
            meta["date_taken"] = str(date)
        camera_parts = [str(v) for v in (make, model) if v]
        if camera_parts:
            meta["camera"] = " ".join(camera_parts)
        if gps_ifd:
            gps = {GPS_TAGS.get(k, k): v for k, v in gps_ifd.items()}
            lat = dms_to_decimal(gps.get("GPSLatitude"), str(gps.get("GPSLatitudeRef", "N")))
            lon = dms_to_decimal(gps.get("GPSLongitude"), str(gps.get("GPSLongitudeRef", "E")))
            if lat is not None and lon is not None:
                meta["latitude"] = round(lat, 7)
                meta["longitude"] = round(lon, 7)
                meta["location"] = f"GPS {lat:.5f}, {lon:.5f}"
                if do_geocode:
                    place = reverse_geocode(lat, lon)
                    if place:
                        meta["location"] = place
    except Exception as exc:
        print(f"  EXIF metadata could not be read: {exc}")
    return meta


def prepare_one(src: Path, dst: Path, geocode: bool) -> bool:
    try:
        with Image.open(src) as source:
            image = ImageOps.exif_transpose(source).convert("RGB")
            metadata = extract_metadata(source, geocode)
            # Preserve the whole photograph: no crop. Letterbox with a near-black background.
            image.thumbnail((1280, 800), Image.Resampling.LANCZOS)
            canvas = Image.new("RGB", (1280, 800), (8, 10, 14))
            x = (1280 - image.width) // 2
            y = (800 - image.height) // 2
            canvas.paste(image, (x, y))
            dst.parent.mkdir(parents=True, exist_ok=True)
            canvas.save(dst, "JPEG", quality=92, subsampling=0, optimize=True, progressive=False)
            metadata["source_filename"] = src.name
            metadata["output_filename"] = dst.name
            metadata["resolution"] = "1280x800"
            dst.with_suffix(".json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2), encoding="utf-8")
            return True
    except Exception as exc:
        print(f"SKIP {src}: {exc}")
        return False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Folder containing original photos")
    parser.add_argument("destination", type=Path, help="Destination Photos folder on USB drive")
    parser.add_argument("--geocode", action="store_true", help="Resolve EXIF GPS to a locality using a public reverse-geocoding service")
    args = parser.parse_args()
    if not args.source.is_dir():
        parser.error(f"Source folder does not exist: {args.source}")
    candidates = [p for p in args.source.rglob("*") if p.is_file() and p.suffix.lower() in {".jpg", ".jpeg", ".png", ".tif", ".tiff", ".webp"}]
    if not candidates:
        print("No supported image files found.")
        return 1
    ok = 0
    for src in candidates:
        # Preserve the source directory tree to avoid collisions when two
        # folders contain photos with identical filenames.
        relative = src.relative_to(args.source).with_suffix(".jpg")
        dst = args.destination / relative
        if prepare_one(src, dst, args.geocode):
            ok += 1
            print(f"OK {src.name} -> {dst.name}")
    print(f"Prepared {ok}/{len(candidates)} photographs in {args.destination}")
    return 0 if ok else 1

if __name__ == "__main__":
    raise SystemExit(main())

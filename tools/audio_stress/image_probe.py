from __future__ import annotations

import struct

from .models import ArtworkMetrics


def _normalize_mime(mime: str) -> str:
    m = mime.strip().lower()
    if m in ("image/png", "image/x-png", "png"):
        return "png"
    if m in ("image/jpeg", "image/jpg", "image/pjpeg", "jpeg", "jpg"):
        return "jpeg"
    if not m:
        return ""
    return "other"


def probe_image_from_fp(
    fp,
    offset: int,
    total_bytes: int,
    declared_mime: str = "",
    picture_type: int = 3,
    from_flac: bool = False,
) -> ArtworkMetrics:
    """Seek-based header probe supporting large EXIF/ICC/XMP JPEG segments in O(1) RAM."""
    if total_bytes <= 0:
        return ArtworkMetrics(present=False, declared_mime=declared_mime, picture_type=picture_type)

    fp.seek(offset)
    head = fp.read(min(total_bytes, 32))
    if len(head) >= 8 and head[:8] == b"\x89PNG\r\n\x1a\n":
        return probe_image(head, declared_mime=declared_mime, total_bytes=total_bytes, picture_type=picture_type, from_flac=from_flac)

    if len(head) >= 4 and head[0] == 0xFF and head[1] == 0xD8:
        m = ArtworkMetrics(
            present=True,
            format="jpeg",
            bytes=total_bytes,
            declared_mime=declared_mime,
            picture_type=picture_type,
        )
        if from_flac and declared_mime not in ("image/png", "image/jpeg"):
            m.flac_mime_non_canonical = True

        end = offset + total_bytes
        pos = offset + 2
        fp.seek(pos)
        for _ in range(512):
            if pos + 2 > end:
                break
            b = fp.read(1)
            if not b or b[0] != 0xFF:
                break
            pos += 1
            while pos < end:
                b = fp.read(1)
                if not b:
                    pos = end
                    break
                pos += 1
                if b[0] != 0xFF:
                    marker = b[0]
                    break
            else:
                break
            if marker == 0x01 or 0xD0 <= marker <= 0xD8:
                continue
            if marker in (0xD9, 0xDA) or pos + 2 > end:
                break
            len_bytes = fp.read(2)
            if len(len_bytes) < 2:
                break
            length = (len_bytes[0] << 8) | len_bytes[1]
            if length < 2 or pos + length > end:
                break
            if marker in (0xC0, 0xC2):
                if marker == 0xC2:
                    m.progressive = True
                if length >= 8:
                    sof = fp.read(6)
                    if len(sof) == 6:
                        m.bit_depth = sof[0]
                        m.height = (sof[1] << 8) | sof[2]
                        m.width = (sof[3] << 8) | sof[4]
                        m.valid_header = (m.progressive or m.bit_depth == 8) and m.width > 0 and m.height > 0
                break
            pos += length
            fp.seek(pos)

        norm_mime = _normalize_mime(declared_mime)
        if norm_mime and norm_mime != "jpeg":
            m.mime_mismatch = True
        return m

    return probe_image(head, declared_mime=declared_mime, total_bytes=total_bytes, picture_type=picture_type, from_flac=from_flac)


def probe_image(
    data: bytes,
    declared_mime: str = "",
    total_bytes: int | None = None,
    picture_type: int = 3,
    from_flac: bool = False,
) -> ArtworkMetrics:
    size = len(data) if total_bytes is None else total_bytes
    m = ArtworkMetrics(
        present=size > 0,
        bytes=size,
        declared_mime=declared_mime,
        picture_type=picture_type,
    )
    if from_flac and declared_mime not in ("image/png", "image/jpeg"):
        m.flac_mime_non_canonical = True

    if len(data) >= 8 and data[:8] == b"\x89PNG\r\n\x1a\n":
        m.format = "png"
        if len(data) >= 29 and data[12:16] == b"IHDR":
            width, height = struct.unpack(">II", data[16:24])
            m.width = width
            m.height = height
            m.bit_depth = data[24]
            m.valid_header = width > 0 and height > 0
    elif len(data) >= 4 and data[0] == 0xFF and data[1] == 0xD8:
        m.format = "jpeg"
        pos = 2
        n = len(data)
        while pos + 2 <= n:
            if data[pos] != 0xFF:
                break
            while pos < n and data[pos] == 0xFF:
                pos += 1
            if pos >= n:
                break
            marker = data[pos]
            pos += 1
            if marker == 0x01 or 0xD0 <= marker <= 0xD8:
                continue
            if marker in (0xD9, 0xDA) or pos + 2 > n:
                break
            length = (data[pos] << 8) | data[pos + 1]
            if length < 2 or pos + length > n:
                break
            if marker == 0xC2:
                m.progressive = True
                if length >= 8:
                    m.bit_depth = data[pos + 2]
                    m.height = (data[pos + 3] << 8) | data[pos + 4]
                    m.width = (data[pos + 5] << 8) | data[pos + 6]
                    m.valid_header = m.width > 0 and m.height > 0
                break
            if marker == 0xC0:
                if length >= 8:
                    m.bit_depth = data[pos + 2]
                    m.height = (data[pos + 3] << 8) | data[pos + 4]
                    m.width = (data[pos + 5] << 8) | data[pos + 6]
                    m.valid_header = m.bit_depth == 8 and m.width > 0 and m.height > 0
                break
            pos += length
    elif size > 0:
        m.format = "unknown"

    norm_mime = _normalize_mime(declared_mime)
    if norm_mime and m.format in ("png", "jpeg") and norm_mime != m.format:
        m.mime_mismatch = True

    return m

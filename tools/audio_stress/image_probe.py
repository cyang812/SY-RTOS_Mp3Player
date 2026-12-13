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

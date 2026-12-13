from __future__ import annotations

import re
from pathlib import Path

from .models import LyricsMetrics

_TS_RE = re.compile(r"\[(\d+):([0-5]\d)(?:\.(\d{1,3}))?\]")


def has_cjk_chars(text: str) -> bool:
    for ch in text:
        cp = ord(ch)
        if (
            0x4E00 <= cp <= 0x9FFF
            or 0x3400 <= cp <= 0x4DBF
            or 0x3000 <= cp <= 0x30FF
            or 0xAC00 <= cp <= 0xD7AF
            or 0xFF00 <= cp <= 0xFFEF
        ):
            return True
    return False


def probe_lyrics_bytes(
    raw: bytes,
    source: str = "sidecar",
    encoding_hint: str = "utf8",
    sidecar_path: str = "",
) -> LyricsMetrics:
    m = LyricsMetrics(
        has_sidecar=(source == "sidecar"),
        has_embedded=(source == "embedded"),
        sidecar_path=sidecar_path,
        bytes=len(raw),
        has_utf16_or_dli=(encoding_hint in ("utf16", "utf16-bom", "dli")),
    )
    if not raw:
        return m

    try:
        text = raw.decode("utf-8")
        m.valid_utf8 = True
    except UnicodeDecodeError:
        m.valid_utf8 = False
        text = raw.decode("utf-8", errors="replace")

    if text.startswith("\ufeff"):
        text = text[1:]

    m.has_cjk = has_cjk_chars(text)
    raw_lines = raw.split(b"\n")
    for raw_line in raw_lines:
        if raw_line.endswith(b"\r"):
            raw_line = raw_line[:-1]
        if len(raw_line) > m.max_line_bytes:
            m.max_line_bytes = len(raw_line)

    for line in text.splitlines():
        s = line.strip()
        if not s:
            continue
        m.lines += 1
        if s.lower().startswith("[offset:") and s.endswith("]"):
            continue
        pos = 0
        ts_count = 0
        while pos < len(s) and s[pos] == "[":
            match = _TS_RE.match(s, pos)
            if not match:
                break
            ts_count += 1
            pos = match.end()
        if ts_count > 0:
            m.expanded_entries += ts_count
            if ts_count > 1:
                m.multi_timestamp_lines += 1
            if ts_count > m.max_timestamps_per_line:
                m.max_timestamps_per_line = ts_count

    return m


def probe_sidecar_lrc(audio_path: Path) -> LyricsMetrics | None:
    lrc_path = audio_path.with_suffix(".lrc")
    if not lrc_path.is_file():
        return None
    try:
        raw = lrc_path.read_bytes()
    except OSError:
        return LyricsMetrics(has_sidecar=True, sidecar_path=str(lrc_path), valid_utf8=False)
    return probe_lyrics_bytes(raw, source="sidecar", sidecar_path=str(lrc_path))


def merge_lyrics(
    sidecar: LyricsMetrics | None,
    embedded: LyricsMetrics | None,
) -> LyricsMetrics:
    if sidecar is None and embedded is None:
        return LyricsMetrics()
    if sidecar is None:
        assert embedded is not None
        return embedded
    if embedded is None:
        return sidecar

    # Sidecar takes precedence in firmware (track_metadata.c), while preserving combined stress visibility.
    primary = sidecar if (sidecar.bytes > 0) else embedded
    return LyricsMetrics(
        has_sidecar=sidecar.has_sidecar or embedded.has_sidecar,
        has_embedded=sidecar.has_embedded or embedded.has_embedded,
        sidecar_path=sidecar.sidecar_path or embedded.sidecar_path,
        bytes=max(sidecar.bytes, embedded.bytes),
        lines=max(sidecar.lines, embedded.lines),
        expanded_entries=max(sidecar.expanded_entries, embedded.expanded_entries),
        multi_timestamp_lines=max(sidecar.multi_timestamp_lines, embedded.multi_timestamp_lines),
        max_timestamps_per_line=max(sidecar.max_timestamps_per_line, embedded.max_timestamps_per_line),
        max_line_bytes=max(sidecar.max_line_bytes, embedded.max_line_bytes),
        valid_utf8=primary.valid_utf8,
        has_cjk=sidecar.has_cjk or embedded.has_cjk,
        has_utf16_or_dli=sidecar.has_utf16_or_dli or embedded.has_utf16_or_dli,
        has_text_tags_cjk=sidecar.has_text_tags_cjk or embedded.has_text_tags_cjk,
    )

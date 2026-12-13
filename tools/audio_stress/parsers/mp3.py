from __future__ import annotations

import struct
from pathlib import Path

from ..image_probe import probe_image_from_fp
from ..lyrics_probe import has_cjk_chars, merge_lyrics, probe_lyrics_bytes, probe_sidecar_lrc
from ..models import ArtworkMetrics, AudioMetrics, EdgeMetrics, LyricsMetrics, TrackReport

_MPEG1_L3_KBPS = (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0)
_MPEG2_L3_KBPS = (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0)
_MPEG_SR = {
    3: (44100, 48000, 32000),  # MPEG-1
    2: (22050, 24000, 16000),  # MPEG-2
    0: (11025, 12000, 8000),   # MPEG-2.5
}


def _read_syncsafe(b: bytes) -> int | None:
    if len(b) < 4 or (b[0] | b[1] | b[2] | b[3]) & 0x80:
        return None
    return (b[0] << 21) | (b[1] << 14) | (b[2] << 7) | b[3]


def _decode_id3_text(payload: bytes) -> tuple[str, str]:
    if len(payload) <= 1:
        return "", "utf8"
    enc = payload[0]
    body = payload[1:]
    if enc == 0:
        return body.split(b"\x00", 1)[0].decode("latin1", errors="replace").strip(), "latin1"
    if enc == 1:
        return body.decode("utf-16", errors="replace").replace("\x00", " ").strip(), "utf16-bom"
    if enc == 2:
        return body.decode("utf-16-be", errors="replace").replace("\x00", " ").strip(), "utf16"
    if enc == 3:
        return body.split(b"\x00", 1)[0].decode("utf-8", errors="replace").strip(), "utf8"
    return "", "utf8"


def parse_id3v2_region(
    fp,
    base_offset: int,
    limit_bytes: int,
    report: TrackReport,
) -> tuple[int, LyricsMetrics | None]:
    """Parse ID3v2 at base_offset. Returns (tag_bytes_consumed, embedded_lyrics_or_None)."""
    fp.seek(base_offset)
    hdr = fp.read(min(10, limit_bytes))
    if len(hdr) < 10 or hdr[:3] != b"ID3":
        return 0, None

    ver = hdr[3]
    flags = hdr[5]
    report.edge.id3_version = ver
    if (flags & 0xC0) != 0:
        report.edge.id3_unsync_or_ext = True

    body_len = _read_syncsafe(hdr[6:10])
    if body_len is None:
        return 0, None
    footer_len = 10 if (ver == 4 and (flags & 0x10)) else 0
    tag_total = min(limit_bytes, 10 + body_len + footer_len)

    if ver not in (3, 4) or (flags & 0xC0) != 0:
        return tag_total, None

    pos = base_offset + 10
    end = base_offset + tag_total - footer_len
    emb_lyrics: LyricsMetrics | None = None

    while pos + 10 <= end:
        fp.seek(pos)
        fhdr = fp.read(10)
        if len(fhdr) < 10 or fhdr[0] == 0:
            break
        fid = fhdr[:4]
        if ver == 4:
            flen = _read_syncsafe(fhdr[4:8])
            if flen is None:
                break
        else:
            flen = struct.unpack(">I", fhdr[4:8])[0]
        pos += 10
        if flen == 0 or flen > end - pos:
            break

        payload_off = pos
        payload_len = flen
        dli_used = False
        if ver == 4 and (fhdr[9] & 0x01):
            if flen <= 4:
                pos += flen
                continue
            fp.seek(pos)
            if _read_syncsafe(fp.read(4)) is None:
                pos += flen
                continue
            payload_off += 4
            payload_len -= 4
            dli_used = True
            report.edge.id3_dli_used = True

        if fid == b"APIC":
            art = _parse_apic_from_fp(fp, payload_off, payload_len)
            if art is not None and (
                not report.artwork.present or (art.picture_type == 3 and report.artwork.picture_type != 3)
            ):
                report.artwork = art
        elif fid in (b"TIT2", b"TPE1", b"TALB"):
            fp.seek(payload_off)
            text, _ = _decode_id3_text(fp.read(min(payload_len, 512)))
            if fid == b"TIT2" and not report.title:
                report.title = text
            elif fid == b"TPE1" and not report.artist:
                report.artist = text
            elif fid == b"TALB" and not report.album:
                report.album = text
        elif fid == b"USLT" and emb_lyrics is None:
            fp.seek(payload_off)
            raw = fp.read(min(payload_len, 131072))
            emb_lyrics = _parse_uslt_payload(raw, dli_used)

        pos += flen

    return tag_total, emb_lyrics


def _parse_apic_from_fp(fp, payload_off: int, total_payload: int) -> ArtworkMetrics | None:
    fp.seek(payload_off)
    prefix = fp.read(min(total_payload, 512))
    if len(prefix) < 4:
        return None
    enc = prefix[0]
    p = 1
    while p < len(prefix) and prefix[p] != 0:
        p += 1
    if p + 2 >= len(prefix):
        return None
    mime = prefix[1:p].decode("latin1", errors="ignore")
    p += 1
    pic_type = prefix[p]
    p += 1
    if enc in (0, 3):
        while p < len(prefix) and prefix[p] != 0:
            p += 1
        p += 1
    else:
        while p + 1 < len(prefix) and (prefix[p] != 0 or prefix[p + 1] != 0):
            p += 2
        p += 2
    if p >= total_payload or p > len(prefix):
        return None
    return probe_image_from_fp(fp, payload_off + p, total_payload - p, declared_mime=mime, picture_type=pic_type)


def _parse_uslt_payload(raw: bytes, dli_used: bool) -> LyricsMetrics | None:
    if len(raw) < 5:
        return None
    enc = raw[0]
    p = 4
    if enc in (0, 3):
        while p < len(raw) and raw[p] != 0:
            p += 1
        p += 1
    else:
        while p + 1 < len(raw) and (raw[p] != 0 or raw[p + 1] != 0):
            p += 2
        p += 2
    if p >= len(raw):
        return None
    body = raw[p:]
    hint = "dli" if dli_used else "utf8"
    if enc == 1:
        text = body.decode("utf-16", errors="replace")
        hint = "utf16-bom"
        utf8_bytes = text.encode("utf-8")
    elif enc == 2:
        text = body.decode("utf-16-be", errors="replace")
        hint = "utf16"
        utf8_bytes = text.encode("utf-8")
    elif enc == 0:
        utf8_bytes = body.decode("latin1", errors="replace").encode("utf-8")
    else:
        utf8_bytes = body
    return probe_lyrics_bytes(utf8_bytes, source="embedded", encoding_hint=hint)


def parse_apev2_footer(
    fp,
    file_size: int,
    report: TrackReport,
) -> tuple[int, LyricsMetrics | None]:
    """Strip trailing ID3v1/TAG+/APEv2 and parse APEv2 metadata. Returns (audio_end_offset, embedded_lyrics)."""
    end = file_size
    emb_lyrics: LyricsMetrics | None = None

    for _ in range(4):
        prev = end
        if end >= 128:
            fp.seek(end - 128)
            if fp.read(3) == b"TAG":
                end -= 128
                if end >= 227:
                    fp.seek(end - 227)
                    if fp.read(4) == b"TAG+":
                        end -= 227
        if end >= 32:
            fp.seek(end - 32)
            footer = fp.read(32)
            if footer[:8] == b"APETAGEX":
                ver, tag_size, item_count, flags = struct.unpack("<IIII", footer[8:24])
                if ver in (1000, 2000) and 32 <= tag_size <= end:
                    items_start = end - tag_size
                    has_header = (flags & 0x80000000) != 0
                    emb_lyrics = _parse_apev2_items(fp, items_start, end - 32, item_count, report) or emb_lyrics
                    end = items_start - (32 if (has_header and items_start >= 32) else 0)
        if end == prev:
            break

    return end, emb_lyrics


def _parse_apev2_items(fp, cur: int, footer_pos: int, item_count: int, report: TrackReport) -> LyricsMetrics | None:
    emb_lyrics: LyricsMetrics | None = None
    for _ in range(min(item_count, 256)):
        if cur + 9 > footer_pos:
            break
        fp.seek(cur)
        ihdr = fp.read(8)
        val_len, flags = struct.unpack("<II", ihdr)
        item_type = (flags >> 1) & 3
        cur += 8
        key_buf = fp.read(min(256, footer_pos - cur))
        nul = key_buf.find(b"\x00")
        if nul < 0:
            break
        key = key_buf[:nul].decode("latin1", errors="ignore").lower()
        val_pos = cur + nul + 1
        if val_len > footer_pos - val_pos:
            break
        if item_type == 0:
            if key in ("title", "artist", "album"):
                fp.seek(val_pos)
                val = fp.read(min(val_len, 512)).split(b"\x00", 1)[0].decode("utf-8", errors="replace").strip()
                if key == "title" and not report.title:
                    report.title = val
                elif key == "artist" and not report.artist:
                    report.artist = val
                elif key == "album" and not report.album:
                    report.album = val
            elif key in ("lyrics", "unsynced lyrics") and emb_lyrics is None:
                fp.seek(val_pos)
                emb_lyrics = probe_lyrics_bytes(fp.read(min(val_len, 131072)), source="embedded")
        elif item_type == 1 and key in ("cover art (front)", "cover art (other)", "cover art"):
            fp.seek(val_pos)
            head = fp.read(min(val_len, 256))
            fn_nul = head.find(b"\x00")
            if 0 <= fn_nul < len(head) and fn_nul + 1 < val_len:
                pic_type = 3 if key == "cover art (front)" else 0
                art = probe_image_from_fp(fp, val_pos + fn_nul + 1, val_len - (fn_nul + 1), picture_type=pic_type)
                if not report.artwork.present or (pic_type == 3 and report.artwork.picture_type != 3):
                    report.artwork = art
        cur = val_pos + val_len
    return emb_lyrics


def _parse_mpeg_frame_hdr(b: bytes | memoryview, pos: int) -> tuple[int, int, int, int, int] | None:
    """Return (frame_len, kbps, sample_rate, channels, samples_per_frame) or None."""
    if pos + 4 > len(b):
        return None
    b0, b1, b2, b3 = b[pos], b[pos + 1], b[pos + 2], b[pos + 3]
    if b0 != 0xFF or (b1 & 0xE0) != 0xE0:
        return None
    ver = (b1 >> 3) & 0x03
    layer = (b1 >> 1) & 0x03
    br_idx = (b2 >> 4) & 0x0F
    sr_idx = (b2 >> 2) & 0x03
    pad = (b2 >> 1) & 0x01
    mode = (b3 >> 6) & 0x03
    if ver == 1 or layer != 1 or br_idx in (0, 15) or sr_idx == 3:
        return None
    sr = _MPEG_SR[ver][sr_idx]
    kbps = _MPEG1_L3_KBPS[br_idx] if ver == 3 else _MPEG2_L3_KBPS[br_idx]
    if kbps == 0:
        return None
    spf = 1152 if ver == 3 else 576
    coef = 144 if ver == 3 else 72
    frame_len = (coef * kbps * 1000) // sr + pad
    if frame_len < 24:
        return None
    ch = 1 if mode == 3 else 2
    return frame_len, kbps, sr, ch, spf


def parse_mp3_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="mp3")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 24:
        report.parse_error = "truncated_mp3"
        return report

    sidecar = probe_sidecar_lrc(path)
    try:
        with path.open("rb") as fp:
            id3_len, emb_id3 = parse_id3v2_region(fp, 0, file_size, report)
            audio_end, emb_ape = parse_apev2_footer(fp, file_size, report)
            report.lyrics = merge_lyrics(sidecar, emb_id3 or emb_ape)
            report.edge.leading_metadata_bytes = id3_len

            # Find first valid MPEG-1/2/2.5 Layer III frame (confirm 2nd frame sync if room)
            search_len = min(max(0, audio_end - id3_len), 16384)
            fp.seek(id3_len)
            probe = fp.read(search_len)
            first_pos = -1
            first_hdr = None
            for i in range(max(0, len(probe) - 4)):
                if probe[i] != 0xFF:
                    continue
                parsed = _parse_mpeg_frame_hdr(probe, i)
                if parsed is None:
                    continue
                flen, _kbps, sr, ch, _spf = parsed
                if i + flen + 4 <= len(probe):
                    nxt = _parse_mpeg_frame_hdr(probe, i + flen)
                    if nxt is None or nxt[2] != sr:
                        continue
                first_pos = id3_len + i
                first_hdr = parsed
                break

            if first_hdr is None:
                report.parse_error = "no_mp3_sync"
                return report

            flen, kbps, sr, ch, spf = first_hdr
            report.audio.container = "mp3"
            report.audio.codec = "mp3"
            report.audio.sample_rate = sr
            report.audio.channels = ch
            report.audio.bits_per_sample = 16
            report.audio.atomic_decode_block_samples = 1152
            report.audio.container_frame_samples = spf
            report.audio.atomic_frame_bytes = flen
            report.audio.max_frame_bytes = flen
            report.audio.audio_data_offset = first_pos
            report.audio.audio_data_end = audio_end

            # Inspect Xing / Info / VBRI header inside first frame
            fp.seek(first_pos)
            f0 = fp.read(min(flen, 256))
            is_mpeg1 = ((f0[1] >> 3) & 3) == 3 if len(f0) >= 2 else True
            side_off = 4 + (32 if (is_mpeg1 and ch == 2) else (17 if (is_mpeg1 or ch == 2) else 9))
            xing_frames = 0
            xing_bytes = 0
            has_vbr_hdr = False
            if side_off + 8 <= len(f0) and f0[side_off : side_off + 4] in (b"Xing", b"Info"):
                tag_id = f0[side_off : side_off + 4]
                xflags = struct.unpack_from(">I", f0, side_off + 4)[0]
                cur = side_off + 8
                if (xflags & 1) and cur + 4 <= len(f0):
                    xing_frames = struct.unpack_from(">I", f0, cur)[0]
                    cur += 4
                if (xflags & 2) and cur + 4 <= len(f0):
                    xing_bytes = struct.unpack_from(">I", f0, cur)[0]
                has_vbr_hdr = True
                report.audio.is_vbr = (tag_id == b"Xing")
                report.edge.has_seek_index = True
            elif len(f0) >= 46 and f0[36:40] == b"VBRI":
                xing_bytes = struct.unpack_from(">I", f0, 46)[0] if len(f0) >= 50 else 0
                xing_frames = struct.unpack_from(">I", f0, 50)[0] if len(f0) >= 54 else 0
                has_vbr_hdr = True
                report.audio.is_vbr = True
                report.edge.has_seek_index = True

            audio_bytes = max(0, audio_end - first_pos)
            if xing_frames > 0:
                total_samples = xing_frames * spf
                report.audio.total_samples = total_samples
                report.audio.duration_ms = int(total_samples * 1000 // sr)
                eff_bytes = xing_bytes if (0 < xing_bytes <= audio_bytes) else audio_bytes
                report.audio.avg_bps = int(eff_bytes * 8000 // max(1, report.audio.duration_ms))
            else:
                report.audio.avg_bps = kbps * 1000
                report.audio.duration_ms = int(audio_bytes * 8000 // max(1, report.audio.avg_bps))
                if not has_vbr_hdr:
                    # Peek a few frames to detect unindexed VBR in Stage 1
                    fp.seek(first_pos)
                    sample_buf = fp.read(min(audio_bytes, 16384))
                    pos = 0
                    rates_seen = set()
                    while pos + 4 <= len(sample_buf) and len(rates_seen) < 2:
                        fh = _parse_mpeg_frame_hdr(sample_buf, pos)
                        if fh is None:
                            break
                        rates_seen.add(fh[1])
                        pos += fh[0]
                    if len(rates_seen) > 1:
                        report.audio.is_vbr = True
                        report.edge.has_seek_index = False

            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def scan_mp3_stage2(report: TrackReport) -> TrackReport:
    if report.parse_error or report.audio.sample_rate <= 0:
        return report
    start_off = report.audio.audio_data_offset
    audio_end = report.audio.audio_data_end or report.file_size
    if start_off >= audio_end:
        report.stage2_done = True
        return report

    sr = report.audio.sample_rate
    try:
        with report.path.open("rb") as fp:
            fp.seek(start_off)
            buf = fp.read(audio_end - start_off)
            mv = memoryview(buf)
            pos = 0
            n = len(buf)
            samples = 0
            peak_bps = 0
            peak_ms = 0
            max_fb = report.audio.max_frame_bytes
            rates_seen: set[int] = set()
            valid_end = 0

            while pos + 4 <= n:
                fh = _parse_mpeg_frame_hdr(mv, pos)
                if fh is None or pos + fh[0] > n:
                    break
                flen, kbps, fsr, _fch, spf = fh
                if fsr != sr:
                    break
                rates_seen.add(kbps)
                bps = kbps * 1000
                if bps > peak_bps:
                    peak_bps = bps
                    peak_ms = int(samples * 1000 // sr)
                if flen > max_fb:
                    max_fb = flen
                pos += flen
                valid_end = pos
                samples += spf

            if len(rates_seen) > 1:
                report.audio.is_vbr = True
            if valid_end > 0 and valid_end < n:
                report.edge.trailing_bytes = n - valid_end
            if samples > 0:
                report.audio.duration_ms = int(samples * 1000 // sr)
                report.audio.avg_bps = int(valid_end * 8000 // max(1, report.audio.duration_ms))
            report.audio.max_frame_bytes = max_fb
            report.audio.atomic_frame_bytes = max_fb
            report.audio.peak_bps = max(peak_bps, report.audio.avg_bps)
            report.audio.peak_at_ms = peak_ms
            report.stage2_done = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report

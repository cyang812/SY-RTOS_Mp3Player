from __future__ import annotations

import struct
from pathlib import Path

from ..image_probe import probe_image_from_fp
from ..lyrics_probe import has_cjk_chars, probe_sidecar_lrc
from ..models import ArtworkMetrics, AudioMetrics, EdgeMetrics, LyricsMetrics, TrackReport

_CRC8_TABLE = [0] * 256
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = ((_c << 1) ^ 0x07) & 0xFF if (_c & 0x80) else (_c << 1) & 0xFF
    _CRC8_TABLE[_i] = _c

_CRC16_TABLE = [0] * 256
for _i in range(256):
    _c = _i << 8
    for _ in range(8):
        _c = ((_c << 1) ^ 0x8005) & 0xFFFF if (_c & 0x8000) else (_c << 1) & 0xFFFF
    _CRC16_TABLE[_i] = _c

_SR_CODE_TABLE = {
    1: 88200,
    2: 176400,
    3: 192000,
    4: 8000,
    5: 16000,
    6: 22050,
    7: 24000,
    8: 32000,
    9: 44100,
    10: 48000,
    11: 96000,
}

_SS_CODE_TABLE = {1: 8, 2: 12, 4: 16, 5: 20, 6: 24}


def _crc8(data: bytes | memoryview) -> int:
    crc = 0
    tbl = _CRC8_TABLE
    for b in data:
        crc = tbl[crc ^ b]
    return crc


def _crc16(data: bytes | memoryview) -> int:
    crc = 0
    tbl = _CRC16_TABLE
    for b in data:
        crc = ((crc << 8) ^ tbl[((crc >> 8) ^ b) & 0xFF]) & 0xFFFF
    return crc


def _read_flac_utf8(buf: memoryview, pos: int, allow_seven: bool) -> tuple[int, int] | None:
    if pos >= len(buf):
        return None
    first = buf[pos]
    pos += 1
    if (first & 0x80) == 0:
        return first, pos
    if (first & 0xE0) == 0xC0:
        extra, val = 1, first & 0x1F
    elif (first & 0xF0) == 0xE0:
        extra, val = 2, first & 0x0F
    elif (first & 0xF8) == 0xF0:
        extra, val = 3, first & 0x07
    elif (first & 0xFC) == 0xF8:
        extra, val = 4, first & 0x03
    elif (first & 0xFE) == 0xFC:
        extra, val = 5, first & 0x01
    elif allow_seven and first == 0xFE:
        extra, val = 6, 0
    else:
        return None
    if pos + extra > len(buf):
        return None
    for i in range(extra):
        c = buf[pos + i]
        if (c & 0xC0) != 0x80:
            return None
        val = (val << 6) | (c & 0x3F)
    return val, pos + extra


def parse_flac_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="flac")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 42:
        report.parse_error = "truncated_flac"
        return report

    sidecar = probe_sidecar_lrc(path)
    if sidecar is not None:
        report.lyrics = sidecar

    try:
        with path.open("rb") as fp:
            magic = fp.read(10)
            pos = 0
            if magic[:3] == b"ID3" and len(magic) == 10:
                report.edge.id3_before_flac = True
                report.edge.id3_version = magic[3]
                if (magic[5] & 0xC0) != 0:
                    report.edge.id3_unsync_or_ext = True
                if all((b & 0x80) == 0 for b in magic[6:10]):
                    tag_len = (
                        ((magic[6] & 0x7F) << 21)
                        | ((magic[7] & 0x7F) << 14)
                        | ((magic[8] & 0x7F) << 7)
                        | (magic[9] & 0x7F)
                    )
                    pos = 10 + tag_len + (10 if (magic[3] == 4 and (magic[5] & 0x10)) else 0)
                if pos + 4 <= file_size:
                    fp.seek(pos)
                    magic = fp.read(4)
            if magic[:4] != b"fLaC":
                report.parse_error = "bad_flac_magic"
                return report

            pos += 4
            fp.seek(pos)
            streaminfo_seen = False
            has_seektable = False
            best_art = ArtworkMetrics()

            while pos + 4 <= file_size:
                hdr = fp.read(4)
                if len(hdr) < 4:
                    report.parse_error = "truncated_meta_header"
                    return report
                is_last = (hdr[0] & 0x80) != 0
                btype = hdr[0] & 0x7F
                blen = (hdr[1] << 16) | (hdr[2] << 8) | hdr[3]
                pos += 4
                if btype == 127 or blen > file_size - pos:
                    report.parse_error = "corrupt_meta_block"
                    return report

                if btype == 0:
                    if blen != 34:
                        report.parse_error = "bad_streaminfo_len"
                        return report
                    si = fp.read(34)
                    min_bs, max_bs = struct.unpack(">HH", si[0:4])
                    min_fs = (si[4] << 16) | (si[5] << 8) | si[6]
                    max_fs = (si[7] << 16) | (si[8] << 8) | si[9]
                    packed = struct.unpack(">Q", si[10:18])[0]
                    sr = (packed >> 44) & 0xFFFFF
                    ch = ((packed >> 41) & 0x7) + 1
                    bps = ((packed >> 36) & 0x1F) + 1
                    total_samples = packed & 0xFFFFFFFFF
                    if min_bs < 16 or max_bs < min_bs:
                        report.parse_error = "invalid_block_size"
                        return report
                    streaminfo_seen = True
                    dur_ms = int(total_samples * 1000 // sr) if (sr > 0 and total_samples > 0) else 0
                    report.audio = AudioMetrics(
                        container="flac",
                        codec="flac",
                        sample_rate=sr,
                        channels=ch,
                        bits_per_sample=bps,
                        duration_ms=dur_ms,
                        is_vbr=(min_fs != max_fs or max_fs == 0),
                        atomic_decode_block_samples=max_bs,
                        atomic_frame_bytes=max_fs,
                        container_frame_samples=max_bs,
                        max_frame_bytes=max_fs,
                        total_samples=total_samples,
                    )
                elif btype == 3:
                    if blen >= 18 and (blen % 18) == 0:
                        has_seektable = True
                    fp.seek(pos + blen)
                elif btype == 4:
                    read_cap = min(blen, 65536)
                    vc = fp.read(read_cap)
                    _parse_vorbis_comments(vc, report)
                    fp.seek(pos + blen)
                elif btype == 6 and blen >= 32:
                    art = _parse_flac_picture(fp, pos, blen)
                    if art is not None and (
                        not best_art.present or (art.picture_type == 3 and best_art.picture_type != 3)
                    ):
                        best_art = art
                    fp.seek(pos + blen)
                else:
                    fp.seek(pos + blen)

                pos += blen
                if is_last:
                    break

            if not streaminfo_seen:
                report.parse_error = "missing_streaminfo"
                return report

            report.artwork = best_art
            report.edge.has_seek_index = has_seektable
            report.edge.leading_metadata_bytes = pos
            report.audio.audio_data_offset = pos
            report.audio.audio_data_end = file_size

            audio_bytes = max(0, file_size - pos)
            if report.audio.duration_ms > 0:
                report.audio.avg_bps = int(audio_bytes * 8000 // report.audio.duration_ms)
            else:
                report.audio.avg_bps = report.audio.sample_rate * report.audio.channels * report.audio.bits_per_sample

            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def _parse_vorbis_comments(buf: bytes, report: TrackReport) -> None:
    if len(buf) < 8:
        return
    vlen = struct.unpack_from("<I", buf, 0)[0]
    pos = 4 + vlen
    if pos + 4 > len(buf):
        return
    count = min(64, struct.unpack_from("<I", buf, pos)[0])
    pos += 4
    for _ in range(count):
        if pos + 4 > len(buf):
            break
        elen = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        if elen > len(buf) - pos:
            break
        raw = buf[pos : pos + elen]
        pos += elen
        eq = raw.find(b"=")
        if eq <= 0:
            continue
        key = raw[:eq].decode("ascii", errors="ignore").lower()
        val = raw[eq + 1 :].decode("utf-8", errors="replace").strip()
        if key == "title" and not report.title:
            report.title = val
        elif key == "artist" and not report.artist:
            report.artist = val
        elif key == "album" and not report.album:
            report.album = val


def _parse_flac_picture(fp, offset: int, length: int) -> ArtworkMetrics | None:
    end = offset + length
    fp.seek(offset)
    head = fp.read(8)
    if len(head) < 8:
        return None
    pic_type, mime_len = struct.unpack(">II", head)
    pos = offset + 8
    if mime_len > end - pos or mime_len > 128:
        return None
    mime = fp.read(mime_len).decode("latin1", errors="ignore")
    pos += mime_len
    if end - pos < 4:
        return None
    desc_len = struct.unpack(">I", fp.read(4))[0]
    pos += 4
    if desc_len > end - pos or (end - pos - desc_len) < 20:
        return None
    pos += desc_len
    fp.seek(pos)
    tail = fp.read(20)
    data_len = struct.unpack(">I", tail[16:20])[0]
    pos += 20
    if data_len == 0 or data_len > end - pos:
        return None
    return probe_image_from_fp(fp, pos, data_len, declared_mime=mime, picture_type=pic_type, from_flac=True)


def _try_parse_flac_frame_hdr(
    mv: memoryview,
    pos: int,
    stream_sr: int,
    stream_ch: int,
    stream_bps: int,
    stream_max_bs: int,
) -> tuple[int, int, int, int] | None:
    """Return (hdr_len, block_size, sample_start, blocking_strategy) or None."""
    n = len(mv)
    if pos + 6 > n or mv[pos] != 0xFF or mv[pos + 1] not in (0xF8, 0xF9):
        return None
    blocking = mv[pos + 1] & 1
    b2 = mv[pos + 2]
    b3 = mv[pos + 3]
    bs_code = b2 >> 4
    sr_code = b2 & 0x0F
    ch_assign = b3 >> 4
    ss_code = (b3 >> 1) & 0x07
    if (b3 & 1) != 0 or bs_code == 0 or sr_code == 15 or ss_code in (3, 7):
        return None

    if ch_assign <= 7:
        ch = ch_assign + 1
    elif ch_assign <= 10:
        ch = 2
    else:
        return None
    if stream_ch and ch != stream_ch:
        return None

    bps = stream_bps if ss_code == 0 else _SS_CODE_TABLE.get(ss_code, 0)
    if bps == 0 or (stream_bps and bps != stream_bps):
        return None

    utf = _read_flac_utf8(mv, pos + 4, blocking != 0)
    if utf is None:
        return None
    frame_or_sample, cur = utf

    if bs_code == 1:
        bs = 192
    elif 2 <= bs_code <= 5:
        bs = 576 << (bs_code - 2)
    elif bs_code == 6:
        if cur >= n:
            return None
        bs = mv[cur] + 1
        cur += 1
    elif bs_code == 7:
        if cur + 2 > n:
            return None
        bs = ((mv[cur] << 8) | mv[cur + 1]) + 1
        cur += 2
    else:
        bs = 256 << (bs_code - 8)
    if stream_max_bs and bs > stream_max_bs:
        return None

    if sr_code == 0:
        sr = stream_sr
    elif sr_code in _SR_CODE_TABLE:
        sr = _SR_CODE_TABLE[sr_code]
    elif sr_code == 12:
        if cur >= n:
            return None
        sr = mv[cur] * 1000
        cur += 1
    elif sr_code == 13:
        if cur + 2 > n:
            return None
        sr = (mv[cur] << 8) | mv[cur + 1]
        cur += 2
    else:
        if cur + 2 > n:
            return None
        sr = ((mv[cur] << 8) | mv[cur + 1]) * 10
        cur += 2
    if stream_sr and sr != stream_sr:
        return None

    if cur >= n:
        return None
    if _crc8(mv[pos:cur]) != mv[cur]:
        return None

    sample_start = frame_or_sample if blocking else frame_or_sample * (stream_max_bs or bs)
    return (cur + 1 - pos), bs, sample_start, blocking


def scan_flac_stage2(report: TrackReport) -> TrackReport:
    if report.parse_error or report.audio.sample_rate <= 0:
        return report
    start_off = report.audio.audio_data_offset
    file_size = report.file_size
    if start_off >= file_size:
        report.stage2_done = True
        return report

    sr = report.audio.sample_rate
    ch = report.audio.channels
    bps = report.audio.bits_per_sample
    max_bs = report.audio.container_frame_samples or report.audio.atomic_decode_block_samples
    total_samples = report.audio.total_samples

    # Collect (abs_offset, hdr_len, block_size, sample_start) across chunks
    frames: list[tuple[int, int, int, int]] = []
    chunk_size = 512 * 1024
    overlap = 32

    try:
        with report.path.open("rb") as fp:
            fp.seek(start_off)
            abs_pos = start_off
            carry = b""
            prev_sample_end = -1

            while True:
                data = fp.read(chunk_size)
                if not data:
                    break
                buf = carry + data
                mv = memoryview(buf)
                base_off = abs_pos - len(carry)
                scan_limit = len(buf) - overlap if len(data) == chunk_size else len(buf)
                i = 0
                while True:
                    idx = buf.find(b"\xff", i, scan_limit)
                    if idx < 0:
                        break
                    if idx + 1 < len(buf) and buf[idx + 1] in (0xF8, 0xF9):
                        parsed = _try_parse_flac_frame_hdr(mv, idx, sr, ch, bps, max_bs)
                        if parsed is not None:
                            hdr_len, bs, sample_start, _ = parsed
                            abs_frame = base_off + idx
                            if not frames:
                                if sample_start == 0:
                                    frames.append((abs_frame, hdr_len, bs, sample_start))
                                    prev_sample_end = sample_start + bs
                                    i = idx + hdr_len
                                    continue
                            elif sample_start >= prev_sample_end:
                                frames.append((abs_frame, hdr_len, bs, sample_start))
                                prev_sample_end = sample_start + bs
                                i = idx + hdr_len
                                continue
                    i = idx + 1
                abs_pos += len(data)
                carry = buf[scan_limit:]

            if not frames:
                report.stage2_done = True
                return report

            # Measure pre-tail observed max frame size (excluding any resync gap spans)
            observed_max_fb = report.audio.max_frame_bytes
            for idx in range(len(frames) - 1):
                foff, _hlen, bs, s_start = frames[idx]
                next_off, _, _, next_start = frames[idx + 1]
                if next_start == s_start + bs:
                    fb = max(0, next_off - foff)
                    if fb > observed_max_fb:
                        observed_max_fb = fb

            # Measure final frame end via FLAC CRC-16 footer bounded by verbatim/observed max frame size
            last_off, last_hdr, last_bs, last_sample = frames[-1]
            audio_end = file_size
            tail_len = file_size - last_off
            verbatim_upper = last_hdr + 2 + ((last_bs * ch * (bps + 1) + 7) // 8) + 64
            frame_bound = min(observed_max_fb, verbatim_upper) if observed_max_fb > 0 else verbatim_upper
            frame_bound = max(frame_bound, last_hdr + 2)
            read_limit = min(tail_len, max(frame_bound + 2, 65536))
            fp.seek(last_off)
            tail_buf = fp.read(read_limit)

            eof_valid = False
            if tail_len == len(tail_buf) and tail_len >= last_hdr + 2:
                expected_eof_crc = (tail_buf[-2] << 8) | tail_buf[-1]
                if _crc16(memoryview(tail_buf)[:-2]) == expected_eof_crc:
                    eof_valid = True
                    audio_end = file_size

            if not eof_valid and len(tail_buf) >= last_hdr + 2:
                crc = 0
                tbl = _CRC16_TABLE
                search_limit = min(len(tail_buf), frame_bound)
                best_end = None
                for k in range(search_limit - 2):
                    crc = ((crc << 8) ^ tbl[((crc >> 8) ^ tail_buf[k]) & 0xFF]) & 0xFFFF
                    if k + 1 >= last_hdr:
                        cand = (tail_buf[k + 1] << 8) | tail_buf[k + 2]
                        if crc == cand:
                            best_end = last_off + k + 3
                if best_end is not None:
                    audio_end = best_end

            if total_samples > 0 and (last_sample + last_bs) >= total_samples and audio_end < file_size:
                report.edge.trailing_bytes = file_size - audio_end
                report.audio.audio_data_end = audio_end

            # Compute per-frame byte sizes, max frame bytes, and 1-second sliding peak bitrate/timestamp
            frame_spans: list[tuple[int, int, int]] = []  # (sample_start, bs, fbytes)
            max_fb = report.audio.max_frame_bytes
            peak_frame_bps = 0
            peak_frame_ms = 0
            for idx, (foff, _hlen, bs, s_start) in enumerate(frames):
                is_last_frame = idx + 1 == len(frames)
                if not is_last_frame and frames[idx + 1][3] != s_start + bs:
                    continue
                fend = audio_end if is_last_frame else frames[idx + 1][0]
                fb = max(0, fend - foff)
                frame_spans.append((s_start, bs, fb))
                if fb > max_fb:
                    max_fb = fb
                # Ignore tiny partial final frames when computing single-frame fallback peak
                if not (is_last_frame and len(frames) > 1 and bs < max_bs // 2):
                    fbps = int(fb * 8 * sr // bs) if bs > 0 else 0
                    if fbps > peak_frame_bps:
                        peak_frame_bps = fbps
                        peak_frame_ms = int(s_start * 1000 // sr)

            peak_win_bps = 0
            peak_win_ms = peak_frame_ms
            w_bytes = 0
            w_samples = 0
            left = 0
            for s_start, bs, fb in frame_spans:
                w_bytes += fb
                w_samples += bs
                while w_samples >= sr and left < len(frame_spans):
                    wbps = int(w_bytes * 8 * sr // w_samples)
                    if wbps > peak_win_bps:
                        peak_win_bps = wbps
                        peak_win_ms = int(frame_spans[left][0] * 1000 // sr)
                    w_bytes -= frame_spans[left][2]
                    w_samples -= frame_spans[left][1]
                    left += 1

            report.audio.max_frame_bytes = max_fb
            report.audio.atomic_frame_bytes = max_fb
            if peak_win_bps > 0:
                report.audio.peak_bps = peak_win_bps
                report.audio.peak_at_ms = peak_win_ms
            else:
                report.audio.peak_bps = peak_frame_bps
                report.audio.peak_at_ms = peak_frame_ms
            report.stage2_done = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report

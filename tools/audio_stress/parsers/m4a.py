from __future__ import annotations

import struct
from pathlib import Path
from typing import Iterator

from ..image_probe import probe_image_from_fp
from ..lyrics_probe import has_cjk_chars, merge_lyrics, probe_lyrics_bytes, probe_sidecar_lrc
from ..models import LyricsMetrics, TrackReport

_AAC_RATES = (96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350)


def _iter_boxes(fp, start: int, end: int) -> Iterator[tuple[bytes, int, int, int]]:
    """Yield (box_type, payload_start, payload_len, next_pos) safely within [start, end]."""
    cur = start
    while cur + 8 <= end:
        fp.seek(cur)
        hdr = fp.read(8)
        if len(hdr) < 8:
            break
        size32 = struct.unpack(">I", hdr[:4])[0]
        btype = hdr[4:8]
        if size32 == 0:
            pstart = cur + 8
            yield btype, pstart, end - pstart, end
            break
        if size32 == 1:
            if cur + 16 > end:
                break
            size64 = struct.unpack(">Q", fp.read(8))[0]
            if size64 < 16 or size64 > end - cur:
                break
            pstart = cur + 16
            nxt = cur + size64
            yield btype, pstart, nxt - pstart, nxt
            cur = nxt
            continue
        if size32 < 8 or size32 > end - cur:
            break
        pstart = cur + 8
        nxt = cur + size32
        yield btype, pstart, nxt - pstart, nxt
        cur = nxt


def _read_descr_len(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    for _ in range(4):
        if pos >= len(buf):
            return 0, pos
        b = buf[pos]
        pos += 1
        val = (val << 7) | (b & 0x7F)
        if (b & 0x80) == 0:
            break
    return val, pos


def _parse_esds_asc(buf: bytes) -> tuple[int, int, int, int] | None:
    """Return (obj_type, sample_rate, channels, frame_len_960_or_1024) from esds payload."""
    pos = 4  # skip FullBox version/flags
    n = len(buf)
    while pos + 2 <= n:
        tag = buf[pos]
        pos += 1
        dlen, pos = _read_descr_len(buf, pos)
        if pos + dlen > n:
            break
        if tag == 0x03:  # ES_Descriptor
            if dlen < 3:
                break
            flags = buf[pos + 2]
            inner = pos + 3
            if flags & 0x80:
                inner += 2
            if flags & 0x40 and inner < pos + dlen:
                inner += 1 + buf[inner]
            if flags & 0x20:
                inner += 2
            pos = inner
            continue
        if tag == 0x04:  # DecoderConfigDescriptor
            if dlen < 13:
                break
            pos += 13
            continue
        if tag == 0x05 and dlen >= 2:  # DecoderSpecificInfo (AudioSpecificConfig)
            b0, b1 = buf[pos], buf[pos + 1]
            obj_type = b0 >> 3
            sr_idx = ((b0 & 0x07) << 1) | (b1 >> 7)
            ch = (b1 >> 3) & 0x0F
            frame_flag = (b1 >> 2) & 0x01
            sr = _AAC_RATES[sr_idx] if sr_idx < len(_AAC_RATES) else 0
            return obj_type, sr, ch, (960 if frame_flag else 1024)
        pos += dlen
    return None


def _parse_ilst(fp, start: int, end: int, report: TrackReport) -> LyricsMetrics | None:
    emb_lyrics: LyricsMetrics | None = None
    for itype, ipos, ilen, _ in _iter_boxes(fp, start, end):
        iend = ipos + ilen
        for dtype, dpos, dlen, _ in _iter_boxes(fp, ipos, iend):
            if dtype != b"data" or dlen <= 8:
                continue
            fp.seek(dpos)
            dhdr = fp.read(8)
            type_ind = struct.unpack(">I", dhdr[:4])[0] & 0x00FFFFFF
            plen = dlen - 8
            if itype == b"covr" and not report.artwork.present:
                mime = "image/jpeg" if type_ind == 13 else ("image/png" if type_ind == 14 else "")
                report.artwork = probe_image_from_fp(fp, dpos + 8, plen, declared_mime=mime, picture_type=3)
            elif itype == b"\xa9lyr" and emb_lyrics is None and type_ind in (0, 1):
                raw = fp.read(min(plen, 131072))
                emb_lyrics = probe_lyrics_bytes(raw, source="embedded")
            elif itype in (b"\xa9nam", b"\xa9ART", b"\xa9alb") and type_ind in (0, 1):
                txt = fp.read(min(plen, 512)).decode("utf-8", errors="replace").strip()
                if itype == b"\xa9nam" and not report.title:
                    report.title = txt
                elif itype == b"\xa9ART" and not report.artist:
                    report.artist = txt
                elif itype == b"\xa9alb" and not report.album:
                    report.album = txt
            break
    return emb_lyrics


def _read_stsz_sizes(fp, stsz_pos: int, stsz_len: int) -> tuple[int, int, list[int]]:
    """Return (fixed_size, count, sizes_list_if_var)."""
    if stsz_len < 12:
        return 0, 0, []
    fp.seek(stsz_pos + 4)
    fixed, count = struct.unpack(">II", fp.read(8))
    if fixed > 0:
        return fixed, count, []
    avail = min(count, (stsz_len - 12) // 4)
    if avail <= 0:
        return 0, 0, []
    raw = fp.read(avail * 4)
    actual = len(raw) // 4
    if actual <= 0:
        return 0, 0, []
    return 0, actual, list(struct.unpack(f">{actual}I", raw[: actual * 4]))


def _read_stts(fp, stts_pos: int, stts_len: int) -> list[tuple[int, int]]:
    if stts_len < 8:
        return []
    fp.seek(stts_pos + 4)
    cnt = struct.unpack(">I", fp.read(4))[0]
    avail = min(cnt, (stts_len - 8) // 8)
    if avail <= 0:
        return []
    raw = fp.read(avail * 8)
    out: list[tuple[int, int]] = []
    for i in range(avail):
        sc, sd = struct.unpack_from(">II", raw, i * 8)
        out.append((sc, sd))
    return out


def parse_m4a_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="m4a")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 16:
        report.parse_error = "truncated_m4a"
        return report

    sidecar = probe_sidecar_lrc(path)
    emb_lyrics: LyricsMetrics | None = None

    try:
        with path.open("rb") as fp:
            ftyp_seen = False
            moov_span: tuple[int, int] | None = None
            mdat_pos: int | None = None
            moov_pos: int | None = None

            for btype, pstart, plen, _ in _iter_boxes(fp, 0, file_size):
                if btype == b"ftyp":
                    ftyp_seen = True
                elif btype == b"moov" and moov_span is None:
                    moov_span = (pstart, pstart + plen)
                    moov_pos = pstart - 8
                elif btype == b"mdat" and mdat_pos is None:
                    mdat_pos = pstart - 8
                    report.audio.audio_data_offset = pstart
                    report.audio.audio_data_end = pstart + plen
                    report.edge.leading_metadata_bytes = pstart

            if not ftyp_seen or moov_span is None:
                report.parse_error = "missing_ftyp_or_moov"
                return report

            if mdat_pos is not None and moov_pos is not None and moov_pos > mdat_pos:
                report.edge.moov_after_mdat = True

            audio_found = False
            timescale = 0
            dur_ticks = 0
            stsz_span: tuple[int, int] | None = None
            stts_span: tuple[int, int] | None = None

            for mtype, mpos, mlen, _ in _iter_boxes(fp, moov_span[0], moov_span[1]):
                if mtype == b"udta":
                    for utype, upos, ulen, _ in _iter_boxes(fp, mpos, mpos + mlen):
                        if utype == b"meta" and ulen >= 8:
                            fp.seek(upos)
                            peek = fp.read(8)
                            istart = upos + (4 if peek[4:8] not in (b"hdlr", b"ilst") and ulen >= 12 else 0)
                            for xtype, xpos, xlen, _ in _iter_boxes(fp, istart, upos + ulen):
                                if xtype == b"ilst":
                                    emb_lyrics = _parse_ilst(fp, xpos, xpos + xlen, report) or emb_lyrics
                                    break
                elif mtype == b"trak" and not audio_found:
                    t_ts = 0
                    t_dur = 0
                    t_stsz = None
                    t_stts = None
                    t_codec = ""
                    t_sr = 0
                    t_ch = 0
                    t_bps = 16
                    t_block = 1024
                    t_aac_len = 0
                    for ktype, kpos, klen, _ in _iter_boxes(fp, mpos, mpos + mlen):
                        if ktype != b"mdia":
                            continue
                        for dtype, dpos, dlen, _ in _iter_boxes(fp, kpos, kpos + klen):
                            if dtype == b"mdhd" and dlen >= 20:
                                fp.seek(dpos)
                                md = fp.read(min(dlen, 32))
                                if md[0] == 0 and len(md) >= 20:
                                    t_ts, t_dur = struct.unpack_from(">II", md, 12)
                                elif md[0] == 1 and len(md) >= 32:
                                    t_ts = struct.unpack_from(">I", md, 20)[0]
                                    t_dur = struct.unpack_from(">Q", md, 24)[0]
                            elif dtype == b"minf":
                                for ntype, npos, nlen, _ in _iter_boxes(fp, dpos, dpos + dlen):
                                    if ntype != b"stbl":
                                        continue
                                    for stype, spos, slen, _ in _iter_boxes(fp, npos, npos + nlen):
                                        if stype == b"stsz":
                                            t_stsz = (spos, slen)
                                        elif stype == b"stts":
                                            t_stts = (spos, slen)
                                        elif stype == b"stsd" and slen >= 16:
                                            for etype, epos, elen, _ in _iter_boxes(fp, spos + 8, spos + slen):
                                                if etype in (b"alac", b"mp4a") and elen >= 28:
                                                    fp.seek(epos)
                                                    eh = fp.read(28)
                                                    ase_ver = struct.unpack_from(">H", eh, 8)[0]
                                                    child_off = 28
                                                    if ase_ver == 1 and elen >= 44:
                                                        child_off = 44
                                                    elif ase_ver == 2 and elen >= 64:
                                                        child_off = 64
                                                    t_ch = struct.unpack_from(">H", eh, 16)[0]
                                                    t_bps = struct.unpack_from(">H", eh, 18)[0]
                                                    t_sr = struct.unpack_from(">I", eh, 24)[0] >> 16
                                                    if etype == b"alac":
                                                        t_codec = "alac"
                                                        for ctype, cpos, clen, _ in _iter_boxes(fp, epos + child_off, epos + elen):
                                                            if ctype == b"alac" and clen >= 24:
                                                                fp.seek(cpos + (4 if clen >= 28 else 0))
                                                                ck = fp.read(24)
                                                                if len(ck) == 24:
                                                                    t_block = struct.unpack_from(">I", ck, 0)[0]
                                                                    t_bps = ck[5]
                                                                    t_ch = ck[9]
                                                                    t_sr = struct.unpack_from(">I", ck, 20)[0]
                                                                break
                                                    else:
                                                        t_codec = "aac_lc"
                                                        t_block = 1024
                                                        for ctype, cpos, clen, _ in _iter_boxes(fp, epos + child_off, epos + elen):
                                                            if ctype == b"esds" and clen >= 8:
                                                                fp.seek(cpos)
                                                                asc = _parse_esds_asc(fp.read(min(clen, 512)))
                                                                if asc is not None:
                                                                    obj_type, asr, ach, flen = asc
                                                                    if obj_type != 2:
                                                                        t_codec = "m4a_unsupported"
                                                                    if asr:
                                                                        t_sr = asr
                                                                    if ach:
                                                                        t_ch = ach
                                                                    t_aac_len = flen
                                                                    t_block = flen
                                                                break
                    if t_codec:
                        audio_found = True
                        timescale = t_ts or t_sr
                        dur_ticks = t_dur
                        stsz_span = t_stsz
                        stts_span = t_stts
                        report.audio.container = "m4a"
                        report.audio.codec = t_codec
                        report.audio.sample_rate = t_sr
                        report.audio.channels = t_ch
                        report.audio.bits_per_sample = t_bps
                        report.audio.atomic_decode_block_samples = t_block
                        report.audio.container_frame_samples = t_block
                        report.audio.aac_frame_len = t_aac_len

            if not audio_found:
                report.parse_error = "missing_m4a_audio_track"
                return report

            total_pkt_bytes = 0
            max_pkt = 0
            pkt_count = 0
            if stsz_span is not None:
                fixed, pkt_count, sizes = _read_stsz_sizes(fp, stsz_span[0], stsz_span[1])
                if fixed > 0:
                    max_pkt = fixed
                    total_pkt_bytes = fixed * pkt_count
                elif sizes:
                    max_pkt = max(sizes)
                    total_pkt_bytes = sum(sizes)
                    report.audio.is_vbr = (min(sizes) != max_pkt)

            if dur_ticks == 0 and stts_span is not None:
                dur_ticks = sum(sc * sd for sc, sd in _read_stts(fp, stts_span[0], stts_span[1]))
            if timescale > 0 and dur_ticks > 0:
                report.audio.duration_ms = int(dur_ticks * 1000 // timescale)
                report.audio.total_samples = dur_ticks
            elif pkt_count > 0 and report.audio.sample_rate > 0 and report.audio.atomic_decode_block_samples > 0:
                ts = pkt_count * report.audio.atomic_decode_block_samples
                report.audio.total_samples = ts
                report.audio.duration_ms = int(ts * 1000 // report.audio.sample_rate)

            if total_pkt_bytes > 0 and report.audio.duration_ms > 0:
                report.audio.avg_bps = int(total_pkt_bytes * 8000 // report.audio.duration_ms)
            report.audio.max_frame_bytes = max_pkt
            report.audio.atomic_frame_bytes = max_pkt
            report.edge.has_seek_index = (stsz_span is not None)

            report.lyrics = merge_lyrics(sidecar, emb_lyrics)
            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def scan_m4a_stage2(report: TrackReport) -> TrackReport:
    if report.parse_error or report.audio.sample_rate <= 0:
        return report
    sr = report.audio.sample_rate
    file_size = report.file_size
    try:
        with report.path.open("rb") as fp:
            moov_span = None
            for btype, pstart, plen, _ in _iter_boxes(fp, 0, file_size):
                if btype == b"moov":
                    moov_span = (pstart, pstart + plen)
                    break
            if moov_span is None:
                report.stage2_done = True
                return report

            stsz_span = None
            stts_span = None
            timescale = sr
            for mtype, mpos, mlen, _ in _iter_boxes(fp, moov_span[0], moov_span[1]):
                if mtype != b"trak":
                    continue
                found_audio = False
                t_ts = sr
                t_stsz = None
                t_stts = None
                for ktype, kpos, klen, _ in _iter_boxes(fp, mpos, mpos + mlen):
                    if ktype != b"mdia":
                        continue
                    for dtype, dpos, dlen, _ in _iter_boxes(fp, kpos, kpos + klen):
                        if dtype == b"mdhd" and dlen >= 20:
                            fp.seek(dpos)
                            md = fp.read(min(dlen, 32))
                            if md[0] == 0 and len(md) >= 16:
                                t_ts = struct.unpack_from(">I", md, 12)[0] or sr
                            elif md[0] == 1 and len(md) >= 24:
                                t_ts = struct.unpack_from(">I", md, 20)[0] or sr
                        elif dtype == b"minf":
                            for ntype, npos, nlen, _ in _iter_boxes(fp, dpos, dpos + dlen):
                                if ntype != b"stbl":
                                    continue
                                for stype, spos, slen, _ in _iter_boxes(fp, npos, npos + nlen):
                                    if stype == b"stsz":
                                        t_stsz = (spos, slen)
                                    elif stype == b"stts":
                                        t_stts = (spos, slen)
                                    elif stype == b"stsd" and slen >= 16:
                                        for etype, _, _, _ in _iter_boxes(fp, spos + 8, spos + slen):
                                            if etype in (b"alac", b"mp4a"):
                                                found_audio = True
                if found_audio:
                    timescale = t_ts
                    stsz_span = t_stsz
                    stts_span = t_stts
                    break

            if stsz_span is None:
                report.stage2_done = True
                return report

            fixed, count, sizes = _read_stsz_sizes(fp, stsz_span[0], stsz_span[1])
            stts_entries = _read_stts(fp, stts_span[0], stts_span[1]) if stts_span else []
            default_delta = report.audio.atomic_decode_block_samples or 1024

            if fixed > 0:
                # Constant-size packets: compute directly over stts runs without allocating [fixed] * count.
                peak_bps = report.audio.avg_bps
                peak_ms = 0
                cur_tick = 0
                for sc, sd in stts_entries:
                    dt = sd or default_delta
                    if sc > 0 and dt > 0:
                        rbps = int(fixed * 8 * timescale // dt)
                        if rbps > peak_bps:
                            peak_bps = rbps
                            peak_ms = int(cur_tick * 1000 // timescale)
                        cur_tick += sc * dt
                if peak_bps == 0 and default_delta > 0:
                    peak_bps = int(fixed * 8 * timescale // default_delta)
                report.audio.peak_bps = peak_bps
                report.audio.peak_at_ms = peak_ms
                report.stage2_done = True
                return report

            # Expand per-packet deltas bounded by len(sizes)
            deltas: list[int] = []
            for sc, sd in stts_entries:
                take = min(sc, len(sizes) - len(deltas))
                if take <= 0:
                    break
                deltas.extend([sd or default_delta] * take)
            if len(deltas) < len(sizes):
                deltas.extend([default_delta] * (len(sizes) - len(deltas)))

            peak_pkt_bps = 0
            peak_pkt_ms = 0
            peak_win_bps = 0
            peak_win_ms = 0
            w_bytes = 0
            w_ticks = 0
            left = 0
            starts: list[int] = []
            cur_tick = 0
            total_pkts = len(sizes)

            for idx, (sz, dt) in enumerate(zip(sizes, deltas)):
                starts.append(cur_tick)
                is_tiny_last = (idx == total_pkts - 1 and total_pkts > 1 and dt < default_delta // 2)
                if not is_tiny_last:
                    pbps = int(sz * 8 * timescale // max(1, dt))
                    if pbps > peak_pkt_bps:
                        peak_pkt_bps = pbps
                        peak_pkt_ms = int(cur_tick * 1000 // timescale)
                w_bytes += sz
                w_ticks += dt
                cur_tick += dt
                while w_ticks >= timescale and left <= idx:
                    wbps = int(w_bytes * 8 * timescale // w_ticks)
                    if wbps > peak_win_bps:
                        peak_win_bps = wbps
                        peak_win_ms = int(starts[left] * 1000 // timescale)
                    w_bytes -= sizes[left]
                    w_ticks -= deltas[left]
                    left += 1

            if peak_win_bps > 0:
                report.audio.peak_bps = max(peak_win_bps, report.audio.avg_bps)
                report.audio.peak_at_ms = peak_win_ms
            else:
                report.audio.peak_bps = max(peak_pkt_bps, report.audio.avg_bps)
                report.audio.peak_at_ms = peak_pkt_ms
            report.stage2_done = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report

from __future__ import annotations

import struct
from pathlib import Path

from ..lyrics_probe import has_cjk_chars, merge_lyrics, probe_sidecar_lrc
from ..models import LyricsMetrics, TrackReport
from .mp3 import parse_id3v2_region

_GUID_TAIL = b"\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71"


def _parse_ieee80_rate(data: bytes) -> int:
    if len(data) < 10:
        return 0
    exp_raw, mant = struct.unpack(">HQ", data[:10])
    if (exp_raw & 0x8000) != 0 or mant == 0:
        return 0
    exp = (exp_raw & 0x7FFF) - 16383
    if exp < 0 or exp > 30:
        return 0
    shift = 63 - exp
    rate = mant >> shift
    return int(rate)


def _decode_riff_text(raw: bytes) -> str:
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    raw = raw.split(b"\x00", 1)[0]
    try:
        return raw.decode("utf-8").strip()
    except UnicodeDecodeError:
        return raw.decode("latin1", errors="replace").strip()


def parse_wav_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="wav")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 12:
        report.parse_error = "truncated_wav"
        return report

    sidecar = probe_sidecar_lrc(path)
    emb_lyrics: LyricsMetrics | None = None

    try:
        with path.open("rb") as fp:
            hdr = fp.read(12)
            if hdr[:4] != b"RIFF" or hdr[8:12] != b"WAVE":
                report.parse_error = "bad_wav_magic"
                return report
            riff_size = struct.unpack("<I", hdr[4:8])[0]
            riff_end = min(file_size, 8 + riff_size)
            pos = 12
            fmt_seen = False
            data_bytes = 0
            byte_rate = 0
            block_align = 0

            while pos + 8 <= riff_end:
                fp.seek(pos)
                chdr = fp.read(8)
                if len(chdr) < 8:
                    break
                cid = chdr[:4]
                csize = struct.unpack("<I", chdr[4:8])[0]
                payload_pos = pos + 8
                avail = riff_end - payload_pos
                bounded = min(csize, avail)

                if cid == b"fmt " and bounded >= 16:
                    fmt = fp.read(min(bounded, 64))
                    tag, ch, sr, br, align, bps = struct.unpack_from("<HHIIHH", fmt, 0)
                    eff_tag = tag
                    if tag == 0xFFFE and len(fmt) >= 40:
                        if fmt[26:28] == b"\x00\x00" and fmt[28:40] == _GUID_TAIL:
                            eff_tag = struct.unpack_from("<H", fmt, 24)[0]
                        else:
                            eff_tag = 0xFFFF

                    if eff_tag == 1:
                        codec = {8: "wav_pcm8", 16: "wav_pcm16", 24: "wav_pcm24", 32: "wav_pcm32"}.get(
                            bps, "wav_unsupported"
                        )
                    elif eff_tag == 3:
                        codec = "wav_float"
                    elif eff_tag == 6:
                        codec = "wav_alaw"
                    elif eff_tag == 7:
                        codec = "wav_ulaw"
                    elif eff_tag == 0x0011:
                        codec = "wav_ima_adpcm"
                    else:
                        codec = "wav_unsupported"

                    report.audio.container = "wav"
                    report.audio.codec = codec
                    report.audio.wav_format_tag = eff_tag
                    report.audio.sample_rate = sr
                    report.audio.channels = ch
                    report.audio.bits_per_sample = bps
                    report.audio.atomic_decode_block_samples = 1152
                    report.audio.atomic_frame_bytes = 0
                    byte_rate = br
                    block_align = align
                    fmt_seen = True
                elif cid == b"data":
                    data_bytes = bounded
                    report.audio.audio_data_offset = payload_pos
                    report.audio.audio_data_end = payload_pos + bounded
                    report.edge.leading_metadata_bytes = payload_pos
                elif cid == b"LIST" and bounded >= 4:
                    form_type = fp.read(4)
                    if form_type == b"INFO":
                        sub_pos = payload_pos + 4
                        sub_end = payload_pos + bounded
                        while sub_pos + 8 <= sub_end:
                            fp.seek(sub_pos)
                            sh = fp.read(8)
                            sid = sh[:4]
                            ssize = struct.unpack("<I", sh[4:8])[0]
                            sp = sub_pos + 8
                            if ssize > sub_end - sp:
                                break
                            if sid in (b"INAM", b"IART", b"IPRD"):
                                txt = _decode_riff_text(fp.read(min(ssize, 512)))
                                if sid == b"INAM" and not report.title:
                                    report.title = txt
                                elif sid == b"IART" and not report.artist:
                                    report.artist = txt
                                elif sid == b"IPRD" and not report.album:
                                    report.album = txt
                            pad = ssize & 1
                            nxt = sp + ssize + pad
                            if nxt <= sub_pos:
                                break
                            sub_pos = nxt
                elif cid in (b"ID3 ", b"id3 "):
                    _, emb = parse_id3v2_region(fp, payload_pos, bounded, report)
                    if emb is not None and emb_lyrics is None:
                        emb_lyrics = emb

                if csize > avail:
                    break
                pad = csize & 1
                nxt = payload_pos + csize + (pad if pad <= avail - csize else 0)
                if nxt <= pos:
                    break
                pos = nxt

            if not fmt_seen:
                report.parse_error = "missing_wav_fmt"
                return report

            if byte_rate > 0:
                report.audio.avg_bps = byte_rate * 8
            else:
                report.audio.avg_bps = report.audio.sample_rate * report.audio.channels * report.audio.bits_per_sample
            if data_bytes > 0 and report.audio.avg_bps > 0:
                report.audio.duration_ms = int(data_bytes * 8000 // report.audio.avg_bps)
            elif block_align > 0 and report.audio.sample_rate > 0 and data_bytes > 0:
                report.audio.duration_ms = int((data_bytes // block_align) * 1000 // report.audio.sample_rate)

            if file_size > riff_end:
                report.edge.trailing_bytes = file_size - riff_end

            report.lyrics = merge_lyrics(sidecar, emb_lyrics)
            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def parse_aiff_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="aiff")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    if path.suffix.lower() == ".aifc":
        report.edge.extension_unscanned_f746 = True
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 12:
        report.parse_error = "truncated_aiff"
        return report

    sidecar = probe_sidecar_lrc(path)
    emb_lyrics: LyricsMetrics | None = None

    try:
        with path.open("rb") as fp:
            hdr = fp.read(12)
            if hdr[:4] != b"FORM" or hdr[8:12] not in (b"AIFF", b"AIFC"):
                report.parse_error = "bad_aiff_magic"
                return report
            is_aifc = hdr[8:12] == b"AIFC"
            form_size = struct.unpack(">I", hdr[4:8])[0]
            form_end = min(file_size, 8 + form_size)
            pos = 12
            comm_seen = False

            while pos + 8 <= form_end:
                fp.seek(pos)
                chdr = fp.read(8)
                if len(chdr) < 8:
                    break
                cid = chdr[:4]
                csize = struct.unpack(">I", chdr[4:8])[0]
                payload_pos = pos + 8
                avail = form_end - payload_pos
                bounded = min(csize, avail)

                if cid == b"COMM" and bounded >= 18:
                    comm = fp.read(min(bounded, 32))
                    ch = struct.unpack_from(">H", comm, 0)[0]
                    num_frames = struct.unpack_from(">I", comm, 2)[0]
                    bps = struct.unpack_from(">H", comm, 6)[0]
                    sr = _parse_ieee80_rate(comm[8:18])
                    comp = "NONE"
                    if is_aifc and len(comm) >= 22:
                        comp = comm[18:22].decode("latin1", errors="ignore")

                    if comp in ("NONE", "sowt"):
                        codec = {8: "aiff_pcm8", 16: "aiff_pcm16", 24: "aiff_pcm24", 32: "aiff_pcm32"}.get(
                            bps, "aiff_unsupported"
                        )
                    elif comp.lower() == "alaw":
                        codec = "aiff_alaw"
                        bps = 8
                    elif comp.lower() == "ulaw":
                        codec = "aiff_ulaw"
                        bps = 8
                    else:
                        codec = "aiff_unsupported"

                    report.audio.container = "aiff"
                    report.audio.codec = codec
                    report.audio.aiff_compression = comp
                    report.audio.sample_rate = sr
                    report.audio.channels = ch
                    report.audio.bits_per_sample = bps
                    report.audio.total_samples = num_frames
                    report.audio.atomic_decode_block_samples = 1152
                    report.audio.atomic_frame_bytes = 0
                    report.audio.avg_bps = sr * ch * bps
                    report.audio.duration_ms = int(num_frames * 1000 // sr) if sr > 0 else 0
                    comm_seen = True
                elif cid == b"SSND":
                    report.audio.audio_data_offset = payload_pos + min(8, bounded)
                    report.audio.audio_data_end = payload_pos + bounded
                    report.edge.leading_metadata_bytes = report.audio.audio_data_offset
                elif cid in (b"ID3 ", b"id3 "):
                    _, emb = parse_id3v2_region(fp, payload_pos, bounded, report)
                    if emb is not None and emb_lyrics is None:
                        emb_lyrics = emb

                if csize > avail:
                    break
                pad = csize & 1
                nxt = payload_pos + csize + (pad if pad <= avail - csize else 0)
                if nxt <= pos:
                    break
                pos = nxt

            if not comm_seen:
                report.parse_error = "missing_aiff_comm"
                return report

            if file_size > form_end:
                report.edge.trailing_bytes = file_size - form_end

            report.lyrics = merge_lyrics(sidecar, emb_lyrics)
            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def scan_riff_aiff_stage2(report: TrackReport) -> TrackReport:
    if not report.parse_error:
        report.audio.peak_bps = report.audio.avg_bps
        report.stage2_done = True
    return report

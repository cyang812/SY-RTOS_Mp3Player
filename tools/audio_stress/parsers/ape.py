from __future__ import annotations

import struct
from pathlib import Path

from ..lyrics_probe import has_cjk_chars, merge_lyrics, probe_sidecar_lrc
from ..models import TrackReport
from .mp3 import parse_apev2_footer, parse_id3v2_region


def _read_ape_headers(fp, base_off: int, file_size: int) -> dict[str, int] | None:
    if base_off + 32 > file_size:
        return None
    fp.seek(base_off)
    head = fp.read(8)
    if head[:4] != b"MAC ":
        return None
    version = struct.unpack("<H", head[4:6])[0]

    if version >= 3980:
        if base_off + 52 > file_size:
            return None
        fp.seek(base_off + 8)
        desc = fp.read(44)
        desc_bytes, hdr_bytes, seek_bytes, wav_hdr_bytes, audio_bytes = struct.unpack_from("<IIIII", desc, 0)
        if desc_bytes < 52 or hdr_bytes < 24 or base_off + desc_bytes + hdr_bytes > file_size:
            return None
        fp.seek(base_off + desc_bytes)
        ah = fp.read(24)
        comp, _flags, bpf, final_blocks, total_frames, bps, ch, sr = struct.unpack("<HHIIIHHI", ah)
        seek_off = base_off + desc_bytes + hdr_bytes
        seek_count = seek_bytes // 4
        first_frame_off = seek_off + seek_bytes + wav_hdr_bytes
        return {
            "version": version,
            "compression": comp,
            "blocks_per_frame": bpf,
            "final_blocks": final_blocks,
            "total_frames": total_frames,
            "bps": bps,
            "channels": ch,
            "sample_rate": sr,
            "seek_off": seek_off,
            "seek_count": seek_count,
            "first_frame_off": first_frame_off,
            "audio_bytes": audio_bytes,
        }

    # Older MAC v3.97 format (32-byte header)
    fp.seek(base_off + 6)
    old = fp.read(26)
    comp, flags, ch, sr, wav_hdr_bytes, _wav_tail, total_frames, final_blocks = struct.unpack("<HHHIiiii", old)
    bps = 8 if (flags & 1) else (24 if (flags & 8) else 16)
    bpf = 73728 if (version >= 3950 or (version >= 3900 and comp >= 4000)) else 9216
    seek_off = base_off + 32 + max(0, wav_hdr_bytes)
    return {
        "version": version,
        "compression": comp,
        "blocks_per_frame": bpf,
        "final_blocks": max(0, final_blocks),
        "total_frames": max(0, total_frames),
        "bps": bps,
        "channels": ch,
        "sample_rate": sr,
        "seek_off": seek_off,
        "seek_count": max(0, total_frames),
        "first_frame_off": seek_off + max(0, total_frames) * 4,
        "audio_bytes": 0,
    }


def parse_ape_stage1(path: Path) -> TrackReport:
    report = TrackReport(path=path, format="ape")
    report.edge.path_utf8_bytes = len(str(path).encode("utf-8", errors="replace"))
    try:
        file_size = path.stat().st_size
    except OSError as exc:
        report.parse_error = f"stat:{exc.errno}"
        return report
    report.file_size = file_size
    if file_size < 32:
        report.parse_error = "truncated_ape"
        return report

    sidecar = probe_sidecar_lrc(path)
    try:
        with path.open("rb") as fp:
            id3_len, emb_id3 = parse_id3v2_region(fp, 0, file_size, report)
            audio_end, emb_ape = parse_apev2_footer(fp, file_size, report)
            report.lyrics = merge_lyrics(sidecar, emb_id3 or emb_ape)

            info = _read_ape_headers(fp, id3_len, audio_end)
            if info is None:
                report.parse_error = "bad_ape_header"
                return report

            sr = info["sample_rate"]
            ch = info["channels"]
            bps = info["bps"]
            bpf = info["blocks_per_frame"]
            tf = info["total_frames"]
            fb = info["final_blocks"]
            total_samples = ((tf - 1) * bpf + fb) if tf > 0 else 0
            dur_ms = int(total_samples * 1000 // sr) if (sr > 0 and total_samples > 0) else 0
            audio_bytes = info["audio_bytes"] or max(0, audio_end - info["first_frame_off"])

            report.audio.container = "ape"
            report.audio.codec = "ape"
            report.audio.ape_version = info["version"]
            report.audio.ape_compression = info["compression"]
            report.audio.sample_rate = sr
            report.audio.channels = ch
            report.audio.bits_per_sample = bps
            report.audio.total_samples = total_samples
            report.audio.duration_ms = dur_ms
            report.audio.avg_bps = int(audio_bytes * 8000 // dur_ms) if dur_ms > 0 else 0
            # ape_stream.c decodes 1152-sample slices incrementally (64 B input margin), not full seek frames.
            report.audio.atomic_decode_block_samples = 1152
            report.audio.atomic_frame_bytes = 0
            report.audio.container_frame_samples = bpf
            report.audio.audio_data_offset = info["first_frame_off"]
            report.audio.audio_data_end = audio_end
            report.edge.leading_metadata_bytes = info["first_frame_off"]
            report.edge.has_seek_index = info["seek_count"] > 0

            # Read seektable max frame delta in Stage 1 (small table)
            if info["seek_count"] > 1 and info["seek_off"] + info["seek_count"] * 4 <= audio_end:
                cnt = min(info["seek_count"], tf if tf > 0 else info["seek_count"])
                fp.seek(info["seek_off"])
                offs = struct.unpack(f"<{cnt}I", fp.read(cnt * 4))
                max_delta = 0
                for a, b in zip(offs, offs[1:]):
                    if b > a and (b - a) > max_delta:
                        max_delta = b - a
                report.audio.max_frame_bytes = max_delta

            if has_cjk_chars(report.title + report.artist + report.album):
                report.lyrics.has_text_tags_cjk = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report


def scan_ape_stage2(report: TrackReport) -> TrackReport:
    if report.parse_error or report.audio.sample_rate <= 0:
        return report
    sr = report.audio.sample_rate
    audio_end = report.audio.audio_data_end or report.file_size
    try:
        with report.path.open("rb") as fp:
            id3_len = 0
            fp.seek(0)
            if fp.read(3) == b"ID3":
                fp.seek(0)
                hdr = fp.read(10)
                if len(hdr) == 10 and all((b & 0x80) == 0 for b in hdr[6:10]):
                    id3_len = 10 + ((hdr[6] << 21) | (hdr[7] << 14) | (hdr[8] << 7) | hdr[9])
            info = _read_ape_headers(fp, id3_len, audio_end)
            if info is None or info["seek_count"] == 0 or info["total_frames"] == 0:
                report.audio.peak_bps = report.audio.avg_bps
                report.stage2_done = True
                return report

            cnt = min(info["seek_count"], info["total_frames"])
            if info["seek_off"] + cnt * 4 > audio_end:
                report.audio.peak_bps = report.audio.avg_bps
                report.stage2_done = True
                return report
            fp.seek(info["seek_off"])
            offs = struct.unpack(f"<{cnt}I", fp.read(cnt * 4))
            bpf = info["blocks_per_frame"] or 73728
            fb = info["final_blocks"] or bpf
            if info["audio_bytes"] > 0 and offs[0] + info["audio_bytes"] <= audio_end:
                base_end = offs[0] + info["audio_bytes"]
                if base_end < audio_end:
                    report.edge.trailing_bytes = audio_end - base_end
            else:
                base_end = max(audio_end, offs[-1])

            peak_bps = report.audio.avg_bps
            peak_ms = 0
            max_fb = report.audio.max_frame_bytes
            for idx in range(cnt):
                f_start = offs[idx]
                f_end = offs[idx + 1] if idx + 1 < cnt else base_end
                f_bytes = max(0, f_end - f_start)
                f_samples = fb if idx == cnt - 1 else bpf
                if f_bytes > max_fb:
                    max_fb = f_bytes
                # Skip tiny partial final frames (< 0.5 s) so framing overhead doesn't spike EOF.
                if idx == cnt - 1 and cnt > 1 and f_samples < sr // 2:
                    continue
                bps = int(f_bytes * 8 * sr // max(1, f_samples))
                if bps > peak_bps:
                    peak_bps = bps
                    peak_ms = int(idx * bpf * 1000 // sr)

            report.audio.max_frame_bytes = max_fb
            report.audio.peak_bps = peak_bps
            report.audio.peak_at_ms = peak_ms
            report.stage2_done = True
    except OSError as exc:
        report.parse_error = f"io:{exc.errno}"
    return report

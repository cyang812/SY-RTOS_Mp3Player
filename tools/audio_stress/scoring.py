from __future__ import annotations

from .models import DeviceProfile, ProfileVerdict, StressMatrix, TrackReport


def _clamp100(value: float) -> int:
    return max(0, min(100, int(round(value))))


def _piecewise(value: float, points: tuple[tuple[float, float], ...]) -> float:
    if value <= points[0][0]:
        return points[0][1]
    for (x0, y0), (x1, y1) in zip(points, points[1:]):
        if value <= x1:
            t = (value - x0) / (x1 - x0) if x1 != x0 else 0.0
            return y0 + t * (y1 - y0)
    return points[-1][1]


_IO_BITRATE_POINTS = (
    (0.0, 0.0),
    (128_000.0, 10.0),
    (320_000.0, 25.0),
    (800_000.0, 45.0),
    (1_200_000.0, 65.0),
    (1_600_000.0, 82.0),
    (2_300_000.0, 100.0),
)


def _score_io(report: TrackReport, profile: DeviceProfile) -> tuple[int, int]:
    a = report.audio
    frame_burst_bps = 0
    if a.atomic_frame_bytes > 0 and a.atomic_decode_block_samples > 0 and a.sample_rate > 0:
        frame_burst_bps = int(a.atomic_frame_bytes * 8 * a.sample_rate / a.atomic_decode_block_samples)
    eff_bps = a.peak_bps if a.peak_bps > 0 else max(a.avg_bps, frame_burst_bps)
    if eff_bps <= 0:
        return 0, 0

    score = _piecewise(float(eff_bps), _IO_BITRATE_POINTS)
    ring_bytes = max(1, profile.ring_capacity_bytes)
    runway_ms = int(ring_bytes * 8000 / eff_bps)
    if runway_ms < 400:
        runway_bonus = _piecewise(float(runway_ms), ((150.0, 20.0), (400.0, 0.0)))
        score += runway_bonus

    if a.atomic_frame_bytes > 0:
        ratio = a.atomic_frame_bytes / ring_bytes
        if ratio > 0.5:
            burst_bonus = min(15.0, ((ratio - 0.5) / 0.4) * 15.0)
            score += burst_bonus

    return _clamp100(score), runway_ms


def _score_cpu(report: TrackReport) -> int:
    a = report.audio
    c = a.codec
    if c in ("wav_pcm8", "wav_pcm16", "aiff_pcm8", "aiff_pcm16"):
        base = 10.0
    elif c.startswith("wav_") or c.startswith("aiff_"):
        base = 20.0 if c != "wav_float" else 90.0
    elif c == "mp3":
        base = 25.0 + (5.0 if a.is_vbr else 0.0)
    elif c == "aac_lc":
        base = 38.0
    elif c == "flac":
        base = 64.0 if a.bits_per_sample >= 24 else 42.0
    elif c == "alac":
        base = 66.0 if a.bits_per_sample >= 20 else 46.0
    elif c == "ape":
        if a.ape_compression <= 1000:
            base = 55.0
        elif a.ape_compression <= 2000:
            base = 70.0
        elif a.ape_compression <= 3000:
            base = 85.0
        else:
            base = 100.0
    else:
        base = 100.0 if report.parse_error or c else 0.0

    # Sample-rate real-time deadline modifier
    if a.sample_rate > 48000:
        base += 35.0
    elif a.sample_rate == 48000:
        base += 10.0
    elif 0 < a.sample_rate <= 32000:
        base -= 5.0

    # Atomic decode block burst modifier
    bs = a.atomic_decode_block_samples
    if bs > 4608:
        base += 25.0
    elif bs >= 4097:
        base += 12.0
    elif bs >= 2048:
        base += 6.0

    if a.channels > 2:
        base += 25.0

    return _clamp100(base)


def _score_art(report: TrackReport) -> int:
    art = report.artwork
    if not art.present or art.bytes <= 0:
        return 0
    if art.progressive or (art.format == "png" and art.bit_depth > 8) or art.format == "unknown":
        return 100
    if art.bytes > 1310720:
        return 100

    kib = art.bytes / 1024.0
    if kib < 50.0:
        score = 15.0
    elif kib < 200.0:
        score = 30.0
    elif kib < 500.0:
        score = 50.0
    elif kib < 900.0:
        score = 70.0
    else:
        score = 85.0

    if art.format == "png":
        score += 15.0
    max_dim = max(art.width, art.height)
    if art.format == "png" and max_dim > 672:
        return max(95, _clamp100(score + 22.0))
    if max_dim > 1024:
        score += 22.0
    elif max_dim > 640:
        score += 16.0
    elif max_dim > 320:
        score += 8.0
    return _clamp100(score)


def _score_lyr(report: TrackReport) -> int:
    lyr = report.lyrics
    score = 0.0
    if not lyr.has_sidecar and not lyr.has_embedded:
        return 10 if lyr.has_text_tags_cjk else 0

    if lyr.has_sidecar:
        score += 20.0
    if lyr.has_embedded:
        score += 15.0

    if lyr.bytes > 65536 or lyr.expanded_entries > 256:
        return 100

    size_ratio = min(1.0, lyr.bytes / 65536.0)
    line_ratio = min(1.0, lyr.expanded_entries / 256.0)
    score += 35.0 * max(size_ratio, line_ratio)

    if lyr.multi_timestamp_lines > 0:
        score += min(10.0, lyr.multi_timestamp_lines * 2.0)
    if lyr.has_cjk or lyr.has_text_tags_cjk:
        score += 10.0
    if lyr.has_utf16_or_dli:
        score += 15.0
    if not lyr.valid_utf8:
        score += 20.0

    return _clamp100(score)


def _score_edge(report: TrackReport) -> int:
    e = report.edge
    art = report.artwork
    score = 0.0
    if e.trailing_bytes > 1024:
        score += 45.0
    elif e.trailing_bytes > 0:
        score += 35.0

    if not e.has_seek_index:
        if report.format == "mp3" and report.audio.is_vbr:
            score += 25.0
        elif report.format == "flac":
            score += 20.0
    if e.moov_after_mdat:
        score += 20.0

    if e.leading_metadata_bytes > 512 * 1024:
        score += 25.0
    elif e.leading_metadata_bytes > 256 * 1024:
        score += 15.0

    if art.mime_mismatch:
        score += 15.0
    if e.id3_unsync_or_ext:
        score += 15.0
    if e.id3_version == 2 or e.id3_before_flac:
        score += 25.0

    if e.path_utf8_bytes > 255:
        score += 25.0
    elif e.path_utf8_bytes > 120:
        score += 10.0

    return _clamp100(score)


def _is_beyond_mcu_audio(report: TrackReport) -> bool:
    if report.parse_error:
        return True
    a = report.audio
    if a.sample_rate <= 0 or a.channels <= 0:
        return True
    if a.sample_rate > 48000 or a.channels > 2:
        return True
    if a.codec in ("unknown", "wav_float", "wav_unsupported", "aiff_unsupported", "m4a_unsupported"):
        return True
    if a.codec == "flac" and (a.atomic_decode_block_samples > 4608 or a.bits_per_sample > 24):
        return True
    if a.codec == "alac" and a.atomic_decode_block_samples > 4096:
        return True
    if a.codec == "ape" and (a.ape_compression > 3000 or (0 < a.ape_version < 3970)):
        return True
    return False


def _classify_tier(report: TrackReport, m: StressMatrix) -> str:
    if _is_beyond_mcu_audio(report):
        return "T5"
    art_readable = report.artwork.bytes <= 1310720
    if (
        m.total >= 72
        or (m.io >= 80 and m.cpu >= 75)
        or (m.io >= 70 and m.art >= 70 and art_readable)
        or m.cpu >= 85
    ):
        return "T4"
    if m.total >= 50 or m.cpu >= 60 or m.io >= 60 or m.art >= 60:
        return "T3"
    if m.total >= 28 or m.cpu >= 35 or m.io >= 35 or m.art >= 25:
        return "T2"
    return "T1"


def _evaluate_profile(report: TrackReport, profile: DeviceProfile) -> ProfileVerdict:
    fails: list[str] = []
    warns: list[str] = []
    a = report.audio
    art = report.artwork
    lyr = report.lyrics
    e = report.edge

    if report.parse_error:
        fails.append(f"parse:{report.parse_error}")
    if e.path_utf8_bytes >= profile.max_path_bytes:
        fails.append("path:too_long")
    if profile.strict_f746_extensions and e.extension_unscanned_f746:
        fails.append("ext:unscanned")
    if profile.strict_id3_v23_v24:
        if e.id3_version not in (0, 3, 4):
            if report.format in ("mp3", "ape"):
                fails.append(f"id3:v2.{e.id3_version}_unsupported")
            else:
                warns.append(f"id3:v2.{e.id3_version}_metadata_skipped")
        if e.id3_before_flac:
            fails.append("flac:id3_prefix")

    if profile.is_generic:
        if _is_beyond_mcu_audio(report) and not report.parse_error:
            fails.append("audio:beyond_mcu")
    elif not report.parse_error:
        codecs = profile.codecs
        if a.codec in ("unknown", "wav_float", "wav_unsupported", "aiff_unsupported", "m4a_unsupported"):
            fails.append(f"audio:unsupported({a.codec})")
        elif a.codec == "mp3":
            cfg = codecs.get("mp3")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("mp3:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("mp3:rate")
        elif a.codec.startswith("wav_"):
            key = "wav_pcm16" if a.codec == "wav_pcm16" else "wav_ext"
            cfg = codecs.get(key)
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                allowed = cfg.get("allowed_codecs", [])
                if allowed and a.codec not in allowed:
                    fails.append(f"wav:codec({a.codec})")
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("wav:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("wav:rate")
        elif a.codec.startswith("aiff_"):
            cfg = codecs.get("aiff")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                allowed = cfg.get("allowed_codecs", [])
                norm = "aiff_pcm" if a.codec.startswith("aiff_pcm") else a.codec
                if allowed and norm not in allowed:
                    fails.append(f"aiff:codec({a.codec})")
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("aiff:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("aiff:rate")
                if norm == "aiff_pcm" and cfg.get("bps") and a.bits_per_sample not in cfg["bps"]:
                    fails.append("aiff:bps")
        elif a.codec == "flac":
            cfg = codecs.get("flac")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("flac:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("flac:rate")
                if cfg.get("bps") and a.bits_per_sample not in cfg["bps"]:
                    fails.append("flac:bps")
                if a.atomic_decode_block_samples < cfg.get("min_block_size", 16) or a.atomic_decode_block_samples > cfg.get("max_block_size", 4608):
                    fails.append("flac:block_size")
                if cfg.get("max_frame_bytes") and a.max_frame_bytes > cfg["max_frame_bytes"]:
                    fails.append("flac:frame_bytes")
        elif a.codec == "aac_lc":
            cfg = codecs.get("aac_lc")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("m4a:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("m4a:rate")
                if not cfg.get("allow_960_frame", False) and a.aac_frame_len == 960:
                    fails.append("m4a:aac_960")
                if cfg.get("max_packet_bytes") and a.max_frame_bytes > cfg["max_packet_bytes"]:
                    fails.append("m4a:packet_bytes")
        elif a.codec == "alac":
            cfg = codecs.get("alac")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("m4a:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("m4a:rate")
                if cfg.get("bps") and a.bits_per_sample not in cfg["bps"]:
                    fails.append("m4a:alac_bps")
                if cfg.get("max_frame_length") and a.atomic_decode_block_samples > cfg["max_frame_length"]:
                    fails.append("m4a:alac_frame_len")
                if cfg.get("max_packet_bytes") and a.max_frame_bytes > cfg["max_packet_bytes"]:
                    fails.append("m4a:packet_bytes")
        elif a.codec == "ape":
            cfg = codecs.get("ape")
            if cfg is None and profile.fallback_generic_codecs:
                if _is_beyond_mcu_audio(report):
                    fails.append("audio:beyond_mcu")
            elif cfg:
                if cfg.get("min_version") and 0 < a.ape_version < cfg["min_version"]:
                    fails.append("ape:version<3970")
                if cfg.get("max_compression") and a.ape_compression > cfg["max_compression"]:
                    fails.append(f"ape:compression>{cfg['max_compression']}")
                if cfg.get("channels") and a.channels not in cfg["channels"]:
                    fails.append("ape:channels")
                if cfg.get("rates") and a.sample_rate not in cfg["rates"]:
                    fails.append("ape:rate")
                if cfg.get("bps") and a.bits_per_sample not in cfg["bps"]:
                    fails.append("ape:bps")
        else:
            fails.append(f"audio:unsupported({a.codec or 'unknown'})")

    # Artwork warnings (nonfatal to audio playback)
    acfg = profile.artwork
    if art.present:
        if acfg.get("max_bytes") and art.bytes > acfg["max_bytes"]:
            warns.append("art:bytes>limit")
        if art.format == "png":
            if acfg.get("max_png_dim") and max(art.width, art.height) > acfg["max_png_dim"]:
                warns.append(f"art:png>{acfg['max_png_dim']}px")
            if acfg.get("max_png_bit_depth") and art.bit_depth > acfg["max_png_bit_depth"]:
                warns.append("art:png_bit_depth")
        elif art.format == "jpeg":
            if not acfg.get("allow_progressive_jpeg", False) and art.progressive:
                warns.append("art:jpeg_progressive")
            if acfg.get("max_jpeg_dim") and max(art.width, art.height) > acfg["max_jpeg_dim"]:
                warns.append(f"art:jpeg>{acfg['max_jpeg_dim']}px")
        elif art.format == "unknown":
            warns.append("art:unknown_format")
        if profile.strict_flac_mime and art.flac_mime_non_canonical:
            warns.append("art:flac_mime_case")
    if profile.strict_id3_v23_v24 and e.id3_unsync_or_ext:
        warns.append("id3:unsync_or_ext")

    # Lyrics warnings
    lcfg = profile.lyrics
    if lyr.has_sidecar or lyr.has_embedded:
        if lcfg.get("require_utf8", True) and not lyr.valid_utf8:
            warns.append("lyr:invalid_utf8")
        if lcfg.get("max_bytes") and lyr.bytes > lcfg["max_bytes"]:
            warns.append("lyr:bytes>limit")
        if lcfg.get("max_lines") and lyr.expanded_entries > lcfg["max_lines"]:
            warns.append("lyr:lines>limit")
        if lcfg.get("max_line_bytes") and lyr.max_line_bytes > lcfg["max_line_bytes"]:
            warns.append("lyr:line_too_long")
        if lcfg.get("max_timestamps_per_line") and lyr.max_timestamps_per_line > lcfg["max_timestamps_per_line"]:
            warns.append("lyr:too_many_ts")

    if fails:
        return ProfileVerdict(status="FAIL", reasons=fails + warns)
    if warns:
        return ProfileVerdict(status="WARN", reasons=warns)
    if report.matrix.tier == "T4":
        return ProfileVerdict(status="PASS*", reasons=[])
    return ProfileVerdict(status="PASS", reasons=[])


def score_track(report: TrackReport, profile: DeviceProfile) -> TrackReport:
    io_score, runway_ms = _score_io(report, profile)
    cpu_score = _score_cpu(report)
    art_score = _score_art(report)
    lyr_score = _score_lyr(report)
    edge_score = _score_edge(report)

    weighted = (
        0.30 * io_score
        + 0.30 * cpu_score
        + 0.20 * art_score
        + 0.10 * lyr_score
        + 0.10 * edge_score
    )
    synergy_io_art = 0
    if io_score >= 55 and art_score >= 55 and report.artwork.bytes <= 1310720:
        synergy_io_art = min(10, round((io_score * art_score) / 700.0))
    synergy_io_cpu = 0
    if io_score >= 65 and cpu_score >= 65:
        synergy_io_cpu = min(5, round((io_score * cpu_score) / 1400.0))

    total = _clamp100(weighted + synergy_io_art + synergy_io_cpu)
    m = StressMatrix(
        io=io_score,
        cpu=cpu_score,
        art=art_score,
        lyr=lyr_score,
        edge=edge_score,
        synergy_io_art=synergy_io_art,
        synergy_io_cpu=synergy_io_cpu,
        total=total,
        runway_ms=runway_ms,
    )
    m.tier = _classify_tier(report, m)
    report.matrix = m
    report.verdict = _evaluate_profile(report, profile)
    return report

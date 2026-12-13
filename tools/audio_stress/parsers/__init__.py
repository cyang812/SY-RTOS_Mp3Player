from __future__ import annotations

from pathlib import Path

from ..models import TrackReport
from .ape import parse_ape_stage1, scan_ape_stage2
from .flac import parse_flac_stage1, scan_flac_stage2
from .m4a import parse_m4a_stage1, scan_m4a_stage2
from .mp3 import parse_mp3_stage1, scan_mp3_stage2
from .riff_aiff import parse_aiff_stage1, parse_wav_stage1, scan_riff_aiff_stage2


def parse_stage1(path: Path) -> TrackReport:
    ext = path.suffix.lower()
    if ext == ".flac":
        return parse_flac_stage1(path)
    if ext == ".mp3":
        return parse_mp3_stage1(path)
    if ext == ".wav":
        return parse_wav_stage1(path)
    if ext in (".aif", ".aiff", ".aifc"):
        return parse_aiff_stage1(path)
    if ext == ".m4a":
        return parse_m4a_stage1(path)
    if ext == ".ape":
        return parse_ape_stage1(path)
    report = TrackReport(path=path, format=ext.lstrip("."))
    report.parse_error = f"unsupported_ext:{ext}"
    return report


def run_stage2(report: TrackReport) -> TrackReport:
    if report.parse_error:
        return report
    if report.format == "flac":
        return scan_flac_stage2(report)
    if report.format == "mp3":
        return scan_mp3_stage2(report)
    if report.format in ("wav", "aiff"):
        return scan_riff_aiff_stage2(report)
    if report.format == "m4a":
        return scan_m4a_stage2(report)
    if report.format == "ape":
        return scan_ape_stage2(report)
    report.stage2_done = True
    return report

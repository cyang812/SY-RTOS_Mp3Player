from __future__ import annotations

import argparse
import os
import sys
from collections import Counter, defaultdict
from pathlib import Path

from .export import copy_selected_tracks, format_table, write_csv, write_json, write_m3u8
from .models import DeviceProfile, SUPPORTED_EXTENSIONS, TIER_ORDER, TrackReport, VERDICT_ORDER
from .parsers import parse_stage1, run_stage2
from .profiles import load_profile
from .scoring import score_track

_EXT_TO_FORMAT = {
    ".mp3": "mp3",
    ".wav": "wav",
    ".aif": "aiff",
    ".aiff": "aiff",
    ".aifc": "aiff",
    ".flac": "flac",
    ".m4a": "m4a",
    ".ape": "ape",
}


def _discover_files(paths: list[Path], formats: set[str] | None) -> list[Path]:
    found: list[Path] = []
    seen: set[Path] = set()
    for root in paths:
        if root.is_file():
            ext = root.suffix.lower()
            if ext in SUPPORTED_EXTENSIONS:
                fmt = _EXT_TO_FORMAT[ext]
                if formats is None or fmt in formats:
                    rp = root.resolve()
                    if rp not in seen:
                        seen.add(rp)
                        found.append(root)
        elif root.is_dir():
            for dirpath, dirnames, filenames in os.walk(root):
                dirnames.sort()
                for fname in sorted(filenames):
                    p = Path(dirpath) / fname
                    ext = p.suffix.lower()
                    if ext not in SUPPORTED_EXTENSIONS:
                        continue
                    fmt = _EXT_TO_FORMAT[ext]
                    if formats is not None and fmt not in formats:
                        continue
                    rp = p.resolve()
                    if rp not in seen:
                        seen.add(rp)
                        found.append(p)
    found.sort(key=lambda x: str(x).lower())
    return found


def _sort_value(rep: TrackReport, sort_key: str) -> tuple[int, int, str]:
    m = rep.matrix
    if sort_key == "io":
        primary = m.io
    elif sort_key == "cpu":
        primary = m.cpu
    elif sort_key == "art":
        primary = m.art
    elif sort_key == "lyr":
        primary = m.lyr
    elif sort_key == "edge":
        primary = m.edge
    elif sort_key == "bitrate":
        primary = rep.audio.peak_bps or rep.audio.avg_bps
    elif sort_key == "cover":
        primary = rep.artwork.bytes
    else:
        primary = m.total
    return (-primary, -m.total, str(rep.path).lower())


def analyze_paths(
    paths: list[Path],
    profile: DeviceProfile,
    formats: set[str] | None = None,
    deep_top: int = 20,
    sort_key: str = "total",
    tiers: set[str] | None = None,
    verdicts: set[str] | None = None,
    per_format: int | None = None,
    top: int | None = None,
) -> tuple[list[TrackReport], list[TrackReport]]:
    files = _discover_files(paths, formats)
    all_reports: list[TrackReport] = []

    # Stage 1: fast header/metadata matrix pass
    for p in files:
        try:
            rep = parse_stage1(p)
        except Exception as exc:  # noqa: BLE001 — never crash a batch scan on malformed media
            rep = TrackReport(path=p, format=_EXT_TO_FORMAT.get(p.suffix.lower(), ""), parse_error=f"unexpected:{type(exc).__name__}")
        score_track(rep, profile)
        all_reports.append(rep)

    # Stage 2: deep frame scan on Top-K candidates (exclude FAIL by default unless user explicitly asks for FAIL/T5)
    if deep_top != 0 and all_reports:
        include_fail_in_deep = bool(
            (verdicts is not None and "FAIL" in verdicts)
            or (tiers is not None and "T5" in tiers)
        )
        pool = [r for r in all_reports if include_fail_in_deep or r.verdict.status != "FAIL"]
        pool.sort(key=lambda r: _sort_value(r, sort_key))
        targets = pool if deep_top < 0 else pool[:deep_top]
        for rep in targets:
            try:
                run_stage2(rep)
            except Exception as exc:  # noqa: BLE001
                rep.parse_error = f"stage2:{type(exc).__name__}"
            score_track(rep, profile)

    # Final filter, sort, and selection
    filtered = all_reports
    if tiers is not None:
        filtered = [r for r in filtered if r.matrix.tier in tiers]
    if verdicts is not None:
        filtered = [r for r in filtered if r.verdict.status in verdicts]

    filtered.sort(key=lambda r: _sort_value(r, sort_key))

    if per_format is not None and per_format > 0:
        buckets: dict[str, list[TrackReport]] = defaultdict(list)
        selected: list[TrackReport] = []
        for rep in filtered:
            if len(buckets[rep.format]) < per_format:
                buckets[rep.format].append(rep)
                selected.append(rep)
        selected.sort(key=lambda r: _sort_value(r, sort_key))
    else:
        selected = list(filtered)

    if top is not None and top > 0:
        selected = selected[:top]

    return all_reports, selected


def _parse_csv_set(raw: str | None, valid: tuple[str, ...] | set[str], upper: bool = False) -> set[str] | None:
    if not raw:
        return None
    items = set()
    for part in raw.split(","):
        tok = part.strip()
        if not tok:
            continue
        tok = tok.upper() if upper else tok.lower()
        if tok not in valid:
            raise ValueError(f"Invalid filter value '{tok}'; valid: {', '.join(sorted(valid))}")
        items.add(tok)
    return items or None


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="audio_stress_analyzer",
        description="Batch-analyze audio libraries with a 5-axis embedded-player stress matrix and T1-T5 MCU tiers.",
    )
    p.add_argument("paths", nargs="+", help="One or more audio files or directories to scan recursively.")
    p.add_argument("--profile", default="stm32f746-disco", help="Built-in profile ('stm32f746-disco', 'generic') or path to custom JSON profile.")
    p.add_argument("--deep-top", type=int, default=20, help="Stage-2 deep frame scan count (default: 20; 0 disables; -1 scans all).")
    p.add_argument("--sort", default="total", choices=("total", "io", "cpu", "art", "lyr", "edge", "bitrate", "cover"), help="Ranking sort key (default: total).")
    p.add_argument("--top", type=int, default=None, help="Limit selected/exported tracks to Top-N (terminal defaults to top 30 if omitted).")
    p.add_argument("--per-format", type=int, default=None, help="Select up to K highest-stress tracks per audio format.")
    p.add_argument("--tier", default=None, help="Comma-separated tier filter (e.g. T3,T4).")
    p.add_argument("--verdict", default=None, help="Comma-separated verdict filter (e.g. PASS*,WARN).")
    p.add_argument("--format", dest="formats", default=None, help="Comma-separated format filter (mp3,wav,aiff,flac,m4a,ape).")
    p.add_argument("--m3u8", default=None, help="Write selected tracks to UTF-8 .m3u8 playlist.")
    p.add_argument("--m3u8-paths", default="auto", choices=("auto", "relative", "absolute"), help="Path mode for .m3u8 entries (default: auto).")
    p.add_argument("--copy-to", default=None, help="Copy selected tracks (plus matching sidecar .lrc) to destination directory.")
    p.add_argument("--flat", action="store_true", help="Copy files into a flat destination folder (with _2/_3 collision suffix).")
    p.add_argument("--overwrite", action="store_true", help="Overwrite existing files in --copy-to directory.")
    p.add_argument("--dry-run", action="store_true", help="Preview --copy-to actions without writing copied files.")
    p.add_argument("--csv", default=None, help="Export full metrics & matrix to CSV.")
    p.add_argument("--json", default=None, help="Export full metrics & matrix to JSON.")
    return p


def _safe_print(text: str = "", stream=None) -> None:
    target = sys.stdout if stream is None else stream
    enc = getattr(target, "encoding", None) or "utf-8"
    safe = text.encode(enc, errors="replace").decode(enc, errors="replace")
    print(safe, file=target)


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    try:
        profile = load_profile(args.profile)
        formats = _parse_csv_set(args.formats, {"mp3", "wav", "aiff", "flac", "m4a", "ape"}, upper=False)
        tiers = _parse_csv_set(args.tier, TIER_ORDER, upper=True)
        verdicts = _parse_csv_set(args.verdict, VERDICT_ORDER, upper=True)
    except ValueError as exc:
        _safe_print(f"Error: {exc}", stream=sys.stderr)
        return 2

    scan_paths = [Path(s) for s in args.paths]
    missing = [str(p) for p in scan_paths if not p.exists()]
    if missing:
        _safe_print(f"Error: path not found: {', '.join(missing)}", stream=sys.stderr)
        return 2

    all_reports, selected = analyze_paths(
        paths=scan_paths,
        profile=profile,
        formats=formats,
        deep_top=args.deep_top,
        sort_key=args.sort,
        tiers=tiers,
        verdicts=verdicts,
        per_format=args.per_format,
        top=args.top,
    )

    copied_map: dict[Path, Path] | None = None
    if args.copy_to:
        root_dir = scan_paths[0] if (len(scan_paths) == 1 and scan_paths[0].is_dir()) else None
        copied_map = copy_selected_tracks(
            selected,
            Path(args.copy_to),
            root_dir=root_dir,
            flat=args.flat,
            overwrite=args.overwrite,
            dry_run=args.dry_run,
        )

    if not args.dry_run:
        if args.csv:
            write_csv(selected, Path(args.csv))
        if args.json:
            write_json(selected, Path(args.json), profile_name=profile.name)
        if args.m3u8:
            write_m3u8(selected, Path(args.m3u8), path_mode=args.m3u8_paths, copied_map=copied_map)

    tier_counts = Counter(r.matrix.tier for r in all_reports)
    verdict_counts = Counter(r.verdict.status for r in all_reports)
    deep_count = sum(1 for r in all_reports if r.stage2_done)
    tier_str = " ".join(f"{t}={tier_counts[t]}" for t in TIER_ORDER)
    verdict_str = " ".join(f"{v}={verdict_counts[v]}" for v in VERDICT_ORDER)

    stream_enc = getattr(sys.stdout, "encoding", None) or "utf-8"
    _safe_print(f"Profile: {profile.name} | Scanned: {len(all_reports)} | Deep-scanned: {deep_count} | Selected: {len(selected)}")
    _safe_print(f"Tiers:   {tier_str}")
    _safe_print(f"Verdict: {verdict_str}")
    if selected:
        _safe_print()
        display_limit = args.top if args.top is not None else 30
        _safe_print(format_table(selected, limit=display_limit, stream_encoding=stream_enc))
        if display_limit > 0 and len(selected) > display_limit:
            _safe_print(f"... ({len(selected) - display_limit} more selected tracks omitted; use --top to show more)")
    if args.copy_to and copied_map is not None:
        prefix = "[DRY-RUN] Would copy" if args.dry_run else "Copied"
        _safe_print(f"\n{prefix} {len(copied_map)} track(s) (+ matching .lrc sidecars) to {args.copy_to}")
    if args.m3u8:
        _safe_print(f"{'[DRY-RUN] Would write' if args.dry_run else 'Wrote'} M3U8 playlist: {args.m3u8}")
    if args.csv:
        _safe_print(f"{'[DRY-RUN] Would write' if args.dry_run else 'Wrote'} CSV report:    {args.csv}")
    if args.json:
        _safe_print(f"{'[DRY-RUN] Would write' if args.dry_run else 'Wrote'} JSON report:   {args.json}")
    return 0

from __future__ import annotations

import csv
import dataclasses
import json
import os
import shutil
import unicodedata
from pathlib import Path

from .models import TrackReport


def format_ms(ms: int | None) -> str:
    if ms is None or ms < 0:
        return "-"
    sec = ms // 1000
    return f"{sec // 60:02d}:{sec % 60:02d}"


def _display_width(text: str) -> int:
    w = 0
    for ch in text:
        w += 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
    return w


def _pad_right(text: str, width: int) -> str:
    cur = 0
    out: list[str] = []
    for ch in text:
        cw = 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
        if cur + cw > width:
            if width >= 2:
                while out and cur + 1 > width:
                    prev = out.pop()
                    cur -= 2 if unicodedata.east_asian_width(prev) in ("W", "F") else 1
                out.append("~")
                cur += 1
            break
        out.append(ch)
        cur += cw
    return "".join(out) + (" " * max(0, width - cur))


def _summarize_tags(rep: TrackReport) -> str:
    parts: list[str] = []
    a = rep.audio
    if rep.parse_error:
        return f"[ERR:{rep.parse_error}]"
    if a.sample_rate:
        sr_str = f"{a.sample_rate / 1000:.1f}k".replace(".0k", "k")
        bits_str = f"/{a.bits_per_sample}b" if a.bits_per_sample else ""
        parts.append(f"{sr_str}{bits_str}")
    eff_bps = a.peak_bps or a.avg_bps
    if eff_bps >= 1_000_000:
        parts.append(f"{eff_bps / 1_000_000:.2f}M")
    elif eff_bps > 0:
        parts.append(f"{eff_bps // 1000}k")
    if a.codec == "flac" and a.atomic_decode_block_samples >= 2048:
        parts.append(f"{a.atomic_decode_block_samples}bs")
    elif a.codec == "ape" and a.ape_compression:
        parts.append(f"c{a.ape_compression}")
    elif a.codec == "alac":
        parts.append("ALAC")
    elif a.codec == "aac_lc":
        parts.append("AAC")
    elif a.is_vbr:
        parts.append("VBR")

    art = rep.artwork
    if art.present:
        kib = art.bytes // 1024
        fmt = art.format.upper() if art.format else "IMG"
        dim = f" {art.width}x{art.height}" if (art.width and art.height) else ""
        prog = " PROG" if art.progressive else ""
        parts.append(f"{fmt} {kib}K{dim}{prog}")
    if rep.lyrics.has_sidecar or rep.lyrics.has_embedded:
        parts.append("+LRC" if rep.lyrics.has_sidecar else "+LYR")
    if rep.edge.trailing_bytes > 0:
        parts.append(f"+trail:{rep.edge.trailing_bytes}B")
    if rep.verdict.reasons:
        parts.append(f"{rep.verdict.status}:{','.join(rep.verdict.reasons[:3])}")
    return f"[{' '.join(parts)}]" if parts else ""


def format_table(
    reports: list[TrackReport],
    limit: int = 30,
    stream_encoding: str = "utf-8",
) -> str:
    shown = reports[:limit] if (limit is not None and limit > 0) else reports
    header = (
        f"{'Rank':>4} {'Tier':<4} {'Verdict':<7} {'Total':>5} | "
        f"{'IO':>3} {'CPU':>3} {'Art':>3} {'Lyr':>3} {'Edg':>3} | "
        f"{'PeakAt':>6} | Track"
    )
    sep = "-" * len(header)
    lines = [header, sep]
    for idx, rep in enumerate(shown, 1):
        m = rep.matrix
        name = _pad_right(rep.path.name, 36)
        tags = _summarize_tags(rep)
        lines.append(
            f"{idx:>4} {m.tier:<4} {rep.verdict.status:<7} {m.total:>5} | "
            f"{m.io:>3} {m.cpu:>3} {m.art:>3} {m.lyr:>3} {m.edge:>3} | "
            f"{format_ms(rep.audio.peak_at_ms):>6} | {name} {tags}".rstrip()
        )
    raw = "\n".join(lines)
    enc = stream_encoding or "utf-8"
    return raw.encode(enc, errors="replace").decode(enc, errors="replace")


def write_csv(reports: list[TrackReport], path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fieldnames = [
        "rank", "tier", "verdict", "total",
        "io", "cpu", "art", "lyr", "edge",
        "synergy_io_art", "synergy_io_cpu", "runway_ms",
        "format", "codec", "sample_rate", "channels", "bits_per_sample",
        "duration_ms", "avg_bps", "peak_bps", "peak_at", "peak_at_ms",
        "atomic_block_samples", "max_frame_bytes",
        "art_format", "art_bytes", "art_width", "art_height", "art_progressive",
        "lyrics_sidecar", "lyrics_embedded", "lyrics_bytes", "lyrics_entries",
        "trailing_bytes", "leading_meta_bytes", "reasons", "parse_error", "path",
    ]
    with path.open("w", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        for idx, rep in enumerate(reports, 1):
            writer.writerow({
                "rank": idx,
                "tier": rep.matrix.tier,
                "verdict": rep.verdict.status,
                "total": rep.matrix.total,
                "io": rep.matrix.io,
                "cpu": rep.matrix.cpu,
                "art": rep.matrix.art,
                "lyr": rep.matrix.lyr,
                "edge": rep.matrix.edge,
                "synergy_io_art": rep.matrix.synergy_io_art,
                "synergy_io_cpu": rep.matrix.synergy_io_cpu,
                "runway_ms": rep.matrix.runway_ms,
                "format": rep.format,
                "codec": rep.audio.codec,
                "sample_rate": rep.audio.sample_rate,
                "channels": rep.audio.channels,
                "bits_per_sample": rep.audio.bits_per_sample,
                "duration_ms": rep.audio.duration_ms,
                "avg_bps": rep.audio.avg_bps,
                "peak_bps": rep.audio.peak_bps,
                "peak_at": format_ms(rep.audio.peak_at_ms),
                "peak_at_ms": "" if rep.audio.peak_at_ms is None else rep.audio.peak_at_ms,
                "atomic_block_samples": rep.audio.atomic_decode_block_samples,
                "max_frame_bytes": rep.audio.max_frame_bytes,
                "art_format": rep.artwork.format,
                "art_bytes": rep.artwork.bytes,
                "art_width": rep.artwork.width,
                "art_height": rep.artwork.height,
                "art_progressive": rep.artwork.progressive,
                "lyrics_sidecar": rep.lyrics.has_sidecar,
                "lyrics_embedded": rep.lyrics.has_embedded,
                "lyrics_bytes": rep.lyrics.bytes,
                "lyrics_entries": rep.lyrics.expanded_entries,
                "trailing_bytes": rep.edge.trailing_bytes,
                "leading_meta_bytes": rep.edge.leading_metadata_bytes,
                "reasons": ";".join(rep.verdict.reasons),
                "parse_error": rep.parse_error,
                "path": str(rep.path),
            })


def write_json(reports: list[TrackReport], path: Path, profile_name: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tracks = []
    for idx, rep in enumerate(reports, 1):
        d = dataclasses.asdict(rep)
        d["rank"] = idx
        d["path"] = str(rep.path)
        d["peak_at"] = format_ms(rep.audio.peak_at_ms)
        tracks.append(d)
    payload = {
        "profile": profile_name,
        "count": len(tracks),
        "tracks": tracks,
    }
    path.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")


def copy_selected_tracks(
    reports: list[TrackReport],
    dest_dir: Path,
    root_dir: Path | None = None,
    flat: bool = False,
    overwrite: bool = False,
    dry_run: bool = False,
) -> dict[Path, Path]:
    if not dry_run:
        dest_dir.mkdir(parents=True, exist_ok=True)
    used_audio: set[tuple[Path, str]] = set()
    used_stems: set[tuple[Path, str]] = set()
    used_lrc_stems: set[tuple[Path, str]] = set()
    mapping: dict[Path, Path] = {}

    for rep in reports:
        src = rep.path
        lrc_src = src.with_suffix(".lrc")
        has_lrc = lrc_src.is_file()

        if flat or root_dir is None:
            candidate = dest_dir / src.name
        else:
            try:
                rel = src.resolve().relative_to(root_dir.resolve())
                candidate = dest_dir / rel
            except ValueError:
                candidate = dest_dir / src.name

        # Deterministic _2, _3 suffix on collision (checks both audio AND cross-format sidecar .lrc stems)
        stem = candidate.stem
        suffix = candidate.suffix
        parent = candidate.parent
        final_dst = candidate
        counter = 2
        while True:
            audio_key = (parent, final_dst.name.lower())
            stem_key = (parent, final_dst.stem.lower())
            lrc_dst = final_dst.with_suffix(".lrc")
            audio_conflict = audio_key in used_audio or (not overwrite and final_dst.exists())
            # Prevent cross-format .lrc overwrite OR cross-linking a lyrics-less track to another track's .lrc
            lrc_conflict = (
                stem_key in used_lrc_stems
                or (has_lrc and stem_key in used_stems)
                or (has_lrc and not overwrite and lrc_dst.exists())
            )
            if not audio_conflict and not lrc_conflict:
                break
            final_dst = parent / f"{stem}_{counter}{suffix}"
            counter += 1

        used_audio.add((parent, final_dst.name.lower()))
        used_stems.add((parent, final_dst.stem.lower()))
        if has_lrc:
            used_lrc_stems.add((parent, final_dst.stem.lower()))
        mapping[src] = final_dst

        if not dry_run:
            final_dst.parent.mkdir(parents=True, exist_ok=True)
            if src.resolve() != final_dst.resolve():
                shutil.copy2(src, final_dst)
            if has_lrc:
                lrc_dst = final_dst.with_suffix(".lrc")
                if lrc_src.resolve() != lrc_dst.resolve():
                    shutil.copy2(lrc_src, lrc_dst)

    return mapping


def _safe_relpath(target: Path, base: Path) -> str:
    try:
        return os.path.relpath(target, base).replace("\\", "/")
    except ValueError:
        return str(target)


def write_m3u8(
    reports: list[TrackReport],
    path: Path,
    path_mode: str = "auto",
    copied_map: dict[Path, Path] | None = None,
) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    m3u_dir = path.parent.resolve()
    lines = ["#EXTM3U"]

    for rep in reports:
        target = copied_map.get(rep.path, rep.path) if copied_map else rep.path
        resolved_target = target.resolve()
        if path_mode == "absolute":
            entry = str(resolved_target)
        elif path_mode == "relative":
            entry = _safe_relpath(resolved_target, m3u_dir)
        else:  # auto
            try:
                rel = resolved_target.relative_to(m3u_dir)
                entry = rel.as_posix()
            except ValueError:
                if copied_map:
                    entry = _safe_relpath(resolved_target, m3u_dir)
                else:
                    entry = str(resolved_target)

        dur_sec = rep.audio.duration_ms // 1000 if rep.audio.duration_ms > 0 else -1
        m = rep.matrix
        peak_hint = f" PeakAt={format_ms(rep.audio.peak_at_ms)}" if rep.audio.peak_at_ms is not None else ""
        label = (
            f"[{m.tier} {rep.verdict.status} Tot={m.total} "
            f"IO={m.io}/CPU={m.cpu}/Art={m.art}/Lyr={m.lyr}/Edg={m.edge}{peak_hint}] "
            f"{target.stem}"
        )
        lines.append(f"#EXTINF:{dur_sec},{label}")
        lines.append(entry)

    path.write_text("\n".join(lines) + "\n", encoding="utf-8")

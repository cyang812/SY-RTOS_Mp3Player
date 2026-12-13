from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

SUPPORTED_EXTENSIONS = frozenset({
    ".mp3",
    ".wav",
    ".aif",
    ".aiff",
    ".aifc",
    ".flac",
    ".m4a",
    ".ape",
})

TIER_ORDER = ("T1", "T2", "T3", "T4", "T5")
VERDICT_ORDER = ("PASS", "PASS*", "WARN", "FAIL")


@dataclass
class AudioMetrics:
    container: str = ""  # mp3, wav, aiff, flac, m4a, ape
    codec: str = ""  # mp3, wav_pcm16, wav_pcm24, wav_float, aiff_pcm, flac, aac_lc, alac, ape, unknown
    sample_rate: int = 0
    channels: int = 0
    bits_per_sample: int = 0
    duration_ms: int = 0
    avg_bps: int = 0
    peak_bps: int = 0
    peak_at_ms: int | None = None
    is_vbr: bool = False
    # Atomic decode unit vs container seek-frame (APE decodes 1152-sample slices incrementally).
    atomic_decode_block_samples: int = 0
    atomic_frame_bytes: int = 0
    container_frame_samples: int = 0
    max_frame_bytes: int = 0
    # Codec-specific fields
    aac_frame_len: int = 0
    ape_version: int = 0
    ape_compression: int = 0
    wav_format_tag: int = 0
    aiff_compression: str = ""
    audio_data_offset: int = 0
    audio_data_end: int = 0
    total_samples: int = 0


@dataclass
class ArtworkMetrics:
    present: bool = False
    format: str = ""  # jpeg, png, unknown
    bytes: int = 0
    width: int = 0
    height: int = 0
    bit_depth: int = 8
    progressive: bool = False
    declared_mime: str = ""
    mime_mismatch: bool = False
    flac_mime_non_canonical: bool = False
    picture_type: int = 0
    valid_header: bool = False


@dataclass
class LyricsMetrics:
    has_sidecar: bool = False
    has_embedded: bool = False
    sidecar_path: str = ""
    bytes: int = 0
    lines: int = 0
    expanded_entries: int = 0
    multi_timestamp_lines: int = 0
    max_timestamps_per_line: int = 0
    max_line_bytes: int = 0
    valid_utf8: bool = True
    has_cjk: bool = False
    has_utf16_or_dli: bool = False
    has_text_tags_cjk: bool = False


@dataclass
class EdgeMetrics:
    trailing_bytes: int = 0
    has_seek_index: bool = True
    moov_after_mdat: bool = False
    leading_metadata_bytes: int = 0
    id3_version: int = 0  # 0=none, 2=v2.2, 3=v2.3, 4=v2.4
    id3_unsync_or_ext: bool = False
    id3_dli_used: bool = False
    id3_before_flac: bool = False
    path_utf8_bytes: int = 0
    extension_unscanned_f746: bool = False


@dataclass
class StressMatrix:
    io: int = 0
    cpu: int = 0
    art: int = 0
    lyr: int = 0
    edge: int = 0
    synergy_io_art: int = 0
    synergy_io_cpu: int = 0
    total: int = 0
    tier: str = "T1"
    runway_ms: int = 0


@dataclass
class ProfileVerdict:
    status: str = "PASS"  # PASS, PASS*, WARN, FAIL
    reasons: list[str] = field(default_factory=list)


@dataclass
class TrackReport:
    path: Path
    file_size: int = 0
    format: str = ""  # mp3, wav, aiff, flac, m4a, ape
    title: str = ""
    artist: str = ""
    album: str = ""
    audio: AudioMetrics = field(default_factory=AudioMetrics)
    artwork: ArtworkMetrics = field(default_factory=ArtworkMetrics)
    lyrics: LyricsMetrics = field(default_factory=LyricsMetrics)
    edge: EdgeMetrics = field(default_factory=EdgeMetrics)
    matrix: StressMatrix = field(default_factory=StressMatrix)
    verdict: ProfileVerdict = field(default_factory=ProfileVerdict)
    parse_error: str = ""
    stage2_done: bool = False


@dataclass
class DeviceProfile:
    name: str
    is_generic: bool
    fallback_generic_codecs: bool
    ring_capacity_bytes: int
    max_path_bytes: int
    strict_f746_extensions: bool
    strict_id3_v23_v24: bool
    strict_flac_mime: bool
    artwork: dict[str, Any]
    lyrics: dict[str, Any]
    codecs: dict[str, dict[str, Any]]

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any

from .models import DeviceProfile

_ALLOWED_TOP_KEYS = frozenset({
    "name",
    "extends",
    "ring_capacity_bytes",
    "max_path_bytes",
    "strict_f746_extensions",
    "strict_id3_v23_v24",
    "strict_flac_mime",
    "artwork",
    "lyrics",
    "codecs",
})


def _stm32f746_disco_profile() -> DeviceProfile:
    return DeviceProfile(
        name="stm32f746-disco",
        is_generic=False,
        fallback_generic_codecs=False,
        ring_capacity_bytes=32768,
        max_path_bytes=1024,
        strict_f746_extensions=True,
        strict_id3_v23_v24=True,
        strict_flac_mime=True,
        artwork={
            "max_bytes": 1310720,
            "max_png_dim": 672,
            "max_png_bit_depth": 8,
            "max_jpeg_dim": 2048,
            "allow_progressive_jpeg": False,
        },
        lyrics={
            "max_bytes": 65536,
            "max_lines": 256,
            "max_line_bytes": 1024,
            "max_timestamps_per_line": 16,
            "require_utf8": True,
        },
        codecs={
            "mp3": {
                "rates": [8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000],
                "channels": [1, 2],
            },
            "wav_pcm16": {
                "rates": [8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000],
                "channels": [1, 2],
            },
            "wav_ext": {
                "rates": [44100, 48000],
                "channels": [1, 2],
                "bps": [8, 16, 24, 32],
                "allowed_codecs": ["wav_pcm8", "wav_pcm16", "wav_pcm24", "wav_pcm32", "wav_alaw", "wav_ulaw", "wav_ima_adpcm"],
            },
            "aiff": {
                "rates": [44100, 48000],
                "channels": [1, 2],
                "bps": [8, 16, 24, 32],
                "allowed_codecs": ["aiff_pcm", "aiff_alaw", "aiff_ulaw"],
            },
            "flac": {
                "rates": [44100, 48000],
                "channels": [1, 2],
                "bps": [8, 16, 24],
                "min_block_size": 16,
                "max_block_size": 4608,
                "max_frame_bytes": 32768,
            },
            "aac_lc": {
                "rates": [16000, 22050, 24000, 32000, 44100, 48000],
                "channels": [1, 2],
                "max_packet_bytes": 28672,
                "allow_960_frame": False,
            },
            "alac": {
                "rates": [32000, 44100, 48000],
                "channels": [1, 2],
                "bps": [8, 16, 20, 24, 32],
                "max_frame_length": 4096,
                "max_packet_bytes": 28672,
            },
            "ape": {
                "rates": [32000, 44100, 48000],
                "channels": [1, 2],
                "bps": [8, 16, 24],
                "min_version": 3970,
                "max_compression": 3000,
            },
        },
    )


def _generic_profile() -> DeviceProfile:
    return DeviceProfile(
        name="generic",
        is_generic=True,
        fallback_generic_codecs=True,
        ring_capacity_bytes=32768,
        max_path_bytes=4096,
        strict_f746_extensions=False,
        strict_id3_v23_v24=False,
        strict_flac_mime=False,
        artwork={
            "max_bytes": 1310720,
            "max_png_dim": 1024,
            "max_png_bit_depth": 8,
            "max_jpeg_dim": 4096,
            "allow_progressive_jpeg": False,
        },
        lyrics={
            "max_bytes": 65536,
            "max_lines": 512,
            "max_line_bytes": 2048,
            "max_timestamps_per_line": 32,
            "require_utf8": True,
        },
        codecs={},
    )


def _deep_merge(base: dict[str, Any], override: dict[str, Any]) -> dict[str, Any]:
    out = copy.deepcopy(base)
    for k, v in override.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = _deep_merge(out[k], v)
        else:
            out[k] = copy.deepcopy(v)
    return out


def load_profile(name_or_path: str) -> DeviceProfile:
    key = name_or_path.strip()
    if key == "stm32f746-disco":
        return _stm32f746_disco_profile()
    if key == "generic":
        return _generic_profile()

    p = Path(key)
    if not p.is_file():
        raise ValueError(f"Unknown profile or missing JSON file: {name_or_path}")

    raw = json.loads(p.read_text(encoding="utf-8"))
    if not isinstance(raw, dict):
        raise ValueError("Custom profile JSON must be an object")

    unknown = set(raw.keys()) - _ALLOWED_TOP_KEYS
    if unknown:
        raise ValueError(f"Unknown profile keys: {', '.join(sorted(unknown))}")

    extends = raw.get("extends", "generic")
    if extends == "stm32f746-disco":
        base = _stm32f746_disco_profile()
    elif extends == "generic":
        base = _generic_profile()
    else:
        raise ValueError(f"Unsupported 'extends' base profile: {extends}")

    for dict_key in ("artwork", "lyrics", "codecs"):
        if dict_key in raw and not isinstance(raw[dict_key], dict):
            raise ValueError(f"Profile field '{dict_key}' must be a JSON object")

    ring_cap = int(raw.get("ring_capacity_bytes", base.ring_capacity_bytes))
    max_path = int(raw.get("max_path_bytes", base.max_path_bytes))
    if ring_cap <= 0:
        raise ValueError("ring_capacity_bytes must be > 0")
    if max_path <= 0:
        raise ValueError("max_path_bytes must be > 0")

    return DeviceProfile(
        name=str(raw.get("name", p.stem)),
        is_generic=base.is_generic and ("codecs" not in raw),
        fallback_generic_codecs=base.fallback_generic_codecs,
        ring_capacity_bytes=ring_cap,
        max_path_bytes=max_path,
        strict_f746_extensions=bool(raw.get("strict_f746_extensions", base.strict_f746_extensions)),
        strict_id3_v23_v24=bool(raw.get("strict_id3_v23_v24", base.strict_id3_v23_v24)),
        strict_flac_mime=bool(raw.get("strict_flac_mime", base.strict_flac_mime)),
        artwork=_deep_merge(base.artwork, raw.get("artwork", {})),
        lyrics=_deep_merge(base.lyrics, raw.get("lyrics", {})),
        codecs=_deep_merge(base.codecs, raw.get("codecs", {})),
    )

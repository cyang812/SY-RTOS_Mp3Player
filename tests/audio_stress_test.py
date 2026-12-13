import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

from audio_stress.image_probe import probe_image
from audio_stress.lyrics_probe import merge_lyrics, probe_lyrics_bytes, probe_sidecar_lrc
from audio_stress.profiles import load_profile


class Task1FoundationTests(unittest.TestCase):
    def test_profiles_builtin_and_custom_extends(self):
        f746 = load_profile("stm32f746-disco")
        self.assertEqual(f746.name, "stm32f746-disco")
        self.assertEqual(f746.ring_capacity_bytes, 32768)
        self.assertEqual(f746.max_path_bytes, 1024)
        self.assertEqual(f746.artwork["max_bytes"], 1310720)
        self.assertEqual(f746.artwork["max_png_dim"], 672)
        self.assertEqual(f746.artwork["max_jpeg_dim"], 2048)
        self.assertEqual(f746.lyrics["max_bytes"], 65536)
        self.assertEqual(f746.lyrics["max_lines"], 256)
        self.assertEqual(f746.codecs["flac"]["max_block_size"], 4608)
        self.assertEqual(f746.codecs["alac"]["bps"], [8, 16, 20, 24, 32])

        gen = load_profile("generic")
        self.assertEqual(gen.name, "generic")
        self.assertEqual(gen.ring_capacity_bytes, 32768)

        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "m4.json"
            p.write_text(json.dumps({
                "name": "my-m4",
                "extends": "stm32f746-disco",
                "ring_capacity_bytes": 16384,
                "artwork": {"max_png_dim": 320},
                "codecs": {"flac": {"bps": [8, 16]}},
            }), encoding="utf-8")
            custom = load_profile(str(p))
            self.assertEqual(custom.name, "my-m4")
            self.assertEqual(custom.ring_capacity_bytes, 16384)
            self.assertEqual(custom.artwork["max_png_dim"], 320)
            self.assertEqual(custom.artwork["max_jpeg_dim"], 2048)
            self.assertEqual(custom.codecs["flac"]["bps"], [8, 16])
            self.assertEqual(custom.codecs["flac"]["max_block_size"], 4608)

            bad = Path(td) / "bad.json"
            bad.write_text(json.dumps({"unknown_key": 1}), encoding="utf-8")
            with self.assertRaises(ValueError):
                load_profile(str(bad))

    def test_image_probe_png_jpeg_progressive_and_mime_mismatch(self):
        png = (
            b"\x89PNG\r\n\x1a\n"
            + b"\x00\x00\x00\x0dIHDR"
            + (640).to_bytes(4, "big")
            + (640).to_bytes(4, "big")
            + bytes([8, 6, 0, 0, 0])
            + b"\x00\x00\x00\x00"
        )
        m = probe_image(png, declared_mime="image/jpeg", total_bytes=680706)
        self.assertEqual((m.format, m.width, m.height, m.bit_depth, m.bytes), ("png", 640, 640, 8, 680706))
        self.assertTrue(m.present)
        self.assertTrue(m.mime_mismatch)

        png16 = png[:24] + bytes([16]) + png[25:]
        m16 = probe_image(png16, declared_mime="image/png")
        self.assertEqual(m16.bit_depth, 16)
        self.assertFalse(m16.mime_mismatch)

        jpg_base = (
            b"\xff\xd8\xff\xc0\x00\x0b\x08"
            + (600).to_bytes(2, "big")
            + (800).to_bytes(2, "big")
            + b"\x03\x01\x11\x00\xff\xd9"
        )
        mb = probe_image(jpg_base, declared_mime="image/jpeg")
        self.assertEqual((mb.format, mb.width, mb.height, mb.progressive), ("jpeg", 800, 600, False))

        jpg_prog = (
            b"\xff\xd8\xff\xc2\x00\x0b\x08"
            + (600).to_bytes(2, "big")
            + (800).to_bytes(2, "big")
            + b"\x03\x01\x11\x00\xff\xd9"
        )
        mp = probe_image(jpg_prog, declared_mime="image/jpeg")
        self.assertTrue(mp.progressive)

        unknown = probe_image(b"GIF89a123456", declared_mime="image/gif")
        self.assertEqual(unknown.format, "unknown")
        self.assertTrue(unknown.present)

    def test_lyrics_probe_bom_crlf_multitimestamp_limits_and_gbk(self):
        raw = "\ufeff[offset:+150]\r\n[00:01.00][01:02.50]那女孩对我说\r\n[00:05.00]Hello\r\n".encode("utf-8")
        lm = probe_lyrics_bytes(raw, source="sidecar")
        self.assertTrue(lm.valid_utf8 and lm.has_cjk and lm.has_sidecar)
        self.assertEqual(lm.expanded_entries, 3)
        self.assertEqual(lm.multi_timestamp_lines, 1)
        self.assertEqual(lm.max_timestamps_per_line, 2)

        with tempfile.TemporaryDirectory() as td:
            audio = Path(td) / "song.flac"
            audio.write_bytes(b"")
            (Path(td) / "song.lrc").write_bytes("[00:01.00]中文歌词\r\n".encode("gbk"))
            sidecar = probe_sidecar_lrc(audio)
            self.assertIsNotNone(sidecar)
            self.assertFalse(sidecar.valid_utf8)

        many_ts = ("".join(f"[00:{i:02d}.00]" for i in range(17)) + "x\n").encode("utf-8")
        lm_ts = probe_lyrics_bytes(many_ts, source="sidecar")
        self.assertEqual(lm_ts.max_timestamps_per_line, 17)

        long_line = b"[00:01.00]" + b"a" * 1030 + b"\n"
        self.assertGreater(probe_lyrics_bytes(long_line, source="sidecar").max_line_bytes, 1024)

        emb = probe_lyrics_bytes("[00:02.00]Embedded\n".encode("utf-8"), source="embedded", encoding_hint="utf16-bom")
        merged = merge_lyrics(lm, emb)
        self.assertTrue(merged.has_sidecar and merged.has_embedded and merged.has_utf16_or_dli)


class Task2ScoringTests(unittest.TestCase):
    def test_uu_24bit_flac_ranks_t4_pass_star_above_mp3_t1(self):
        from audio_stress.models import ArtworkMetrics, AudioMetrics, EdgeMetrics, LyricsMetrics, TrackReport
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        uu = TrackReport(
            path=Path("Uu - 那女孩对我说 (完整版).flac"),
            file_size=55270000,
            format="flac",
            audio=AudioMetrics(
                container="flac",
                codec="flac",
                sample_rate=48000,
                channels=2,
                bits_per_sample=24,
                duration_ms=280555,
                avg_bps=1575804,
                peak_bps=1882333,
                atomic_decode_block_samples=4608,
                atomic_frame_bytes=23010,
                max_frame_bytes=23010,
            ),
            artwork=ArtworkMetrics(
                present=True,
                format="png",
                bytes=680706,
                width=640,
                height=640,
                bit_depth=8,
                declared_mime="image/png",
                valid_header=True,
            ),
            lyrics=LyricsMetrics(
                has_sidecar=True,
                bytes=3200,
                lines=60,
                expanded_entries=65,
                multi_timestamp_lines=3,
                max_timestamps_per_line=2,
                max_line_bytes=80,
                valid_utf8=True,
                has_cjk=True,
            ),
            edge=EdgeMetrics(
                has_seek_index=True,
                leading_metadata_bytes=682000,
                path_utf8_bytes=45,
            ),
        )
        score_track(uu, f746)
        self.assertGreaterEqual(uu.matrix.io, 90)
        self.assertGreaterEqual(uu.matrix.cpu, 82)
        self.assertGreaterEqual(uu.matrix.art, 90)
        self.assertGreaterEqual(uu.matrix.total, 88)
        self.assertEqual(uu.matrix.tier, "T4")
        self.assertEqual(uu.verdict.status, "PASS*")

        mp3 = TrackReport(
            path=Path("simple.mp3"),
            file_size=3000000,
            format="mp3",
            audio=AudioMetrics(
                container="mp3",
                codec="mp3",
                sample_rate=44100,
                channels=2,
                bits_per_sample=16,
                duration_ms=180000,
                avg_bps=128000,
                atomic_decode_block_samples=1152,
                atomic_frame_bytes=417,
                max_frame_bytes=417,
            ),
            edge=EdgeMetrics(has_seek_index=True, path_utf8_bytes=10),
        )
        score_track(mp3, f746)
        self.assertEqual(mp3.matrix.tier, "T1")
        self.assertEqual(mp3.verdict.status, "PASS")
        self.assertLessEqual(mp3.matrix.total, 25)

    def test_ape_incremental_decode_c2000_t3_c3000_t4_c4000_t5_fail(self):
        from audio_stress.models import AudioMetrics, TrackReport
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")

        def make_ape(comp: int) -> TrackReport:
            r = TrackReport(
                path=Path(f"monkey_{comp}.ape"),
                format="ape",
                audio=AudioMetrics(
                    container="ape",
                    codec="ape",
                    sample_rate=44100,
                    channels=2,
                    bits_per_sample=16,
                    avg_bps=900000,
                    atomic_decode_block_samples=1152,
                    atomic_frame_bytes=0,
                    container_frame_samples=73728,
                    max_frame_bytes=190000,
                    ape_version=3990,
                    ape_compression=comp,
                ),
            )
            return score_track(r, f746)

        c2000 = make_ape(2000)
        self.assertEqual(c2000.matrix.cpu, 70)
        self.assertEqual(c2000.matrix.tier, "T3")
        self.assertEqual(c2000.verdict.status, "PASS")

        c3000 = make_ape(3000)
        self.assertEqual(c3000.matrix.cpu, 85)
        self.assertEqual(c3000.matrix.tier, "T4")
        self.assertEqual(c3000.verdict.status, "PASS*")

        c4000 = make_ape(4000)
        self.assertEqual(c4000.matrix.tier, "T5")
        self.assertEqual(c4000.verdict.status, "FAIL")
        self.assertIn("ape:compression>3000", c4000.verdict.reasons)

    def test_verdict_precedence_and_oversized_cover_synergy(self):
        from audio_stress.models import ArtworkMetrics, AudioMetrics, TrackReport
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        big_art = TrackReport(
            path=Path("huge_cover.flac"),
            format="flac",
            audio=AudioMetrics(
                container="flac",
                codec="flac",
                sample_rate=48000,
                channels=2,
                bits_per_sample=24,
                avg_bps=1600000,
                atomic_decode_block_samples=4608,
                atomic_frame_bytes=22000,
                max_frame_bytes=22000,
            ),
            artwork=ArtworkMetrics(
                present=True,
                format="png",
                bytes=1400000,
                width=640,
                height=640,
                bit_depth=8,
                declared_mime="image/png",
                valid_header=True,
            ),
        )
        score_track(big_art, f746)
        self.assertEqual(big_art.matrix.tier, "T4")
        self.assertEqual(big_art.verdict.status, "WARN")
        self.assertIn("art:bytes>limit", big_art.verdict.reasons)
        self.assertEqual(big_art.matrix.synergy_io_art, 0)

        big_art.audio.sample_rate = 96000
        score_track(big_art, f746)
        self.assertEqual(big_art.matrix.tier, "T5")
        self.assertEqual(big_art.verdict.status, "FAIL")

    def test_generic_vs_f746_universal_tier_invariance(self):
        from audio_stress.models import AudioMetrics, TrackReport
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        gen = load_profile("generic")
        r1 = TrackReport(
            path=Path("32k.flac"),
            format="flac",
            audio=AudioMetrics(
                container="flac",
                codec="flac",
                sample_rate=32000,
                channels=2,
                bits_per_sample=16,
                avg_bps=600000,
                atomic_decode_block_samples=4096,
                atomic_frame_bytes=8000,
                max_frame_bytes=8000,
            ),
        )
        r2 = TrackReport(path=r1.path, format=r1.format, audio=AudioMetrics(**r1.audio.__dict__))
        score_track(r1, f746)
        score_track(r2, gen)
        self.assertEqual(r1.matrix, r2.matrix)
        self.assertEqual(r1.matrix.tier, "T2")
        self.assertEqual(r1.verdict.status, "FAIL")
        self.assertIn("flac:rate", r1.verdict.reasons)
        self.assertEqual(r2.verdict.status, "PASS")


def _flac_crc8(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if (crc & 0x80) else (crc << 1) & 0xFF
    return crc


def _flac_crc16(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def _syncsafe(n: int) -> bytes:
    return bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])


def _make_png_header(w: int, h: int, bit_depth: int = 8) -> bytes:
    return (
        b"\x89PNG\r\n\x1a\n"
        + b"\x00\x00\x00\x0dIHDR"
        + w.to_bytes(4, "big")
        + h.to_bytes(4, "big")
        + bytes([bit_depth, 6, 0, 0, 0])
        + b"\x00\x00\x00\x00"
    )


def _make_jpg_header(w: int, h: int, progressive: bool = False) -> bytes:
    sof = 0xC2 if progressive else 0xC0
    return (
        bytes([0xFF, 0xD8, 0xFF, sof, 0x00, 0x0B, 0x08])
        + h.to_bytes(2, "big")
        + w.to_bytes(2, "big")
        + b"\x03\x01\x11\x00\xff\xd9"
    )


def _build_synthetic_flac(
    sample_rate: int = 48000,
    channels: int = 2,
    bps: int = 24,
    block_size: int = 4608,
    frame_sizes: tuple[int, ...] = (12000, 21000),
    png_bytes: bytes | None = None,
    png_mime: str = "image/png",
    include_seektable: bool = True,
    trailing_bytes: int = 0,
    id3_prefix: bool = False,
) -> bytes:
    out = bytearray()
    if id3_prefix:
        out += b"ID3\x03\x00\x00" + _syncsafe(0)
    out += b"fLaC"

    total_samples = block_size * len(frame_sizes)
    max_frame = max(frame_sizes) if frame_sizes else 0
    si = bytearray(34)
    si[0:2] = block_size.to_bytes(2, "big")
    si[2:4] = block_size.to_bytes(2, "big")
    si[4:7] = (min(frame_sizes) if frame_sizes else 0).to_bytes(3, "big")
    si[7:10] = max_frame.to_bytes(3, "big")
    packed = (
        ((sample_rate & 0xFFFFF) << 44)
        | (((channels - 1) & 0x7) << 41)
        | (((bps - 1) & 0x1F) << 36)
        | (total_samples & 0xFFFFFFFFF)
    )
    si[10:18] = packed.to_bytes(8, "big")

    blocks: list[tuple[int, bytes]] = [(0, bytes(si))]
    if include_seektable:
        sp = (0).to_bytes(8, "big") + (0).to_bytes(8, "big") + block_size.to_bytes(2, "big")
        blocks.append((3, sp))

    # Vorbis comment
    vendor = b"test"
    c0 = "TITLE=那女孩对我说".encode("utf-8")
    vc = len(vendor).to_bytes(4, "little") + vendor + (1).to_bytes(4, "little") + len(c0).to_bytes(4, "little") + c0
    blocks.append((4, vc))

    if png_bytes is not None:
        mime_b = png_mime.encode("ascii")
        pic = (
            (3).to_bytes(4, "big")
            + len(mime_b).to_bytes(4, "big")
            + mime_b
            + (0).to_bytes(4, "big")
            + bytes(16)
            + len(png_bytes).to_bytes(4, "big")
            + png_bytes
        )
        blocks.append((6, pic))

    for idx, (btype, payload) in enumerate(blocks):
        last = 0x80 if idx == len(blocks) - 1 else 0x00
        out += bytes([last | btype]) + len(payload).to_bytes(3, "big") + payload

    bs_code = {4608: 5, 4096: 12, 1152: 3, 192: 1}[block_size]
    sr_code = {44100: 9, 48000: 10}.get(sample_rate, 0)
    ss_code = {8: 1, 16: 4, 24: 6}[bps]
    ch_code = 0 if channels == 1 else 1
    for fidx, fsize in enumerate(frame_sizes):
        hdr = bytes([
            0xFF,
            0xF8,
            (bs_code << 4) | sr_code,
            (ch_code << 4) | (ss_code << 1),
            fidx & 0x7F,
        ])
        hdr += bytes([_flac_crc8(hdr)])
        # Safe payload avoiding accidental 0xFF 0xF8/F9 sync words + real FLAC CRC-16 footer
        payload_len = max(2, fsize - len(hdr) - 2)
        body = hdr + (b"\x55" * payload_len)
        out += body + _flac_crc16(body).to_bytes(2, "big")

    if trailing_bytes > 0:
        out += b"\xFD\x0E\x15\xFA" + (b"\x33" * max(0, trailing_bytes - 4))
    return bytes(out)


def _mpeg1_l3_frame(kbps: int, sr: int = 44100, payload_prefix: bytes = b"") -> bytes:
    br_idx = {128: 9, 192: 11, 256: 13, 320: 14}[kbps]
    sr_idx = {44100: 0, 48000: 1, 32000: 2}[sr]
    frame_len = (144 * kbps * 1000) // sr
    hdr = bytes([0xFF, 0xFB, (br_idx << 4) | (sr_idx << 2), 0x00])
    body = bytearray(frame_len - 4)
    if payload_prefix:
        body[: len(payload_prefix)] = payload_prefix
    return hdr + bytes(body)


class Task3FlacMp3ParserTests(unittest.TestCase):
    def test_flac_stage1_and_stage2_peak_timestamp_and_trailing_blob(self):
        from audio_stress.parsers import parse_stage1, run_stage2

        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "uu.flac"
            png = _make_png_header(640, 640) + b"\x00" * 1000
            p.write_bytes(
                _build_synthetic_flac(
                    sample_rate=48000,
                    channels=2,
                    bps=24,
                    block_size=4608,
                    frame_sizes=(12000, 21000, 11000),
                    png_bytes=png,
                    trailing_bytes=1500,
                )
            )
            rep = parse_stage1(p)
            self.assertEqual(rep.parse_error, "")
            self.assertEqual(rep.audio.sample_rate, 48000)
            self.assertEqual(rep.audio.bits_per_sample, 24)
            self.assertEqual(rep.audio.atomic_decode_block_samples, 4608)
            self.assertEqual(rep.artwork.format, "png")
            self.assertEqual((rep.artwork.width, rep.artwork.height), (640, 640))
            self.assertTrue(rep.edge.has_seek_index)
            self.assertGreater(rep.edge.leading_metadata_bytes, 1000)

            run_stage2(rep)
            self.assertTrue(rep.stage2_done)
            self.assertGreater(rep.audio.peak_bps, rep.audio.avg_bps)
            self.assertEqual(rep.audio.max_frame_bytes, 21000)
            self.assertEqual(rep.audio.peak_at_ms, 96)
            self.assertEqual(rep.edge.trailing_bytes, 1500)

    def test_flac_id3_prefix_and_corrupt_block_bounds(self):
        from audio_stress.parsers import parse_stage1

        with tempfile.TemporaryDirectory() as td:
            p1 = Path(td) / "id3.flac"
            p1.write_bytes(_build_synthetic_flac(id3_prefix=True, frame_sizes=(1000,)))
            r1 = parse_stage1(p1)
            self.assertTrue(r1.edge.id3_before_flac)

            # Review Focus #4: block_len > file_size must exit cleanly without hang/OOM
            p2 = Path(td) / "corrupt.flac"
            p2.write_bytes(b"fLaC\x80\xFF\xFF\xFF" + b"\x00" * 20)
            r2 = parse_stage1(p2)
            self.assertNotEqual(r2.parse_error, "")

    def test_mp3_stage1_and_stage2_id3v24_vbr_xing_apic_uslt_and_trailing(self):
        from audio_stress.parsers import parse_stage1, run_stage2

        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "vbr.mp3"
            jpg = _make_jpg_header(640, 640)
            apic_payload = b"\x03image/jpeg\x00\x03\x00" + jpg
            apic_frame = b"APIC" + _syncsafe(4 + len(apic_payload)) + b"\x00\x01" + _syncsafe(len(apic_payload)) + apic_payload
            uslt_payload = b"\x03eng\x00[00:02.00]Line\n"
            uslt_frame = b"USLT" + _syncsafe(len(uslt_payload)) + b"\x00\x00" + uslt_payload
            tag_body = apic_frame + uslt_frame
            id3 = b"ID3\x04\x00\x00" + _syncsafe(len(tag_body)) + tag_body

            # Xing header at side-info offset 32 for MPEG-1 stereo (32 bytes after 4-byte header)
            xing = b"\x00" * 32 + b"Xing" + (3).to_bytes(4, "big") + (3).to_bytes(4, "big") + (2000).to_bytes(4, "big")
            f0 = _mpeg1_l3_frame(128, 44100, payload_prefix=xing)
            f1 = _mpeg1_l3_frame(320, 44100)
            f2 = _mpeg1_l3_frame(128, 44100)
            trailing = b"\xAA\xBB\xCC" * 200  # 600 B non-audio garbage before ID3v1
            id3v1 = b"TAG" + b"\x00" * 125
            p.write_bytes(id3 + f0 + f1 + f2 + trailing + id3v1)

            rep = parse_stage1(p)
            self.assertEqual(rep.parse_error, "")
            self.assertEqual((rep.audio.sample_rate, rep.audio.channels), (44100, 2))
            self.assertTrue(rep.audio.is_vbr)
            self.assertTrue(rep.edge.has_seek_index)
            self.assertEqual(rep.artwork.format, "jpeg")
            self.assertTrue(rep.lyrics.has_embedded)
            self.assertTrue(rep.edge.id3_dli_used)

            run_stage2(rep)
            self.assertTrue(rep.stage2_done)
            self.assertGreaterEqual(rep.audio.peak_bps, 320000)
            self.assertEqual(rep.audio.peak_at_ms, 26)
            self.assertEqual(rep.edge.trailing_bytes, 600)

    def test_mp3_id3v22_and_unsync_flag(self):
        from audio_stress.parsers import parse_stage1

        with tempfile.TemporaryDirectory() as td:
            p22 = Path(td) / "v22.mp3"
            p22.write_bytes(b"ID3\x02\x00\x00" + _syncsafe(0) + _mpeg1_l3_frame(128))
            r22 = parse_stage1(p22)
            self.assertEqual(r22.edge.id3_version, 2)

            puns = Path(td) / "unsync.mp3"
            puns.write_bytes(b"ID3\x03\x00\x80" + _syncsafe(0) + _mpeg1_l3_frame(128))
            runs = parse_stage1(puns)
            self.assertTrue(runs.edge.id3_unsync_or_ext)


def _riff_chunk(tag: bytes, payload: bytes) -> bytes:
    pad = b"\x00" if (len(payload) & 1) else b""
    return tag + len(payload).to_bytes(4, "little") + payload + pad


def _aiff_chunk(tag: bytes, payload: bytes, include_pad: bool = True) -> bytes:
    pad = b"\x00" if (include_pad and (len(payload) & 1)) else b""
    return tag + len(payload).to_bytes(4, "big") + payload + pad


def _ieee80_rate(rate: int) -> bytes:
    # Encode positive integer rate into 80-bit big-endian IEEE extended
    exp = 16383 + 63
    mant = rate
    while (mant & (1 << 63)) == 0:
        mant <<= 1
        exp -= 1
    return exp.to_bytes(2, "big") + mant.to_bytes(8, "big")


class Task4WavAiffParserTests(unittest.TestCase):
    def test_wav_pcm24_extensible_id3_and_ieee_float_rejection(self):
        from audio_stress.parsers import parse_stage1, run_stage2
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        with tempfile.TemporaryDirectory() as td:
            # 1. 48 kHz 24-bit stereo WAVE_FORMAT_EXTENSIBLE + LIST/INFO + embedded ID3 PNG + 512 B trailing junk
            p = Path(td) / "studio24.wav"
            guid = b"\x01\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71"
            fmt_body = (
                (0xFFFE).to_bytes(2, "little")
                + (2).to_bytes(2, "little")
                + (48000).to_bytes(4, "little")
                + (48000 * 6).to_bytes(4, "little")
                + (6).to_bytes(2, "little")
                + (24).to_bytes(2, "little")
                + (22).to_bytes(2, "little")
                + (24).to_bytes(2, "little")
                + (3).to_bytes(4, "little")
                + guid
            )
            info_body = b"INFO" + _riff_chunk(b"INAM", b"Studio 24\x00")
            png = _make_png_header(300, 300)
            apic_p = b"\x03image/png\x00\x03\x00" + png
            apic_f = b"APIC" + len(apic_p).to_bytes(4, "big") + b"\x00\x00" + apic_p
            id3_blob = b"ID3\x03\x00\x00" + _syncsafe(len(apic_f)) + apic_f
            body = (
                b"WAVE"
                + _riff_chunk(b"fmt ", fmt_body)
                + _riff_chunk(b"data", b"\x00" * (48000 * 6 // 10))
                + _riff_chunk(b"LIST", info_body)
                + _riff_chunk(b"ID3 ", id3_blob)
            )
            riff = b"RIFF" + len(body).to_bytes(4, "little") + body
            p.write_bytes(riff + b"\xEE" * 512)

            rep = parse_stage1(p)
            self.assertEqual(rep.parse_error, "")
            self.assertEqual(rep.audio.codec, "wav_pcm24")
            self.assertEqual((rep.audio.sample_rate, rep.audio.bits_per_sample), (48000, 24))
            self.assertEqual(rep.title, "Studio 24")
            self.assertEqual(rep.artwork.format, "png")
            run_stage2(rep)
            self.assertEqual(rep.edge.trailing_bytes, 512)
            score_track(rep, f746)
            self.assertEqual(rep.verdict.status, "PASS")

            # 2. IEEE float (tag=3) rejected on stm32f746-disco
            pf = Path(td) / "float.wav"
            fmt_f = (
                (3).to_bytes(2, "little")
                + (2).to_bytes(2, "little")
                + (48000).to_bytes(4, "little")
                + (48000 * 8).to_bytes(4, "little")
                + (8).to_bytes(2, "little")
                + (32).to_bytes(2, "little")
            )
            bf = b"WAVE" + _riff_chunk(b"fmt ", fmt_f) + _riff_chunk(b"data", b"\x00" * 64)
            pf.write_bytes(b"RIFF" + len(bf).to_bytes(4, "little") + bf)
            rf = score_track(parse_stage1(pf), f746)
            self.assertEqual(rf.audio.codec, "wav_float")
            self.assertEqual(rf.matrix.tier, "T5")
            self.assertEqual(rf.verdict.status, "FAIL")

    def test_aiff_aifc_ieee80_rate_odd_eof_and_aifc_extension(self):
        from audio_stress.parsers import parse_stage1
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        gen = load_profile("generic")
        with tempfile.TemporaryDirectory() as td:
            comm = (
                (2).to_bytes(2, "big")
                + (4800).to_bytes(4, "big")
                + (24).to_bytes(2, "big")
                + _ieee80_rate(48000)
                + b"sowt\x00"
            )
            ssnd = (0).to_bytes(8, "big") + b"\x00" * (4800 * 6)
            # Review Focus #4: odd-length chunk at EOF without pad byte must not loop or fail
            odd_eof = _aiff_chunk(b"ANNO", b"abc", include_pad=False)
            body = b"AIFC" + _aiff_chunk(b"COMM", comm) + _aiff_chunk(b"SSND", ssnd) + odd_eof
            raw = b"FORM" + len(body).to_bytes(4, "big") + body

            p_aiff = Path(td) / "master.aiff"
            p_aiff.write_bytes(raw)
            r_aiff = score_track(parse_stage1(p_aiff), f746)
            self.assertEqual(r_aiff.parse_error, "")
            self.assertEqual((r_aiff.audio.sample_rate, r_aiff.audio.bits_per_sample), (48000, 24))
            self.assertEqual(r_aiff.verdict.status, "PASS")

            p_aifc = Path(td) / "master.aifc"
            p_aifc.write_bytes(raw)
            r_f746 = score_track(parse_stage1(p_aifc), f746)
            self.assertEqual(r_f746.verdict.status, "FAIL")
            self.assertIn("ext:unscanned", r_f746.verdict.reasons)
            r_gen = score_track(parse_stage1(p_aifc), gen)
            self.assertEqual(r_gen.verdict.status, "PASS")


def _mp4_box(btype: bytes, payload: bytes) -> bytes:
    return (8 + len(payload)).to_bytes(4, "big") + btype + payload


def _build_synthetic_m4a_alac(
    sample_rate: int = 48000,
    bps: int = 24,
    frame_len: int = 4096,
    pkt_sizes: tuple[int, ...] = (8000,) * 8 + (22000,) + (8000,) * 3,
    moov_after_mdat: bool = True,
    png_bytes: bytes | None = None,
    lyrics_text: str | None = None,
) -> bytes:
    ftyp = _mp4_box(b"ftyp", b"M4A \x00\x00\x00\x00isom")
    # ALAC magic cookie (24 B inside alac fullbox: 4B ver/flags + 24B cookie)
    cookie = (
        frame_len.to_bytes(4, "big")
        + bytes([0, bps, 40, 10, 14, 2])
        + (0).to_bytes(2, "big")
        + max(pkt_sizes).to_bytes(4, "big")
        + (1200000).to_bytes(4, "big")
        + sample_rate.to_bytes(4, "big")
    )
    alac_sub = _mp4_box(b"alac", b"\x00\x00\x00\x00" + cookie)
    # SampleEntry: 6B reserved + 2B data_ref + 8B reserved + 2B ch + 2B ss + 4B predef + 4B sr<<16 = 28B
    entry_hdr = bytes(16) + (2).to_bytes(2, "big") + (bps).to_bytes(2, "big") + bytes(4) + (sample_rate << 16).to_bytes(4, "big")
    alac_entry = _mp4_box(b"alac", entry_hdr + alac_sub)
    stsd = _mp4_box(b"stsd", b"\x00\x00\x00\x00" + (1).to_bytes(4, "big") + alac_entry)
    stts = _mp4_box(
        b"stts",
        b"\x00\x00\x00\x00" + (1).to_bytes(4, "big") + len(pkt_sizes).to_bytes(4, "big") + frame_len.to_bytes(4, "big"),
    )
    stsz = _mp4_box(
        b"stsz",
        b"\x00\x00\x00\x00"
        + (0).to_bytes(4, "big")
        + len(pkt_sizes).to_bytes(4, "big")
        + b"".join(s.to_bytes(4, "big") for s in pkt_sizes),
    )
    stbl = _mp4_box(b"stbl", stsd + stts + stsz)
    minf = _mp4_box(b"minf", stbl)
    mdhd = _mp4_box(
        b"mdhd",
        b"\x00\x00\x00\x00" + bytes(8) + sample_rate.to_bytes(4, "big") + (frame_len * len(pkt_sizes)).to_bytes(4, "big") + bytes(4),
    )
    mdia = _mp4_box(b"mdia", mdhd + minf)
    trak = _mp4_box(b"trak", mdia)

    ilst_items = bytearray()
    if png_bytes is not None:
        data_box = _mp4_box(b"data", (14).to_bytes(4, "big") + (0).to_bytes(4, "big") + png_bytes)
        ilst_items += _mp4_box(b"covr", data_box)
    if lyrics_text is not None:
        data_box = _mp4_box(b"data", (1).to_bytes(4, "big") + (0).to_bytes(4, "big") + lyrics_text.encode("utf-8"))
        ilst_items += _mp4_box(b"\xa9lyr", data_box)
    udta = _mp4_box(b"udta", _mp4_box(b"meta", b"\x00\x00\x00\x00" + _mp4_box(b"ilst", bytes(ilst_items))))
    moov = _mp4_box(b"moov", trak + udta)
    mdat = _mp4_box(b"mdat", b"\x00" * 64)
    return ftyp + (mdat + moov if moov_after_mdat else moov + mdat)


def _build_synthetic_m4a_aac(sample_rate: int = 44100, channels: int = 2, frame_960: bool = False) -> bytes:
    ftyp = _mp4_box(b"ftyp", b"M4A \x00\x00\x00\x00isom")
    sr_idx = {48000: 3, 44100: 4, 32000: 5, 24000: 6, 22050: 7, 16000: 8}[sample_rate]
    # AudioSpecificConfig: 5b objType=2 (AAC-LC), 4b sr_idx, 4b ch, 1b frame_len_flag, 2b 0
    asc_val = (2 << 11) | (sr_idx << 7) | (channels << 3) | ((1 if frame_960 else 0) << 2)
    asc = asc_val.to_bytes(2, "big")
    # Minimal esds descriptor chain: tag 0x03 -> tag 0x04 -> tag 0x05 (ASC)
    dec_spec = bytes([0x05, len(asc)]) + asc
    dec_cfg = bytes([0x04, 13 + len(dec_spec), 0x40, 0x15, 0, 0, 0]) + (128000).to_bytes(4, "big") + (128000).to_bytes(4, "big") + dec_spec
    es_desc = bytes([0x03, 3 + len(dec_cfg), 0, 0, 0]) + dec_cfg
    esds = _mp4_box(b"esds", b"\x00\x00\x00\x00" + es_desc)
    entry_hdr = bytes(16) + channels.to_bytes(2, "big") + (16).to_bytes(2, "big") + bytes(4) + (sample_rate << 16).to_bytes(4, "big")
    mp4a = _mp4_box(b"mp4a", entry_hdr + esds)
    stsd = _mp4_box(b"stsd", b"\x00\x00\x00\x00" + (1).to_bytes(4, "big") + mp4a)
    stts = _mp4_box(b"stts", b"\x00\x00\x00\x00" + (1).to_bytes(4, "big") + (4).to_bytes(4, "big") + (960 if frame_960 else 1024).to_bytes(4, "big"))
    stsz = _mp4_box(b"stsz", b"\x00\x00\x00\x00" + (350).to_bytes(4, "big") + (4).to_bytes(4, "big"))
    moov = _mp4_box(b"moov", _mp4_box(b"trak", _mp4_box(b"mdia", _mp4_box(b"minf", _mp4_box(b"stbl", stsd + stts + stsz)))))
    return ftyp + moov + _mp4_box(b"mdat", b"\x00" * 64)


def _build_synthetic_ape(
    version: int = 3990,
    compression: int = 3000,
    sample_rate: int = 44100,
    channels: int = 2,
    bps: int = 16,
    frame_sizes: tuple[int, ...] = (120000, 260000, 110000),
    jpg_bytes: bytes | None = None,
    lyrics_text: str | None = None,
) -> bytes:
    blocks_per_frame = 73728
    final_blocks = 73728
    total_frames = len(frame_sizes)
    desc_bytes = 52
    hdr_bytes = 24
    seek_bytes = total_frames * 4
    first_frame_off = desc_bytes + hdr_bytes + seek_bytes
    seektable = bytearray()
    cur = first_frame_off
    for fs in frame_sizes:
        seektable += cur.to_bytes(4, "little")
        cur += fs

    desc = (
        b"MAC "
        + version.to_bytes(2, "little")
        + (0).to_bytes(2, "little")
        + desc_bytes.to_bytes(4, "little")
        + hdr_bytes.to_bytes(4, "little")
        + seek_bytes.to_bytes(4, "little")
        + (0).to_bytes(4, "little")
        + sum(frame_sizes).to_bytes(4, "little")
        + (0).to_bytes(4, "little")
        + (0).to_bytes(4, "little")
        + bytes(16)
    )
    assert len(desc) == desc_bytes
    ape_hdr = (
        compression.to_bytes(2, "little")
        + (0).to_bytes(2, "little")
        + blocks_per_frame.to_bytes(4, "little")
        + final_blocks.to_bytes(4, "little")
        + total_frames.to_bytes(4, "little")
        + bps.to_bytes(2, "little")
        + channels.to_bytes(2, "little")
        + sample_rate.to_bytes(4, "little")
    )
    assert len(ape_hdr) == hdr_bytes
    # Write small audio placeholder (seektable deltas still reflect realistic frame sizes)
    body = desc + ape_hdr + bytes(seektable) + b"\x00" * 128

    items = bytearray()
    item_count = 0
    if jpg_bytes is not None:
        val = b"front.jpg\x00" + jpg_bytes
        items += len(val).to_bytes(4, "little") + (0x02).to_bytes(4, "little") + b"Cover Art (Front)\x00" + val
        item_count += 1
    if lyrics_text is not None:
        val = lyrics_text.encode("utf-8")
        items += len(val).to_bytes(4, "little") + (0).to_bytes(4, "little") + b"Lyrics\x00" + val
        item_count += 1
    if item_count > 0:
        tag_size = len(items) + 32
        footer = (
            b"APETAGEX"
            + (2000).to_bytes(4, "little")
            + tag_size.to_bytes(4, "little")
            + item_count.to_bytes(4, "little")
            + (0).to_bytes(4, "little")
            + bytes(8)
        )
        body += bytes(items) + footer
    return body


class Task5M4aApeParserTests(unittest.TestCase):
    def test_m4a_alac_aac960_moov_after_mdat_and_malformed_boxes(self):
        from audio_stress.parsers import parse_stage1, run_stage2
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "alac24.m4a"
            p.write_bytes(
                _build_synthetic_m4a_alac(
                    png_bytes=_make_png_header(512, 512),
                    lyrics_text="[00:03.00]M4A lyric\n",
                )
            )
            rep = parse_stage1(p)
            self.assertEqual(rep.parse_error, "")
            self.assertEqual(rep.audio.codec, "alac")
            self.assertEqual((rep.audio.sample_rate, rep.audio.bits_per_sample), (48000, 24))
            self.assertEqual(rep.audio.atomic_decode_block_samples, 4096)
            self.assertEqual(rep.audio.atomic_frame_bytes, 22000)
            self.assertTrue(rep.edge.moov_after_mdat)
            self.assertEqual(rep.artwork.format, "png")
            self.assertTrue(rep.lyrics.has_embedded)

            run_stage2(rep)
            self.assertTrue(rep.stage2_done)
            self.assertGreater(rep.audio.peak_bps, rep.audio.avg_bps)
            self.assertGreater(rep.audio.peak_at_ms or 0, 0)

            p960 = Path(td) / "aac960.m4a"
            p960.write_bytes(_build_synthetic_m4a_aac(frame_960=True))
            r960 = score_track(parse_stage1(p960), f746)
            self.assertEqual(r960.audio.aac_frame_len, 960)
            self.assertEqual(r960.verdict.status, "FAIL")
            self.assertIn("m4a:aac_960", r960.verdict.reasons)

            # Review Focus #4: size==0 box and 64-bit largesize > file_size must terminate cleanly
            pbad = Path(td) / "weird.m4a"
            bad_largesize = (1).to_bytes(4, "big") + b"free" + (10**12).to_bytes(8, "big")
            zero_box = (0).to_bytes(4, "big") + b"mdat" + b"\x00" * 16
            pbad.write_bytes(_mp4_box(b"ftyp", b"M4A \x00\x00\x00\x00isom") + bad_largesize + zero_box)
            rbad = parse_stage1(pbad)
            self.assertNotEqual(rbad.parse_error, "")

    def test_ape_v3990_seektable_peak_and_apev2_cover_lyrics(self):
        from audio_stress.parsers import parse_stage1, run_stage2
        from audio_stress.scoring import score_track

        f746 = load_profile("stm32f746-disco")
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "high.ape"
            p.write_bytes(
                _build_synthetic_ape(
                    version=3990,
                    compression=3000,
                    jpg_bytes=_make_jpg_header(500, 500),
                    lyrics_text="[00:10.00]APE line\n",
                )
            )
            rep = parse_stage1(p)
            self.assertEqual(rep.parse_error, "")
            self.assertEqual(rep.audio.codec, "ape")
            self.assertEqual((rep.audio.ape_version, rep.audio.ape_compression), (3990, 3000))
            self.assertEqual(rep.audio.atomic_decode_block_samples, 1152)
            self.assertEqual(rep.audio.atomic_frame_bytes, 0)
            self.assertEqual(rep.artwork.format, "jpeg")
            self.assertTrue(rep.lyrics.has_embedded)

            run_stage2(rep)
            self.assertTrue(rep.stage2_done)
            self.assertGreater(rep.audio.peak_bps, 0)
            self.assertEqual(rep.audio.peak_at_ms, int(73728 * 1000 // 44100))

            score_track(rep, f746)
            self.assertEqual(rep.matrix.tier, "T4")
            self.assertEqual(rep.verdict.status, "PASS*")


class Task6ExportTests(unittest.TestCase):
    def test_table_renders_cjk_and_gbk_encoding_safely(self):
        from audio_stress.export import format_table
        from audio_stress.models import ArtworkMetrics, AudioMetrics, StressMatrix, ProfileVerdict, TrackReport

        # Review Focus #2: CJK + non-GBK symbol (e.g. emoji) must encode cleanly under gbk
        rep = TrackReport(
            path=Path("Uu - 那女孩对我说 \U0001F3B5.flac"),
            format="flac",
            audio=AudioMetrics(
                container="flac",
                codec="flac",
                sample_rate=48000,
                channels=2,
                bits_per_sample=24,
                avg_bps=1575804,
                peak_bps=1882333,
                peak_at_ms=102000,
                atomic_decode_block_samples=4608,
            ),
            artwork=ArtworkMetrics(present=True, format="png", bytes=680706, width=640, height=640),
            matrix=StressMatrix(io=95, cpu=86, art=93, lyr=45, edge=25, total=95, tier="T4", runway_ms=139),
            verdict=ProfileVerdict(status="PASS*", reasons=[]),
        )
        txt = format_table([rep], limit=10, stream_encoding="gbk")
        txt.encode("gbk")  # must not raise UnicodeEncodeError
        self.assertIn("T4", txt)
        self.assertIn("PASS*", txt)
        self.assertIn("01:42", txt)
        self.assertIn("那女孩对我说", txt)

    def test_copy_to_flat_collision_renames_audio_and_lrc_together_and_m3u8_uses_copied_posix_paths(self):
        from audio_stress.export import copy_selected_tracks, write_m3u8
        from audio_stress.models import AudioMetrics, LyricsMetrics, ProfileVerdict, StressMatrix, TrackReport

        # Review Focus #3: duplicate basenames across subdirs with sidecar .lrc
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "src"
            a_dir = root / "AlbumA"
            b_dir = root / "AlbumB"
            dest = Path(td) / "pack"
            a_dir.mkdir(parents=True)
            b_dir.mkdir(parents=True)

            f_a = a_dir / "01.flac"
            f_b = b_dir / "01.flac"
            f_a.write_bytes(b"AUDIO_A")
            f_b.write_bytes(b"AUDIO_B")
            (a_dir / "01.lrc").write_text("[00:01.00]Lyric A\n", encoding="utf-8")
            (b_dir / "01.lrc").write_text("[00:01.00]Lyric B\n", encoding="utf-8")

            r_a = TrackReport(
                path=f_a,
                format="flac",
                audio=AudioMetrics(duration_ms=180000, peak_at_ms=45000),
                lyrics=LyricsMetrics(has_sidecar=True, sidecar_path=str(a_dir / "01.lrc")),
                matrix=StressMatrix(io=90, cpu=85, art=80, lyr=40, edge=20, total=88, tier="T4"),
                verdict=ProfileVerdict(status="PASS*"),
            )
            r_b = TrackReport(
                path=f_b,
                format="flac",
                audio=AudioMetrics(duration_ms=200000, peak_at_ms=60000),
                lyrics=LyricsMetrics(has_sidecar=True, sidecar_path=str(b_dir / "01.lrc")),
                matrix=StressMatrix(io=80, cpu=75, art=60, lyr=30, edge=10, total=76, tier="T4"),
                verdict=ProfileVerdict(status="PASS*"),
            )

            copied = copy_selected_tracks([r_a, r_b], dest, root_dir=root, flat=True)
            self.assertEqual(copied[f_a], dest / "01.flac")
            self.assertEqual(copied[f_b], dest / "01_2.flac")
            self.assertEqual((dest / "01.flac").read_bytes(), b"AUDIO_A")
            self.assertEqual((dest / "01_2.flac").read_bytes(), b"AUDIO_B")
            self.assertIn("Lyric A", (dest / "01.lrc").read_text(encoding="utf-8"))
            self.assertIn("Lyric B", (dest / "01_2.lrc").read_text(encoding="utf-8"))

            m3u = dest / "torture.m3u8"
            write_m3u8([r_a, r_b], m3u, path_mode="auto", copied_map=copied)
            lines = m3u.read_text(encoding="utf-8").splitlines()
            self.assertEqual(lines[0], "#EXTM3U")
            self.assertTrue(any("#EXTINF:180," in ln and "T4" in ln and "00:45" in ln for ln in lines))
            path_lines = [ln for ln in lines if not ln.startswith("#")]
            self.assertEqual(path_lines, ["01.flac", "01_2.flac"])
            self.assertTrue(all("\\" not in ln for ln in path_lines))

    def test_csv_and_json_export_roundtrip(self):
        import csv
        from audio_stress.export import write_csv, write_json
        from audio_stress.models import AudioMetrics, ProfileVerdict, StressMatrix, TrackReport

        with tempfile.TemporaryDirectory() as td:
            rep = TrackReport(
                path=Path(td) / "demo.flac",
                file_size=12345,
                format="flac",
                audio=AudioMetrics(codec="flac", sample_rate=48000, channels=2, bits_per_sample=24, peak_bps=1800000, peak_at_ms=55000),
                matrix=StressMatrix(io=92, cpu=86, art=70, lyr=40, edge=15, total=87, tier="T4", runway_ms=145),
                verdict=ProfileVerdict(status="PASS*", reasons=[]),
            )
            csv_p = Path(td) / "out.csv"
            json_p = Path(td) / "out.json"
            write_csv([rep], csv_p)
            write_json([rep], json_p, profile_name="stm32f746-disco")

            with csv_p.open("r", encoding="utf-8", newline="") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0]["tier"], "T4")
            self.assertEqual(rows[0]["verdict"], "PASS*")
            self.assertEqual(rows[0]["io"], "92")
            self.assertEqual(rows[0]["peak_at"], "00:55")

            data = json.loads(json_p.read_text(encoding="utf-8"))
            self.assertEqual(data["profile"], "stm32f746-disco")
            self.assertEqual(data["count"], 1)
            self.assertEqual(data["tracks"][0]["matrix"]["total"], 87)


class Task7CliEndToEndTests(unittest.TestCase):
    def _populate_sample_library(self, lib: Path) -> None:
        lib.mkdir(parents=True, exist_ok=True)
        # 1. Playable T4 torture FLAC (Uu-like: 48 kHz 24-bit 4608bs + 640x640 PNG + sidecar .lrc + trailing bytes)
        png = _make_png_header(640, 640) + b"\x00" * (600 * 1024)
        (lib / "uu_torture.flac").write_bytes(
            _build_synthetic_flac(
                sample_rate=48000,
                channels=2,
                bps=24,
                block_size=4608,
                frame_sizes=(14000, 22000, 13000),
                png_bytes=png,
                trailing_bytes=800,
            )
        )
        (lib / "uu_torture.lrc").write_text("[00:01.00]那女孩对我说\n[00:05.00]副歌\n", encoding="utf-8")

        # 2. T5 / FAIL Hi-Res 96 kHz FLAC (high Stage-1 score, must NOT steal --deep-top 1 slot)
        (lib / "hires_96k.flac").write_bytes(
            _build_synthetic_flac(
                sample_rate=96000,
                channels=2,
                bps=24,
                block_size=4608,
                frame_sizes=(20000, 25000),
                png_bytes=png,
            )
        )

        # 3. Simple T1 MP3
        (lib / "simple.mp3").write_bytes(_mpeg1_l3_frame(128) * 3)

        # 4. Playable T4 APE c3000
        (lib / "monkey_high.ape").write_bytes(_build_synthetic_ape(compression=3000))

        # 5. Review Focus #1: zero-byte + truncated corrupt files must not abort batch scan
        (lib / "broken_zero.flac").write_bytes(b"")
        (lib / "broken_trunc.mp3").write_bytes(b"ID3\x03\x00\x00\x00\x00")

    def test_two_stage_excludes_fail_from_deep_top_rescores_and_exports_all(self):
        from audio_stress.cli import main

        with tempfile.TemporaryDirectory() as td:
            lib = Path(td) / "lib"
            out_dir = Path(td) / "staged"
            m3u_p = out_dir / "test_pack.m3u8"
            json_p = Path(td) / "report.json"
            csv_p = Path(td) / "report.csv"
            self._populate_sample_library(lib)

            rc = main([
                str(lib),
                "--deep-top", "1",
                "--per-format", "2",
                "--copy-to", str(out_dir),
                "--m3u8", str(m3u_p),
                "--json", str(json_p),
                "--csv", str(csv_p),
            ])
            self.assertEqual(rc, 0)
            self.assertTrue(m3u_p.is_file() and json_p.is_file() and csv_p.is_file())

            data = json.loads(json_p.read_text(encoding="utf-8"))
            by_name = {Path(t["path"]).name: t for t in data["tracks"]}
            # Playable Uu-like FLAC won the single Stage-2 slot over 96 kHz FAIL track
            self.assertIn("uu_torture.flac", by_name)
            uu = by_name["uu_torture.flac"]
            self.assertTrue(uu["stage2_done"])
            self.assertEqual(uu["audio"]["peak_at_ms"], 96)
            self.assertEqual(uu["edge"]["trailing_bytes"], 800)
            self.assertEqual(uu["matrix"]["tier"], "T4")
            self.assertEqual(uu["verdict"]["status"], "PASS*")

            # Sidecar .lrc copied alongside uu_torture.flac
            self.assertTrue((out_dir / "uu_torture.flac").is_file())
            self.assertTrue((out_dir / "uu_torture.lrc").is_file())
            # Broken files were tolerated in the batch (either in per-format selection or skipped cleanly)
            self.assertIn("uu_torture.flac", m3u_p.read_text(encoding="utf-8"))

    def test_cli_subprocess_entrypoint_and_dry_run(self):
        import subprocess

        script = Path(__file__).resolve().parents[1] / "tools" / "audio_stress_analyzer.py"
        with tempfile.TemporaryDirectory() as td:
            lib = Path(td) / "lib"
            out_dir = Path(td) / "dry_dest"
            self._populate_sample_library(lib)
            proc = subprocess.run(
                [sys.executable, str(script), str(lib), "--verdict", "PASS*", "--copy-to", str(out_dir), "--dry-run"],
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            self.assertIn("T4", proc.stdout)
            self.assertIn("PASS*", proc.stdout)
            self.assertIn("uu_torture.flac", proc.stdout)
            self.assertFalse(out_dir.exists())


if __name__ == "__main__":
    unittest.main()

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


if __name__ == "__main__":
    unittest.main()

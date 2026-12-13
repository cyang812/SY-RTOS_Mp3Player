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


if __name__ == "__main__":
    unittest.main()

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
import phase1_check as check


FRAME128 = b"\xff\xfb\x90\x00" + bytes(413)
FRAME160 = b"\xff\xfb\xa0\x00" + bytes(518)
MAP = """
os_task_stacks       0x2001'8000  0x6000 Data Lc os.o
os_idle_stack        0x2001'e000  0x2000 Data Lc os.o
CSTACK$$Base         0x2000'f000        -- Gb Linker
CSTACK$$Limit        0x2001'0000        -- Gb Linker
"""


def log_pair(played=26460288, refill=4231836, uart="NONE/0/0/0x0", decoded=22971, dma=22969):
    return (
        "[mp3] state=PLAYING fs=44100 ch=1 br=128000/160000 "
        f"decoded={decoded} played={played} dma={dma} underrun=0 sd_err=0 dec_err=0 "
        f"ring_min=2048 refill_us=19591 copy_us=19 clk=216000000 "
        f"refill_cycles={refill} copy_cycles=4104\n"
        "[fault] first=NONE/NONE:0 last=NONE/NONE:0 sd=0/0x0/0/0 "
        f"audio=0x0/0x0 i2c=0/0x0 uart={uart} uart_tx=0/0/0/0x0 uart_max_ms=3\n"
    )


class EvidenceTests(unittest.TestCase):
    def test_media_profiles_and_metadata_frame(self):
        media = check.inspect_media(FRAME128 + FRAME160)
        self.assertEqual(
            (media["sample_rate"], media["channels"], media["min_bitrate"],
             media["max_bitrate"], media["audio_frames"]), (44100, 2, 128000, 160000, 2)
        )
        self.assertEqual(media["bitrate_mode"], "variable headers")
        metadata = FRAME160[:36] + b"Info" + FRAME160[40:]
        media = check.inspect_media(metadata + FRAME128 * 2)
        self.assertEqual(media["bitrate_mode"], "constant audio headers")
        self.assertEqual(media["audio_frames"], 2)
        self.assertEqual(media["max_bitrate"], 128000)
        tagged = b"ID3\x04\x00\x00\x00\x00\x00\x00" + FRAME128 + b"TAG" + bytes(125)
        self.assertEqual(check.inspect_media(tagged)["audio_frames"], 1)

    def test_media_rejects_empty_truncated_and_unsupported_input(self):
        for data in (b"", FRAME128[:-1], b"\xff\xfb\x98\x00" + bytes(572),
                     b"ID3\x04\x00\x00\x80\x00\x00\x00" + FRAME128,
                     b"ID3\x04\xff\x00\x00\x00\x00\x00" + FRAME128):
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                check.inspect_media(data)

    def test_run_enforces_exact_timing_and_complete_zero_fault_evidence(self):
        boot = "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU\n"
        start = boot + log_pair(played=0, refill=0, decoded=2, dma=0)
        report = check.check_run(start + log_pair(), 44100, 600)
        self.assertGreaterEqual(report["sample_frames"], 26460000)
        self.assertEqual(report["max_refill_cycles"], 4231836)
        for text in (
            start + log_pair(refill=4231837),
            start + log_pair(played=26459136),
            start + log_pair(uart="TRANSMIT/1/3/0x0"),
            log_pair(),
            start + log_pair() + boot + log_pair(),
            start + log_pair() + log_pair(played=1152),
            start + log_pair().split("[fault]")[0],
            start + log_pair().replace("clk=216000000", "clk=0"),
            boot + log_pair(),
        ):
            with self.subTest(text=text[-80:]), self.assertRaises(ValueError):
                check.check_run(text, 44100, 600)

    def test_run_requires_complete_uart_evidence(self):
        start = "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU\n" + log_pair(
            played=0, refill=0, decoded=2, dma=0
        )
        final = log_pair()
        for maximum in (0, 661, 4294967295):
            with self.subTest(valid_maximum=maximum):
                report = check.check_run(
                    start + final.replace("uart_max_ms=3", f"uart_max_ms={maximum}"), 44100, 600
                )
                self.assertEqual(report["sample_frames"], 26460288)
        for tail in (
            "",
            " uart_max_ms=3",
            " uart_tx=0/0/0/0x0",
            " uart_tx=0/0/0/0x",
            " uart_tx=garbage uart_max_ms=3",
            " uart_tx=3/2/101/0x80 uart_max_ms=125",
            " uart_tx=0/0/0/0x0 uart_max_ms=",
            " uart_tx=0/0/0/0x0 uart_max_ms=garbage",
            " uart_tx=0/0/0/0x0 uart_max_ms=-1",
            " uart_tx=0/0/0/0x0 uart_max_ms=4294967296",
        ):
            with self.subTest(tail=tail), self.assertRaises(ValueError):
                check.check_run(start + final.split(" uart_tx=")[0] + tail, 44100, 600)

    def test_stack_layout_preserves_initial_and_live_frames(self):
        ranges = check.stack_layout(MAP, 0x2000FF00)
        self.assertEqual(len(ranges), 5)
        self.assertEqual(ranges[0]["paint_limit"], 0x20019FC0)
        self.assertEqual(ranges[-1]["paint_limit"], 0x2000FEC0)
        self.assertEqual(ranges[-1]["limit"], 0x20010000)
        for text, msp in (
            (MAP, 0x20000000), (MAP, 0x2000F020),
            (MAP.replace("0x6000", "0x4000"), 0x2000FF00),
            (MAP + MAP, 0x2000FF00),
        ):
            with self.subTest(msp=msp), self.assertRaises(ValueError):
                check.stack_layout(text, msp)

    def test_stack_margin_boundary_and_full_dump_required(self):
        data = b"\xa5" * 2048 + bytes(6144)
        self.assertEqual(check.check_stack(data, 8192, 64)["headroom_bytes"], 2048)
        for dump in (b"\xa5" * 2044 + bytes(6148), data[:-1], b"\x00" + data[1:]):
            with self.subTest(length=len(dump)), self.assertRaises(ValueError):
                check.check_stack(dump, 8192, 64)

    def test_pcm_requires_exact_stereo_dump(self):
        reference = b"\x01\x00\xff\xff" * 2304
        check.compare_pcm(reference, reference)
        for actual in (reference[:-1], b"\x00" + reference[1:]):
            with self.subTest(length=len(actual)), self.assertRaises(ValueError):
                check.compare_pcm(reference, actual)

    def test_iar_memory_hex_requires_checksum_addresses_and_complete_range(self):
        header = ":020000042001D9\n"
        record = ":04000000A5A5A5A568\n"
        ending = ":00000001FF\n"
        text = header + record + ending
        self.assertEqual(check.extract_memory(text, 0x20010000, 4), b"\xa5" * 4)
        for invalid, start, size in (
            (text.replace("A568", "A569"), 0x20010000, 4),
            (text, 0x20010000, 8),
            (text, 0x20010004, 4),
            (header + record + record + ending, 0x20010000, 4),
            (header + record, 0x20010000, 4),
            (header + record + ":02000004FFFFFC\n:04FFFF00A5A5A5A56A\n" + ending,
             0x20010000, 4),
        ):
            with self.subTest(size=size), self.assertRaises(ValueError):
                check.extract_memory(invalid, start, size)


if __name__ == "__main__":
    unittest.main(testRunner=unittest.TextTestRunner(stream=sys.stdout, verbosity=2))

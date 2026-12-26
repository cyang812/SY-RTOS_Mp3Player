import pathlib
import queue
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools"))
import phase1_check as check
import phase2_check
import uart_test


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


PHASE2_MAP = """
os_task_stacks       0x2001'0000  0x10000 Data Lc os.o
os_idle_stack        0x2002'0000   0x4000 Data Lc os.o
CSTACK$$Base         0x2000'f000        -- Gb Linker
CSTACK$$Limit        0x2001'0000        -- Gb Linker
"""


def phase2_snapshot(
    played=26460288,
    refill=4231836,
    uart="NONE/0/0/0x0",
    decoded=22971,
    dma=22969,
    gen=1,
    ui_frames=600,
    ui_fault=0,
    fatal_uart_err=0,
    ui_assert="-:0",
    audio_used=512,
    reader_used=2048,
    status_used=1536,
    ui_used=6144,
    idle_used=256,
    msp_used=768,
):
    return (
        log_pair(played=played, refill=refill, uart=uart, decoded=decoded, dma=dma)
        + f"[ui] gen={gen} pending=0 completed=0 frames={ui_frames} fault={ui_fault} "
        f"font=0 image=0 assert={ui_assert} fatal_uart_err={fatal_uart_err} "
        "lib_status=1 lib_tracks=8 lib_err=0 display=3/0 touch_err=0 touch_id=0x51 "
        "qspi=0 bus=0/0/0/0x0/0 bus_isr=0x0 bus_abort=0 bus_reset=0/0\n"
        f"[stack] audio={audio_used}/16384 reader={reader_used}/16384 "
        f"status={status_used}/16384 ui={ui_used}/16384 "
        f"idle={idle_used}/16384 msp={msp_used}/4096\n"
    )


class Phase2EvidenceTests(unittest.TestCase):
    def test_phase2_stack_layout_and_raw_dumps(self):
        ranges = phase2_check.stack_layout(PHASE2_MAP, 0x2000FF00)
        self.assertEqual([item["name"] for item in ranges],
                         ["audio", "reader", "status", "ui", "idle", "MSP"])
        self.assertEqual(ranges[0]["base"], 0x20010000)
        self.assertEqual(ranges[0]["limit"], 0x20014000)
        self.assertEqual(ranges[0]["paint_limit"], 0x20013FC0)
        self.assertEqual(ranges[3]["base"], 0x2001C000)
        self.assertEqual(ranges[3]["limit"], 0x20020000)
        self.assertEqual(ranges[4]["base"], 0x20020000)
        self.assertEqual(ranges[4]["limit"], 0x20024000)
        self.assertEqual(ranges[5]["paint_limit"], 0x2000FEC0)
        for bad_map, bad_msp in (
            (MAP, 0x2000FF00),
            (PHASE2_MAP, 0x2000F020),
            (PHASE2_MAP, 0x2000FF04),
            (PHASE2_MAP + PHASE2_MAP, 0x2000FF00),
        ):
            with self.subTest(msp=bad_msp), self.assertRaises(ValueError):
                phase2_check.stack_layout(bad_map, bad_msp)

        task_dump = b"\xa5" * 4096 + bytes(12288)
        msp_dump = b"\xa5" * 1024 + bytes(3072)
        self.assertEqual(phase2_check.check_stack(task_dump, 16384, 64)["headroom_bytes"], 4096)
        self.assertEqual(phase2_check.check_stack(msp_dump, 4096, 64)["headroom_bytes"], 1024)
        for bad_dump, alloc in (
            (b"\xa5" * 4092 + bytes(12292), 16384),
            (b"\xa5" * 1020 + bytes(3076), 4096),
            (b"\xa5" * 2048 + bytes(6144), 8192),
        ):
            with self.subTest(alloc=alloc), self.assertRaises(ValueError):
                phase2_check.check_stack(bad_dump, alloc, 64)

    def test_phase2_run_accepts_healthy_snapshots_and_track_switches(self):
        boot = (
            "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU fw=UI-VISUALS-TRACE7\n"
            "[boot] display begin\n"
            "[boot] display=ready stage=3 hal=0 qspi=0 touch_id=0x51 bus=0/0/0/0x0\n"
        )
        start = boot + phase2_snapshot(played=0, refill=0, decoded=2, dma=0, ui_frames=10)
        final = phase2_snapshot(audio_used=12288, msp_used=3072, ui_frames=610)
        report = phase2_check.check_run(start + final, 44100, 600)
        self.assertGreaterEqual(report["sample_frames"], 26460000)
        self.assertEqual(report["stack_high_water_bytes"]["audio"], 12288)
        self.assertEqual(report["stack_min_free_bytes"]["audio"], 4096)
        self.assertEqual(report["stack_high_water_bytes"]["msp"], 3072)
        self.assertEqual(report["stack_min_free_bytes"]["msp"], 1024)

        switched = (
            boot
            + phase2_snapshot(played=0, refill=0, decoded=2, dma=0, gen=1, ui_frames=10, ui_used=6000)
            + phase2_snapshot(played=13230720, decoded=11487, dma=11485, gen=1, ui_frames=310, ui_used=6144)
            + phase2_snapshot(played=13230720, decoded=11487, dma=11485, gen=2, ui_frames=610, ui_used=6400)
        )
        switched_report = phase2_check.check_run(switched, 44100, 600)
        self.assertEqual(switched_report["sample_frames"], 26461440)

    def test_phase2_run_rejects_margin_monotonicity_and_ui_fault_violations(self):
        boot = "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU fw=UI-VISUALS-TRACE7\n"
        start = boot + phase2_snapshot(played=0, refill=0, decoded=2, dma=0, ui_frames=10, ui_used=6144, msp_used=768)
        for bad in (
            start + phase2_snapshot(audio_used=12289),
            start + phase2_snapshot(ui_used=12289),
            start + phase2_snapshot(idle_used=12289),
            start + phase2_snapshot(msp_used=3073),
            start + phase2_snapshot(ui_used=6140),
            start + phase2_snapshot(msp_used=764),
            start + phase2_snapshot(ui_fault=1),
            start + phase2_snapshot(fatal_uart_err=1),
            start + phase2_snapshot(ui_assert="player_ui.c:42"),
            start + phase2_snapshot(uart="OS/1/0/0x0"),
            start + phase2_snapshot().split("[stack]")[0],
            start + log_pair(),
            start + log_pair().replace("[fault]", "[cmd] ok ping\n[fault]"),
        ):
            with self.subTest(bad=bad[-90:]), self.assertRaises(ValueError):
                phase2_check.check_run(bad, 44100, 600)

    def test_phase2_run_allows_cmd_lines_between_snapshots(self):
        boot = "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU fw=UI-VISUALS-TRACE7\n"
        start = boot + phase2_snapshot(played=0, refill=0, decoded=2, dma=0, ui_frames=10)
        final = phase2_snapshot(ui_frames=610)
        report = phase2_check.check_run(start + "[cmd] ok ping\n[cmd] ok vol value=35\n" + final, 44100, 600)
        self.assertGreaterEqual(report["sample_frames"], 26460000)

    def test_phase2_run_accepts_ui_render_telemetry_fields(self):
        boot = "[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU fw=UI-VISUALS-TRACE7\n"
        start = boot + phase2_snapshot(played=0, refill=0, decoded=2, dma=0, ui_frames=10).replace(
            "bus_reset=0/0\n", "bus_reset=0/0 frame_ms=4/9 dma2d=128 vsync=60\n"
        )
        final = phase2_snapshot(ui_frames=610).replace(
            "bus_reset=0/0\n", "bus_reset=0/0 frame_ms=4/9 dma2d=128 vsync=60\n"
        )
        report = phase2_check.check_run(start + final, 44100, 600)
        self.assertGreaterEqual(report["sample_frames"], 26460000)


class _MockBoardSerial:
    def __init__(self, *, inject_fault: bool = False) -> None:
        self._rx_out: queue.Queue[bytes] = queue.Queue()
        self._closed = False
        self._state = "STOPPED"
        self._gen = 0
        self._played = 1152
        self._screen = 1
        self._inject_fault = inject_fault
        self._tracks = [
            "0:/MP3/First Song.mp3",
            "0:/MP3/Second Song.mp3",
            "0:/MP3/\ub098 - Korean Track.mp3",
        ]

    def _emit(self, line: str) -> None:
        self._rx_out.put((line + "\r\n").encode("utf-8"))

    def readline(self) -> bytes:
        if self._closed:
            return b""
        try:
            return self._rx_out.get(timeout=0.05)
        except queue.Empty:
            if self._state == "PLAYING":
                self._played += 2304
                return (
                    f"[mp3] state=PLAYING fs=48000 ch=2 br=128000/128000 decoded=12 "
                    f"played={self._played} dma=12 underrun={'1' if self._inject_fault else '0'} "
                    "sd_err=0 dec_err=0 ring_min=2048 refill_us=1000 copy_us=10 "
                    "clk=216000000 refill_cycles=216000 copy_cycles=2160\r\n"
                ).encode("utf-8")
            return b""

    def write(self, data: bytes) -> int:
        cmd = data.decode("utf-8").strip()
        parts = cmd.split()
        verb = parts[0].lower() if parts else ""
        if verb == "ping":
            self._emit("[cmd] ok ping")
        elif verb == "status":
            self._emit(
                f"[cmd] ok status state={self._state} gen={self._gen} pending=0 completed=0 "
                f"vol=35 mute=0 eq=flat route=hp pos_ms=1000 dur_ms=60000 seekable=1 "
                f"codec=mp3 fs=48000 lib=1/{len(self._tracks)} screen={self._screen} usb=0 rx=64/0/0"
            )
        elif verb == "tracks":
            for idx, track in enumerate(self._tracks):
                self._emit(f"[cmd] item index={idx} path={track}")
            self._emit(f"[cmd] ok tracks status=1 total={len(self._tracks)} shown={len(self._tracks)} offset=0")
        elif verb == "play":
            idx = int(parts[1], 10) if len(parts) > 1 and parts[1].isdigit() else 0
            path = self._tracks[idx % len(self._tracks)]
            self._state = "PLAYING"
            self._gen += 1
            self._played = 200000 if self._gen == 1 else 1152
            self._emit(f"[cmd] ok play path={path} start_ms=0")
            self._emit(
                f"[mp3] state=PLAYING fs=48000 ch=2 br=128000/128000 decoded=10 "
                f"played={self._played} dma=10 underrun=0 sd_err=0 dec_err=0 "
                "ring_min=2048 refill_us=1000 copy_us=10 clk=216000000 "
                "refill_cycles=216000 copy_cycles=2160"
            )
            self._played += 2304
            self._emit(
                f"[mp3] state=PLAYING fs=48000 ch=2 br=128000/128000 decoded=12 "
                f"played={self._played} dma=12 underrun={'1' if self._inject_fault else '0'} "
                "sd_err=0 dec_err=0 ring_min=2048 refill_us=1000 copy_us=10 "
                "clk=216000000 refill_cycles=216000 copy_cycles=2160"
            )
            self._emit(
                "[fault] first=NONE/NONE:0 last=NONE/NONE:0 sd=0/0x0/0/0 "
                "audio=0x0/0x0 i2c=0/0x0 uart=NONE/0/0/0x0 uart_tx=0/0/0/0x0 uart_max_ms=2"
            )
        elif verb == "pause":
            self._state = "PAUSED"
            self._emit("[cmd] ok pause")
        elif verb == "resume":
            self._state = "PLAYING"
            self._emit("[cmd] ok resume")
        elif verb == "stop":
            self._state = "STOPPED"
            self._emit("[cmd] ok stop")
        elif verb == "vol":
            self._emit(f"[cmd] ok vol value={parts[1]}")
        elif verb == "mute":
            self._emit(f"[cmd] ok mute value={1 if parts[1] == 'on' else 0}")
        elif verb == "eq":
            self._emit(f"[cmd] ok eq preset={parts[1]}")
        elif verb == "route":
            self._emit(f"[cmd] ok route value={parts[1]}")
        elif verb == "screen":
            self._screen = 0 if parts[1] == "off" else 1
            self._emit(f"[cmd] ok screen on={self._screen}")
        else:
            self._emit(f"[cmd] err {verb} reason=unknown_cmd")
        return len(data)

    def flush(self) -> None:
        pass

    def close(self) -> None:
        self._closed = True


class UartControlTests(unittest.TestCase):
    def test_smoke_controls_board_and_monitors_telemetry(self):
        mock = _MockBoardSerial()
        with uart_test.BoardSession(mock, echo=False) as session:
            summary = uart_test.run_smoke_test(session, play_seconds=0.1, seed=7, switch_count=1)
        self.assertEqual(summary["total_tracks"], 3)
        self.assertEqual(len(summary["played_tracks"]), 2)
        first, second = summary["played_tracks"]
        self.assertEqual(second["index"], (first["index"] + 1) % 3)
        self.assertEqual(first["path"], mock._tracks[first["index"]])
        self.assertEqual(second["path"], mock._tracks[second["index"]])
        self.assertEqual(second["generation"], first["generation"] + 1)
        self.assertGreater(first["played_delta_frames"], 0)
        self.assertGreater(second["played_delta_frames"], 0)
        self.assertEqual(summary["played_track"], first["path"])
        self.assertEqual(summary["faults"], [])

    def test_smoke_detects_concurrent_telemetry_fault(self):
        mock = _MockBoardSerial(inject_fault=True)
        with uart_test.BoardSession(mock, echo=False) as session:
            with self.assertRaises(RuntimeError):
                uart_test.run_smoke_test(session, play_seconds=0.1, track_index=0)

    def test_session_flushes_stale_input_and_resyncs_embedded_cmd(self):
        mock = _MockBoardSerial()
        flushed = []
        mock.reset_input_buffer = lambda: flushed.append(True)
        mock._rx_out.put(b"] state=STOPPED underr[cmd] ok ping\r\n")
        with uart_test.BoardSession(mock, echo=False) as session:
            self.assertEqual(flushed, [True])
            _, positional, _, raw = session._cmd_queue.get(timeout=1.0)
            self.assertEqual(positional, ["ok", "ping"])
            self.assertEqual(raw, "[cmd] ok ping")
            res = session.send_cmd("ping", timeout=1.0)
            self.assertTrue(res.ok)
            self.assertEqual(res.command, "ping")


if __name__ == "__main__":
    unittest.main(testRunner=unittest.TextTestRunner(stream=sys.stdout, verbosity=2))

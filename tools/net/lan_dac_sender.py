#!/usr/bin/env python3
"""SY-RTOS Network DAC UDP sender (SYNA v1 protocol, port 4010).

Supports:
  --tone <hz> [--duration <s>] : zero-dependency stereo sine wave generator
  --file <path>                : native stdlib WAV (16-bit PCM) or ffmpeg pipe
  --loopback                   : Windows WASAPI loopback (pyaudiowpatch/soundcard)
  --ping-only                  : send SYNA PING probe and print SYNR reply
"""

from __future__ import annotations

import argparse
import math
import shutil
import socket
import struct
import subprocess
import sys
import time
from typing import Iterator
import wave

SYNA_MAGIC = b"SYNA"
SYNR_MAGIC = b"SYNR"
SYNA_VERSION = 1

PKT_PCM = 1
PKT_META = 2
PKT_STOP = 3
PKT_PING = 4

SYNA_HEADER = struct.Struct("<4sBBHII")
SYNR_HEADER = struct.Struct("<4sBBBBII")

DEFAULT_PORT = 4010
SUPPORTED_RATES = (32000, 44100, 48000)
MAX_PKT_FRAMES = 352
BYTES_PER_FRAME = 4
META_INTERVAL_S = 2.0

REPLY_STATES = {
    0: "IDLE",
    1: "ACTIVE",
    2: "REJECTED",
}

MAX_TITLE_BYTES = 95
MAX_ARTIST_BYTES = 63
MAX_SOURCE_BYTES = 31
MAX_META_PAYLOAD = 255


def truncate_utf8(text: str, max_bytes: int) -> bytes:
    encoded = text.encode("utf-8", errors="ignore")
    if len(encoded) <= max_bytes:
        return encoded
    cut = encoded[:max_bytes]
    while cut:
        try:
            cut.decode("utf-8")
            return cut
        except UnicodeDecodeError:
            cut = cut[:-1]
    return b""


def build_meta_payload(title: str, artist: str, source: str) -> bytes:
    t = truncate_utf8(title.replace("\x00", ""), MAX_TITLE_BYTES)
    a = truncate_utf8(artist.replace("\x00", ""), MAX_ARTIST_BYTES)
    s = truncate_utf8(source.replace("\x00", ""), MAX_SOURCE_BYTES)
    payload = t + b"\x00" + a + b"\x00" + s + b"\x00"
    if len(payload) > MAX_META_PAYLOAD:
        # Leave space for 3 NUL terminators.
        rem = MAX_META_PAYLOAD - 3
        t = truncate_utf8(title.replace("\x00", ""), min(len(t), rem))
        rem -= len(t)
        a = truncate_utf8(artist.replace("\x00", ""), min(len(a), rem))
        rem -= len(a)
        s = truncate_utf8(source.replace("\x00", ""), min(len(s), rem))
        payload = t + b"\x00" + a + b"\x00" + s + b"\x00"
    return payload


def build_packet(kind: int, seq: int, sample_rate: int, payload: bytes = b"") -> bytes:
    hdr = SYNA_HEADER.pack(SYNA_MAGIC, SYNA_VERSION, kind, 0, seq & 0xFFFFFFFF, sample_rate)
    return hdr + payload


def parse_reply(data: bytes) -> tuple[int, int, int, int] | None:
    if len(data) < SYNR_HEADER.size:
        return None
    magic, version, state, fill_pct, _reserved, active_rate, seq_echo = SYNR_HEADER.unpack_from(data)
    if magic != SYNR_MAGIC or version != SYNA_VERSION:
        return None
    return state, fill_pct, active_rate, seq_echo


def resolve_host(host: str, port: int) -> tuple[str, int]:
    infos = socket.getaddrinfo(host, port, socket.AF_INET, socket.SOCK_DGRAM)
    if not infos:
        raise OSError(f"Could not resolve IPv4 address for {host}")
    addr = infos[0][4]
    return str(addr[0]), int(addr[1])


def send_ping(sock: socket.socket, target: tuple[str, int], rate: int, seq: int) -> str:
    pkt = build_packet(PKT_PING, seq, rate)
    prev_timeout = sock.gettimeout()
    sock.settimeout(1.0)
    try:
        for attempt in range(2):
            sock.sendto(pkt, target)
            try:
                data, peer = sock.recvfrom(64)
            except TimeoutError:
                if attempt == 0:
                    continue
                break
            parsed = parse_reply(data)
            if parsed is not None:
                state, fill_pct, active_rate, seq_echo = parsed
                state_name = REPLY_STATES.get(state, f"UNKNOWN({state})")
                print(
                    f"SYNR from {peer[0]}:{peer[1]} state={state_name} "
                    f"fill={fill_pct}% active_rate={active_rate} seq={seq_echo}"
                )
                return "rejected" if state == 2 else "ok"
        print(f"WARN: no SYNR reply from {target[0]}:{target[1]}", file=sys.stderr)
        return "timeout"
    finally:
        sock.settimeout(prev_timeout)


def iter_tone_chunks(freq_hz: float, rate: int, duration_s: float) -> Iterator[bytes]:
    total_frames = max(1, int(round(rate * duration_s)))
    phase = 0.0
    step = (2.0 * math.pi * freq_hz) / float(rate)
    amp = 12000.0
    sent = 0
    while sent < total_frames:
        frames = min(MAX_PKT_FRAMES, total_frames - sent)
        buf = bytearray(frames * BYTES_PER_FRAME)
        for i in range(frames):
            sample = int(round(amp * math.sin(phase)))
            if sample > 32767:
                sample = 32767
            elif sample < -32768:
                sample = -32768
            struct.pack_into("<hh", buf, i * 4, sample, sample)
            phase += step
            if phase >= 2.0 * math.pi:
                phase -= 2.0 * math.pi
        sent += frames
        yield bytes(buf)


def iter_wav_native(path: str, rate: int) -> Iterator[bytes] | None:
    if not path.lower().endswith(".wav"):
        return None
    try:
        wf = wave.open(path, "rb")
    except (wave.Error, OSError):
        return None

    channels = wf.getnchannels()
    sampwidth = wf.getsampwidth()
    src_rate = wf.getframerate()
    comptype = wf.getcomptype()
    if comptype != "NONE" or sampwidth != 2 or channels not in (1, 2) or src_rate != rate:
        wf.close()
        return None

    def _gen() -> Iterator[bytes]:
        try:
            while True:
                raw = wf.readframes(MAX_PKT_FRAMES)
                if not raw:
                    break
                if channels == 1:
                    nframes = len(raw) // 2
                    stereo = bytearray(nframes * 4)
                    for i in range(nframes):
                        s = raw[i * 2 : i * 2 + 2]
                        stereo[i * 4 : i * 4 + 2] = s
                        stereo[i * 4 + 2 : i * 4 + 4] = s
                    yield bytes(stereo)
                else:
                    rem = len(raw) % 4
                    yield raw[:-rem] if rem else raw
        finally:
            wf.close()

    return _gen()


def iter_ffmpeg_chunks(path: str, rate: int) -> Iterator[bytes]:
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        raise RuntimeError(
            "ffmpeg not found in PATH; install ffmpeg or pass a 16-bit PCM .wav matching --rate"
        )
    cmd = [
        ffmpeg,
        "-loglevel",
        "error",
        "-i",
        path,
        "-f",
        "s16le",
        "-acodec",
        "pcm_s16le",
        "-ac",
        "2",
        "-ar",
        str(rate),
        "-",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    chunk_bytes = MAX_PKT_FRAMES * BYTES_PER_FRAME
    carry = b""
    eof_reached = False
    try:
        assert proc.stdout is not None
        while True:
            data = proc.stdout.read(chunk_bytes - len(carry))
            if not data:
                eof_reached = True
                break
            buf = carry + data
            usable = (len(buf) // BYTES_PER_FRAME) * BYTES_PER_FRAME
            if usable:
                yield buf[:usable]
            carry = buf[usable:]
    finally:
        if proc.stdout is not None:
            proc.stdout.close()
        if proc.poll() is None and not eof_reached:
            proc.terminate()
            try:
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    if eof_reached:
        rc = proc.wait()
        if rc != 0:
            raise RuntimeError(f"ffmpeg exited with code {rc}")


def iter_file_chunks(path: str, rate: int) -> Iterator[bytes]:
    native = iter_wav_native(path, rate)
    if native is not None:
        return native
    return iter_ffmpeg_chunks(path, rate)


def iter_loopback_chunks(rate: int, duration_s: float | None) -> Iterator[bytes]:
    try:
        import pyaudiowpatch as pyaudio  # type: ignore[import-not-found]
    except ImportError:
        pyaudio = None

    if pyaudio is not None:
        def _gen_pyaudio() -> Iterator[bytes]:
            pa = pyaudio.PyAudio()
            stream = None
            try:
                wasapi = pa.get_host_api_info_by_type(pyaudio.paWASAPI)
                speakers = pa.get_device_info_by_index(wasapi["defaultOutputDevice"])
                if not speakers.get("isLoopbackDevice", False):
                    found = None
                    for lb in pa.get_loopback_device_info_generator():
                        if speakers["name"] in lb["name"]:
                            found = lb
                            break
                    if found is None:
                        raise RuntimeError("No matching Windows WASAPI loopback device found")
                    speakers = found
                dev_rate = int(speakers["defaultSampleRate"])
                if dev_rate != rate:
                    raise RuntimeError(
                        f"WASAPI loopback rate is {dev_rate} Hz; re-run with --rate {dev_rate}"
                        if dev_rate in SUPPORTED_RATES
                        else f"WASAPI loopback rate {dev_rate} Hz is not supported (expected 32000/44100/48000)"
                    )
                channels = max(1, int(speakers["maxInputChannels"]))
                stream = pa.open(
                    format=pyaudio.paInt16,
                    channels=channels,
                    rate=rate,
                    frames_per_buffer=MAX_PKT_FRAMES,
                    input=True,
                    input_device_index=speakers["index"],
                )
                t_end = (time.perf_counter() + duration_s) if duration_s is not None else None
                while t_end is None or time.perf_counter() < t_end:
                    raw = stream.read(MAX_PKT_FRAMES, exception_on_overflow=False)
                    if channels == 2:
                        yield raw
                    elif channels == 1:
                        nframes = len(raw) // 2
                        out = bytearray(nframes * 4)
                        for i in range(nframes):
                            s = raw[i * 2 : i * 2 + 2]
                            out[i * 4 : i * 4 + 2] = s
                            out[i * 4 + 2 : i * 4 + 4] = s
                        yield bytes(out)
                    else:
                        stride = channels * 2
                        nframes = len(raw) // stride
                        out = bytearray(nframes * 4)
                        for i in range(nframes):
                            out[i * 4 : i * 4 + 4] = raw[i * stride : i * stride + 4]
                        yield bytes(out)
            finally:
                if stream is not None:
                    stream.stop_stream()
                    stream.close()
                pa.terminate()

        return _gen_pyaudio()

    try:
        import soundcard as sc  # type: ignore[import-not-found]
    except ImportError:
        raise RuntimeError(
            "Windows WASAPI loopback requires PyAudioWPatch or soundcard.\n"
            "Install one of:\n"
            "  pip install PyAudioWPatch\n"
            "  pip install soundcard numpy"
        ) from None

    def _gen_soundcard() -> Iterator[bytes]:
        speaker = sc.default_speaker()
        mic = sc.get_microphone(id=str(speaker.name), include_loopback=True)
        t_end = (time.perf_counter() + duration_s) if duration_s is not None else None
        with mic.recorder(samplerate=rate, channels=2, blocksize=MAX_PKT_FRAMES) as rec:
            while t_end is None or time.perf_counter() < t_end:
                frames = rec.record(numframes=MAX_PKT_FRAMES)
                buf = bytearray(len(frames) * 4)
                for i, pair in enumerate(frames):
                    l = max(-1.0, min(1.0, float(pair[0])))
                    r = max(-1.0, min(1.0, float(pair[1])))
                    struct.pack_into("<hh", buf, i * 4, int(l * 32767.0), int(r * 32767.0))
                yield bytes(buf)

    return _gen_soundcard()


def stream_chunks(
    sock: socket.socket,
    target: tuple[str, int],
    rate: int,
    chunks: Iterator[bytes],
    title: str,
    artist: str,
    source: str,
    start_seq: int = 0,
    pace: bool = True,
) -> int:
    seq = start_seq & 0xFFFFFFFF
    meta_payload = build_meta_payload(title, artist, source)
    sock.sendto(build_packet(PKT_META, 0, rate, meta_payload), target)

    t0 = time.perf_counter()
    last_meta = t0
    frames_sent = 0
    try:
        for chunk in chunks:
            offset = 0
            while offset < len(chunk):
                part = chunk[offset : offset + MAX_PKT_FRAMES * BYTES_PER_FRAME]
                usable = (len(part) // BYTES_PER_FRAME) * BYTES_PER_FRAME
                if usable == 0:
                    break
                part = part[:usable]
                offset += usable
                nframes = usable // BYTES_PER_FRAME

                now = time.perf_counter()
                if now - last_meta >= META_INTERVAL_S:
                    sock.sendto(build_packet(PKT_META, 0, rate, meta_payload), target)
                    last_meta = now

                sock.sendto(build_packet(PKT_PCM, seq, rate, part), target)
                seq = (seq + 1) & 0xFFFFFFFF
                frames_sent += nframes

                if pace:
                    due = t0 + (frames_sent / float(rate))
                    delay = due - time.perf_counter()
                    if delay > 0.0:
                        time.sleep(delay)
                    elif delay < -0.2:
                        t0 = time.perf_counter()
                        frames_sent = 0
    except KeyboardInterrupt:
        print("\nInterrupted; sending STOP...", file=sys.stderr)
    finally:
        stop_pkt = build_packet(PKT_STOP, 0, rate)
        for idx in range(2):
            sock.sendto(stop_pkt, target)
            if idx == 0:
                time.sleep(0.005)
    return seq


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="SY-RTOS LAN DAC UDP sender (SYNA v1)")
    parser.add_argument("--host", required=True, help="Board IP or hostname (e.g. mp3player.local)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="UDP port (default: 4010)")
    parser.add_argument(
        "--rate",
        type=int,
        choices=SUPPORTED_RATES,
        default=48000,
        help="PCM sample rate in Hz (default: 48000)",
    )
    parser.add_argument("--title", default="", help="Track title metadata")
    parser.add_argument("--artist", default="", help="Artist metadata")
    parser.add_argument("--source", default="LAN DAC", help="Source label metadata")
    parser.add_argument("--duration", type=float, default=None, help="Duration in seconds")
    parser.add_argument("--ping-only", action="store_true", help="Send PING probe and exit")

    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--tone", type=float, default=None, help="Stream stereo sine tone at Hz")
    mode.add_argument("--file", default=None, help="Stream audio file (native 16-bit WAV or ffmpeg)")
    mode.add_argument("--loopback", action="store_true", help="Stream Windows WASAPI system audio")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if not args.ping_only and args.tone is None and args.file is None and not args.loopback:
        print("ERROR: specify one of --tone, --file, --loopback, or --ping-only", file=sys.stderr)
        return 2
    if args.tone is not None and args.tone <= 0.0:
        print("ERROR: --tone frequency must be > 0", file=sys.stderr)
        return 2
    if args.duration is not None and args.duration <= 0.0:
        print("ERROR: --duration must be > 0", file=sys.stderr)
        return 2

    try:
        target = resolve_host(args.host, args.port)
    except OSError as exc:
        print(f"ERROR: failed to resolve {args.host}:{args.port}: {exc}", file=sys.stderr)
        return 1

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        ping_status = send_ping(sock, target, args.rate, seq=0)
        if args.ping_only:
            return 0 if ping_status == "ok" else 1
        if ping_status == "rejected":
            print(
                f"ERROR: target {target[0]}:{target[1]} rejected UDP stream (SYNR state=REJECTED)",
                file=sys.stderr,
            )
            return 1

        title = args.title
        artist = args.artist
        source = args.source
        pace = True

        if args.tone is not None:
            dur = args.duration if args.duration is not None else 10.0
            if not title:
                title = f"{args.tone:g} Hz Tone"
            chunks = iter_tone_chunks(args.tone, args.rate, dur)
            print(f"Streaming {args.tone:g} Hz tone ({dur:g}s) to {target[0]}:{target[1]} @ {args.rate} Hz")
        elif args.file is not None:
            if not title:
                title = args.file.replace("\\", "/").rsplit("/", 1)[-1]
            chunks = iter_file_chunks(args.file, args.rate)
            print(f"Streaming {args.file} to {target[0]}:{target[1]} @ {args.rate} Hz")
        else:
            if not title:
                title = "System Audio"
            pace = False  # Hardware WASAPI capture already runs in real time.
            chunks = iter_loopback_chunks(args.rate, args.duration)
            print(f"Streaming WASAPI loopback to {target[0]}:{target[1]} @ {args.rate} Hz")

        stream_chunks(sock, target, args.rate, chunks, title, artist, source, start_seq=0, pace=pace)
        return 0
    except RuntimeError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    finally:
        sock.close()


if __name__ == "__main__":
    raise SystemExit(main())

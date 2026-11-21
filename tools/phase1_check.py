"""Local Phase 1 evidence checks; this tool never accesses the board."""

import argparse
import hashlib
import json
import pathlib
import re
import sys


def inspect_media(data: bytes) -> dict:
    offset = 0
    if data.startswith(b"ID3"):
        if len(data) < 10 or data[3] not in (3, 4):
            raise ValueError("incomplete or unsupported ID3 header")
        allowed = 0xE0 if data[3] == 3 else 0xF0
        if data[4] == 0xFF or data[5] & ~allowed or any(byte & 0x80 for byte in data[6:10]):
            raise ValueError("invalid ID3 flags or synchsafe size")
        size = 0
        for byte in data[6:10]:
            size = size * 128 + byte
        offset = 10 + size + (10 if data[3] == 4 and data[5] & 0x10 else 0)
        if offset > len(data):
            raise ValueError("ID3 extends beyond the file")
    bitrates = (0, 32000, 40000, 48000, 56000, 64000, 80000, 96000,
                112000, 128000, 160000, 192000, 224000, 256000, 320000, 0)
    rate = channels = 0
    rates_seen = []
    frames = 0
    metadata = None
    while offset < len(data):
        if frames and len(data) - offset == 128 and data[offset:offset + 3] == b"TAG":
            offset += 128
            break
        if len(data) - offset < 4:
            raise ValueError(f"truncated MPEG header at byte {offset}")
        a, b, c, d = data[offset:offset + 4]
        if a != 0xFF or b & 0xE0 != 0xE0 or (b >> 3) & 3 != 3 or (b >> 1) & 3 != 1:
            raise ValueError(f"not MPEG-1 Layer III at byte {offset}")
        bitrate = bitrates[c >> 4]
        rate_index = (c >> 2) & 3
        if bitrate == 0 or rate_index not in (0, 1):
            raise ValueError(f"unsupported bitrate/rate at byte {offset}")
        frame_rate = (44100, 48000)[rate_index]
        frame_channels = 1 if d >> 6 == 3 else 2
        if frames and (frame_rate != rate or frame_channels != channels):
            raise ValueError("rate/channel changes do not establish a fixed test profile")
        rate, channels = frame_rate, frame_channels
        length = 144 * bitrate // rate + ((c >> 1) & 1)
        if offset + length > len(data):
            raise ValueError(f"truncated MPEG frame at byte {offset}")
        side_end = offset + 4 + (2 if b & 1 == 0 else 0) + (17 if channels == 1 else 32)
        tag = data[side_end:side_end + 4] if frames == 0 else b""
        if tag in (b"Xing", b"Info"):
            metadata = tag.decode("ascii")
        else:
            rates_seen.append(bitrate)
        offset += length
        frames += 1
    if not rates_seen:
        raise ValueError("no complete supported audio frames")
    return {
        "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data),
        "sample_rate": rate, "channels": channels, "audio_frames": len(rates_seen),
        "sample_frames": len(rates_seen) * 1152,
        "duration_seconds_from_headers": len(rates_seen) * 1152 / rate,
        "min_bitrate": min(rates_seen), "max_bitrate": max(rates_seen),
        "bitrate_mode": "constant audio headers" if min(rates_seen) == max(rates_seen)
                        else "variable headers",
        "first_frame_metadata": metadata,
    }


def _fields(line: str) -> dict:
    fields = {}
    for token in line.split()[1:]:
        key, separator, value = token.partition("=")
        if not separator or key in fields:
            raise ValueError(f"malformed/duplicate status field: {token}")
        fields[key] = value
    return fields


def _number(fields: dict, key: str) -> int:
    try:
        value = int(fields[key], 10)
    except (KeyError, ValueError) as error:
        raise ValueError(f"missing/invalid field: {key}") from error
    if not 0 <= value <= 0xFFFFFFFF:
        raise ValueError(f"out-of-range field: {key}")
    return value


def check_run(text: str, rate: int, seconds: int) -> dict:
    if rate not in (44100, 48000) or seconds <= 0:
        raise ValueError("specify a supported sample rate and positive duration")
    snapshots = []
    pending = None
    boot = False
    clock = None
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("[boot]"):
            if boot:
                raise ValueError("capture contains a reset/restart")
            boot = True
            continue
        if not boot:
            raise ValueError("capture must start with the boot banner")
        if line.startswith("[mp3]"):
            if pending is not None:
                raise ValueError("missing fault snapshot or partial UART output")
            fields = _fields(line)
            required = ("fs", "ch", "decoded", "played", "dma", "underrun", "sd_err",
                        "dec_err", "ring_min", "clk", "refill_cycles", "copy_cycles")
            values = {key: _number(fields, key) for key in required}
            if fields.get("state") not in ("STARTING", "PLAYING", "DRAINING", "STOPPED"):
                raise ValueError("unexpected/error playback state")
            if values["underrun"] or values["sd_err"] or values["dec_err"]:
                raise ValueError("normal run contains an underrun/storage/decoder error")
            if values["fs"] not in (0, rate) or values["clk"] == 0:
                raise ValueError("wrong sample rate or unavailable clock")
            if clock is not None and values["clk"] != clock:
                raise ValueError("core clock changed within the run")
            clock = values["clk"]
            if fields["state"] != "STARTING":
                try:
                    low, high = map(int, fields["br"].split("/"))
                except (KeyError, ValueError) as error:
                    raise ValueError("missing/invalid bitrate evidence") from error
                if values["fs"] != rate or values["ch"] not in (1, 2) or not 32000 <= low <= high <= 320000:
                    raise ValueError("invalid decoded profile")
            if values["refill_cycles"] * rate * 4 > clock * 1152 * 3:
                raise ValueError("release-to-ready exceeds the 75-percent half-window limit")
            if values["copy_cycles"] * rate > clock * 32:
                raise ValueError("PCM copy exceeds its 32-frame guard budget")
            if values["played"] % 1152 or values["played"] > min(values["decoded"], values["dma"]) * 1152:
                raise ValueError("inconsistent decoded/DMA/sample progress")
            if snapshots and any(values[key] < snapshots[-1][key] for key in ("played", "decoded", "dma")):
                raise ValueError("playback counters reset or decreased")
            pending = values
        elif line.startswith("[fault]"):
            if pending is None:
                raise ValueError("fault snapshot lacks a matching status line")
            fields = _fields(line)
            for key, expected in (("first", "NONE/NONE:0"), ("last", "NONE/NONE:0"),
                                  ("sd", "0/0x0/0/0"), ("audio", "0x0/0x0"),
                                  ("i2c", "0/0x0"), ("uart", "NONE/0/0/0x0"),
                                  ("uart_tx", "0/0/0/0x0")):
                if fields.get(key) != expected:
                    raise ValueError(f"normal run has a fault or missing evidence: {key}")
            _number(fields, "uart_max_ms")
            snapshots.append(pending)
            pending = None
        else:
            raise ValueError(f"unrecognized/partial UART line: {line[:80]}")
    if not boot or pending is not None or len(snapshots) < 2:
        raise ValueError("complete boot-started progress/fault capture is required")
    progress = snapshots[-1]["played"] - snapshots[0]["played"]
    if progress < rate * seconds:
        raise ValueError("capture has insufficient uninterrupted sample progress")
    if not snapshots[-1]["refill_cycles"] or not snapshots[-1]["copy_cycles"]:
        raise ValueError("refill/copy timing was not measured")
    return {
        "sample_rate": rate, "sample_frames": progress, "snapshots": len(snapshots),
        "duration_seconds_from_samples": progress / rate, "core_clock_hz": clock,
        "max_refill_cycles": max(item["refill_cycles"] for item in snapshots),
        "max_copy_cycles": max(item["copy_cycles"] for item in snapshots),
        "min_ring_bytes": min(item["ring_min"] for item in snapshots),
        "listening_and_wall_time": "require separate user confirmation",
    }


def stack_layout(map_text: str, msp: int) -> list[dict]:
    def symbol(name: str, size: bool = False) -> tuple[int, int]:
        suffix = r"\s+(0x[0-9a-fA-F']+)\s+Data\b" if size else ""
        matches = re.findall(r"^" + re.escape(name) + r"\s+(0x[0-9a-fA-F']+)" + suffix,
                             map_text, re.MULTILINE)
        if len(matches) != 1:
            raise ValueError(f"missing/ambiguous map symbol: {name}")
        if size:
            return tuple(int(item.replace("'", ""), 16) for item in matches[0])
        return int(matches[0].replace("'", ""), 16), 0

    tasks, task_size = symbol("os_task_stacks", True)
    idle, idle_size = symbol("os_idle_stack", True)
    base, _ = symbol("CSTACK$$Base")
    limit, _ = symbol("CSTACK$$Limit")
    if task_size != 24576 or idle_size != 8192 or limit - base != 4096:
        raise ValueError("map differs from the approved three-task/idle/MSP allocations")
    if msp & 7 or not base + 64 < msp <= limit:
        raise ValueError("boot MSP is unaligned, out of bounds, or leaves no safe paint area")
    ranges = [{"name": name, "base": tasks + index * 8192,
               "limit": tasks + (index + 1) * 8192,
               "paint_limit": tasks + (index + 1) * 8192 - 64}
              for index, name in enumerate(("audio", "reader", "status"))]
    ranges += [{"name": "idle", "base": idle, "limit": idle + 8192, "paint_limit": idle + 8192 - 64},
               {"name": "MSP", "base": base, "limit": limit, "paint_limit": msp - 64}]
    for index, item in enumerate(ranges):
        if item["base"] & 7:
            raise ValueError("stack base is not 8-byte aligned")
        for other in ranges[index + 1:]:
            if max(item["base"], other["base"]) < min(item["limit"], other["limit"]):
                raise ValueError("stack allocations overlap")
        item["preserved_bytes"] = item["limit"] - item["paint_limit"]
        item["paint_interval_hex"] = f"0x{item['base']:08X}..0x{item['paint_limit'] - 1:08X}"
    return ranges


def check_stack(data: bytes, allocation: int, preserved: int = 0) -> dict:
    if allocation not in (4096, 8192) or len(data) != allocation:
        raise ValueError("a full raw 4096/8192-byte stack allocation dump is required")
    if preserved < 0 or preserved >= allocation or preserved % 4:
        raise ValueError("invalid preserved-frame range")
    headroom = 0
    while headroom < allocation - preserved and data[headroom:headroom + 4] == b"\xa5" * 4:
        headroom += 4
    if headroom < allocation // 4:
        raise ValueError("bottom marker/margin failed: less than 25-percent untouched paint")
    return {"allocation_bytes": allocation, "headroom_bytes": headroom,
            "observed_used_bytes": allocation - headroom,
            "qualification": "paint observation only; registers and exception/nesting evidence required"}


def compare_pcm(reference: bytes, actual: bytes) -> None:
    if len(reference) != 9216 or len(actual) != 9216:
        raise ValueError("two raw little-endian stereo halves must contain exactly 9216 bytes")
    if reference != actual:
        offset = next(index for index, pair in enumerate(zip(reference, actual)) if pair[0] != pair[1])
        raise ValueError(f"target/reference PCM differs at byte {offset}")


def extract_memory(hex_text: str, start: int, size: int) -> bytes:
    if not 0 <= start <= 0xFFFFFFFF or not 0 < size <= 1048576 or start + size > 0x100000000:
        raise ValueError("invalid/beyond-32-bit dump interval")
    image = bytearray(size)
    present = bytearray(size)
    base = 0
    ended = False
    for number, line in enumerate(hex_text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if ended or not line.startswith(":"):
            raise ValueError(f"invalid HEX record/order at line {number}")
        try:
            record = bytes.fromhex(line[1:])
        except ValueError as error:
            raise ValueError(f"invalid HEX digits at line {number}") from error
        if len(record) < 5 or len(record) != record[0] + 5 or sum(record) % 256:
            raise ValueError(f"invalid HEX length/checksum at line {number}")
        count = record[0]
        address = int.from_bytes(record[1:3], "big")
        kind = record[3]
        payload = record[4:-1]
        if kind == 0:
            absolute = base + address
            if address + count > 0x10000 or absolute + count > 0x100000000:
                raise ValueError("HEX data crosses its segment or 32-bit address range")
            for offset, value in enumerate(payload):
                index = absolute + offset - start
                if 0 <= index < size:
                    if present[index]:
                        raise ValueError("overlapping HEX memory records")
                    image[index] = value
                    present[index] = 1
        elif kind == 1 and count == 0 and address == 0:
            ended = True
        elif kind in (2, 4) and count == 2 and address == 0:
            base = int.from_bytes(payload, "big") << (4 if kind == 2 else 16)
        elif kind in (3, 5) and count == 4 and address == 0:
            pass  # Start-address records do not contain dump data.
        else:
            raise ValueError(f"unsupported/invalid HEX record type at line {number}")
    if not ended or not all(present):
        raise ValueError("missing HEX EOF or incomplete requested memory range")
    return bytes(image)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for command in ("media", "run", "stack-layout", "stack"):
        commands.add_parser(command).add_argument("file", type=pathlib.Path)
    commands.choices["run"].add_argument("--rate", type=int, choices=(44100, 48000), required=True)
    commands.choices["run"].add_argument("--seconds", type=int, default=600)
    commands.choices["stack-layout"].add_argument("--msp", type=lambda value: int(value, 0), required=True)
    commands.choices["stack"].add_argument("--allocation", type=int, required=True)
    commands.choices["stack"].add_argument("--preserved", type=int, default=0)
    pcm = commands.add_parser("pcm")
    pcm.add_argument("reference", type=pathlib.Path)
    pcm.add_argument("actual", type=pathlib.Path)
    extract = commands.add_parser("extract")
    extract.add_argument("file", type=pathlib.Path)
    extract.add_argument("--base", type=lambda value: int(value, 0), required=True)
    extract.add_argument("--size", type=int, required=True)
    extract.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    try:
        if args.command == "media":
            result = inspect_media(args.file.read_bytes())
        elif args.command == "run":
            result = check_run(args.file.read_text(encoding="utf-8-sig"), args.rate, args.seconds)
        elif args.command == "stack-layout":
            result = stack_layout(args.file.read_text(encoding="utf-8-sig"), args.msp)
        elif args.command == "stack":
            result = check_stack(args.file.read_bytes(), args.allocation, args.preserved)
        elif args.command == "extract":
            image = extract_memory(args.file.read_text(encoding="utf-8-sig"), args.base, args.size)
            args.output.write_bytes(image)
            result = {"extracted_bytes": len(image), "output": str(args.output)}
        else:
            compare_pcm(args.reference.read_bytes(), args.actual.read_bytes())
            result = {"pcm_match": True, "bytes": 9216}
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(1, f"FAIL: {error}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()

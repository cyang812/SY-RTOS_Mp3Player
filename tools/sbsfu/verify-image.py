#!/usr/bin/env python3
"""Independent verifier for STM32F746G-Discovery SBSFU ECDSA-P256 clear images,
provisioning bundles, version-floor records, and IAR memory maps."""

import argparse
import hashlib
import os
import re
import struct
import sys
import zlib
from ecdsa import BadSignatureError, NIST256p, SigningKey, VerifyingKey
from ecdsa.util import sigdecode_string

ACTIVE_BASE = 0x08040000
ACTIVE_BYTES = 0x000C0000
IMAGE_OFFSET = 0x00000400
VECTOR_BASE = ACTIVE_BASE + IMAGE_OFFSET
PAYLOAD_MAX = ACTIVE_BYTES - IMAGE_OFFSET
SRAM_BASE = 0x20000000
SRAM_STACK_LIMIT = 0x2004C000
HEADER_AUTH_LEN = 128
HEADER_SIG_LEN = 64
HEADER_TOT_LEN = 320
APP_VER_MAGIC = b"SYFWVER\x00"
APP_VER_SIZE = 36


def parse_app_version_descriptor(payload: bytes, expected_sec_counter: int, expected_app_version=None):
    matches = []
    pos = 0
    while True:
        idx = payload.find(APP_VER_MAGIC, pos)
        if idx < 0:
            break
        if idx + APP_VER_SIZE <= len(payload):
            magic, major, minor, patch, sec_counter, raw_text = struct.unpack(
                "<8sHHHH20s", payload[idx : idx + APP_VER_SIZE]
            )
            nul = raw_text.find(b"\x00")
            if magic == APP_VER_MAGIC and nul > 0 and all(b == 0 for b in raw_text[nul:]):
                text = raw_text[:nul].decode("ascii", errors="strict")
                if text == f"{major}.{minor}.{patch}":
                    matches.append({"app_version": text, "security_counter": sec_counter})
        pos = idx + 1

    if expected_app_version is not None:
        if len(matches) != 1:
            raise ValueError(f"Expected 1 embedded AppVersionDescriptor in payload, found {len(matches)}")
    elif not matches:
        return None
    elif len(matches) != 1:
        raise ValueError(f"Ambiguous embedded AppVersionDescriptor count: {len(matches)}")

    desc = matches[0]
    if desc["security_counter"] != expected_sec_counter:
        raise ValueError(
            f"Embedded security_counter={desc['security_counter']} does not match signed header FwVersion={expected_sec_counter}"
        )
    if expected_app_version is not None and desc["app_version"] != expected_app_version:
        raise ValueError(
            f"Embedded app version mismatch: payload={desc['app_version']}, expected={expected_app_version}"
        )
    return desc


def load_verifying_key(key_path: str) -> VerifyingKey:
    with open(key_path, "rb") as f:
        pem = f.read()
    try:
        sk = SigningKey.from_pem(pem)
        vk = sk.verifying_key
    except Exception:
        vk = VerifyingKey.from_pem(pem)
    if vk.curve != NIST256p:
        raise ValueError("Only ECDSA NIST P-256 keys are supported")
    return vk


def pubkey_fingerprint(vk: VerifyingKey) -> str:
    raw64 = vk.to_string()
    if len(raw64) != 64:
        raise ValueError(f"Expected 64-byte raw P-256 public key, got {len(raw64)}")
    return hashlib.sha256(raw64).hexdigest()


def parse_and_verify_header(raw_header: bytes, vk: VerifyingKey, expected_version=None):
    if len(raw_header) < HEADER_TOT_LEN:
        raise ValueError(f"Header truncated: {len(raw_header)} < {HEADER_TOT_LEN}")
    magic, proto, version, fw_size, pfw_off, pfw_size, fw_tag, pfw_tag, reserved = struct.unpack(
        "<4sHHIII32s32s44s", raw_header[:HEADER_AUTH_LEN]
    )
    signature = raw_header[HEADER_AUTH_LEN : HEADER_AUTH_LEN + HEADER_SIG_LEN]
    if magic != b"SFU1":
        raise ValueError(f"Unsupported SFU magic: {magic!r}")
    if proto != 1:
        raise ValueError(f"Unsupported protocol version: {proto}")
    if version == 0:
        raise ValueError("Firmware version 0 is invalid")
    if expected_version is not None and version != expected_version:
        raise ValueError(f"Version mismatch: header={version}, expected={expected_version}")
    if fw_size < 10 or fw_size > PAYLOAD_MAX:
        raise ValueError(f"Payload size out of bounds: {fw_size} (max {PAYLOAD_MAX})")
    if (fw_size & 3) != 0:
        raise ValueError(f"Payload size must be 4-byte aligned for SBSFU flash operations: {fw_size}")
    if pfw_off != 0 or pfw_size != fw_size or pfw_tag != fw_tag:
        raise ValueError("Partial firmware metadata is not permitted in no-swap full-image mode")
    if any(b != 0 for b in reserved):
        raise ValueError("Header Reserved bytes must all be zero")
    try:
        vk.verify(signature, raw_header[:HEADER_AUTH_LEN], hashfunc=hashlib.sha256, sigdecode=sigdecode_string)
    except BadSignatureError as exc:
        raise ValueError("Header ECDSA-P256 signature verification failed") from exc
    return {"version": version, "fw_size": fw_size, "fw_tag": fw_tag}


def verify_vectors(payload: bytes, fw_size: int):
    if len(payload) < 8:
        raise ValueError("Payload too short for vector table")
    sp, pc = struct.unpack("<II", payload[:8])
    entry = pc & ~1
    if (sp & 7) != 0 or sp <= SRAM_BASE or sp > SRAM_STACK_LIMIT:
        raise ValueError(f"Invalid initial MSP vector: 0x{sp:08X}")
    if (pc & 1) == 0 or entry < VECTOR_BASE + 8 or (entry - VECTOR_BASE) >= fw_size:
        raise ValueError(f"Invalid Reset_Handler vector: 0x{pc:08X}")
    return sp, pc


def verify_sfb(sfb_path: str, vk: VerifyingKey, expected_version=None, expected_app_version=None):
    with open(sfb_path, "rb") as f:
        data = f.read()
    if len(data) < IMAGE_OFFSET + 10:
        raise ValueError(f"SFB file truncated: {len(data)} bytes")
    info = parse_and_verify_header(data[:HEADER_TOT_LEN], vk, expected_version)
    expected_total = IMAGE_OFFSET + info["fw_size"]
    if len(data) != expected_total:
        raise ValueError(f"SFB length mismatch: file={len(data)}, header expects {expected_total}")
    payload = data[IMAGE_OFFSET:]
    digest = hashlib.sha256(payload).digest()
    if digest != info["fw_tag"]:
        raise ValueError("Payload SHA-256 mismatch against authenticated header FwTag")
    sp, pc = verify_vectors(payload, info["fw_size"])
    desc = parse_app_version_descriptor(payload, info["version"], expected_app_version)
    return {
        **info,
        "sp": sp,
        "pc": pc,
        "total_bytes": len(data),
        "app_version": desc["app_version"] if desc else None,
    }


def verify_merged_bin(
    merged_path: str,
    sbsfu_bin_path: str,
    sfb_path: str,
    vk: VerifyingKey,
    expected_version=None,
    expected_app_version=None,
):
    with open(merged_path, "rb") as f:
        merged = f.read()
    with open(sbsfu_bin_path, "rb") as f:
        sbsfu = f.read()
    with open(sfb_path, "rb") as f:
        sfb = f.read()
    slot_off = ACTIVE_BASE - 0x08000000
    if len(sbsfu) > slot_off:
        raise ValueError(f"SBSFU.bin ({len(sbsfu)} B) exceeds 256 KiB boot partition ({slot_off} B)")
    if len(merged) != slot_off + len(sfb):
        raise ValueError(f"Merged provisioning image size mismatch: {len(merged)} != {slot_off + len(sfb)}")
    if merged[: len(sbsfu)] != sbsfu:
        raise ValueError("Merged provisioning image does not begin with exact SBSFU.bin bytes")
    if any(b != 0xFF for b in merged[len(sbsfu) : slot_off]):
        raise ValueError("Non-erased bytes between SBSFU.bin end and SLOT_ACTIVE_1 header")
    if merged[slot_off:] != sfb:
        raise ValueError("Merged provisioning active slot does not match exact signed .sfb")
    return verify_sfb(sfb_path, vk, expected_version, expected_app_version)


def make_floor_record(version: int, generation: int = 1, pending: int = 0) -> bytes:
    if not (1 <= version <= 0xFFFF):
        raise ValueError(f"Version out of uint16 range: {version}")
    if pending not in (0, 1):
        raise ValueError("Pending must be 0 or 1")
    body = struct.pack("<4sIHHI", b"SFV1", generation & 0xFFFFFFFF, version, pending, (~generation) & 0xFFFFFFFF)
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<II", crc, (~crc) & 0xFFFFFFFF) + b"SFVCOM1\x00" + (b"\xff" * 8)


def verify_floor_record(path: str, expected_version=None):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) != 40:
        raise ValueError(f"Floor record must be 40 bytes, got {len(data)}")
    magic, gen, ver, pending, inv_gen, crc, inv_crc = struct.unpack("<4sIHHIII", data[:24])
    commit = data[24:32]
    obsolete = data[32:40]
    calc_crc = zlib.crc32(data[:16]) & 0xFFFFFFFF
    if magic != b"SFV1" or ver == 0 or pending != 0 or inv_gen != ((~gen) & 0xFFFFFFFF):
        raise ValueError("Floor record header fields invalid")
    if crc != calc_crc or inv_crc != ((~calc_crc) & 0xFFFFFFFF):
        raise ValueError("Floor record CRC invalid")
    if commit != b"SFVCOM1\x00" or obsolete != b"\xff" * 8:
        raise ValueError("Floor record commit/obsolete markers invalid")
    if expected_version is not None and ver != expected_version:
        raise ValueError(f"Floor version mismatch: record={ver}, expected={expected_version}")
    return {"generation": gen, "version": ver}


def check_maps(se_map: str, sb_map: str, app_map: str):
    with open(se_map, "r", encoding="utf-8", errors="replace") as f:
        se_txt = f.read()
    with open(sb_map, "r", encoding="utf-8", errors="replace") as f:
        sb_txt = f.read()
    with open(app_map, "r", encoding="utf-8", errors="replace") as f:
        app_txt = f.read()

    if "0x800'0404" not in se_txt or "0x800'0600" not in se_txt or "0x2001'1000" not in se_txt:
        raise ValueError("SECoreBin map missing expected F746 CallGate/Key/SE_RAM placements")
    if "0x800'0000" not in sb_txt or "SE_CORE_Bin" not in sb_txt or "0x801'0000" not in sb_txt:
        raise ValueError("SBSFU map missing expected F746 vector/SE_CORE_Bin/SE_IF placements")
    if "0x804'0400" not in app_txt or "0x2004'c000" not in app_txt or "0xc04c'0000" not in app_txt:
        raise ValueError("Secure application map missing expected VTOR=0x08040400 / .dma / .sdram placements")

    # Verify .sdram free headroom >= 100 KiB (0xC04C0000..0xC07FFFFF)
    sdram_end_max = 0xC04C0000
    for m in re.finditer(r"\.sdram\s+\w+\s+0x([0-9a-fA-F']+)\s+0x([0-9a-fA-F']+)", app_txt):
        addr = int(m.group(1).replace("'", ""), 16)
        size = int(m.group(2).replace("'", ""), 16)
        if addr + size > sdram_end_max:
            sdram_end_max = addr + size
    sdram_free = 0xC0800000 - sdram_end_max
    if sdram_free < 100 * 1024:
        raise ValueError(f".sdram free headroom {sdram_free} B < 102400 B invariant")
    return {"sdram_free_bytes": sdram_free}


def main():
    parser = argparse.ArgumentParser(description="Verify SBSFU F746 artifacts and maps")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_fp = sub.add_parser("pubkey-fingerprint")
    p_fp.add_argument("--key", required=True)

    p_fl = sub.add_parser("make-floor")
    p_fl.add_argument("--version", type=int, required=True)
    p_fl.add_argument("--out", required=True)

    p_v = sub.add_parser("verify")
    p_v.add_argument("--key", required=True)
    p_v.add_argument("--sfb", required=True)
    p_v.add_argument("--merged")
    p_v.add_argument("--sbsfu-bin")
    p_v.add_argument("--floor-bin")
    p_v.add_argument("--expected-version", type=int)
    p_v.add_argument("--expected-app-version")
    p_v.add_argument("--expected-floor", type=int)

    p_m = sub.add_parser("check-maps")
    p_m.add_argument("--se-map", required=True)
    p_m.add_argument("--sb-map", required=True)
    p_m.add_argument("--app-map", required=True)

    args = parser.parse_args()
    try:
        if args.cmd == "pubkey-fingerprint":
            print(pubkey_fingerprint(load_verifying_key(args.key)))
        elif args.cmd == "make-floor":
            rec = make_floor_record(args.version)
            with open(args.out, "wb") as f:
                f.write(rec)
            print(f"OK: wrote 40-byte floor v{args.version} -> {args.out}")
        elif args.cmd == "verify":
            vk = load_verifying_key(args.key)
            if args.merged:
                info = verify_merged_bin(
                    args.merged,
                    args.sbsfu_bin,
                    args.sfb,
                    vk,
                    args.expected_version,
                    args.expected_app_version,
                )
            else:
                info = verify_sfb(args.sfb, vk, args.expected_version, args.expected_app_version)
            app_tag = f" app={info['app_version']}" if info.get("app_version") else ""
            if args.floor_bin:
                fl = verify_floor_record(args.floor_bin, args.expected_floor)
                print(
                    f"PASS: sec=v{info['version']}{app_tag} payload={info['fw_size']}B "
                    f"SP=0x{info['sp']:08X} PC=0x{info['pc']:08X} floor=v{fl['version']}"
                )
            else:
                print(
                    f"PASS: sec=v{info['version']}{app_tag} payload={info['fw_size']}B "
                    f"SP=0x{info['sp']:08X} PC=0x{info['pc']:08X}"
                )
        elif args.cmd == "check-maps":
            res = check_maps(args.se_map, args.sb_map, args.app_map)
            print(f"PASS: maps verified (sdram_free={res['sdram_free_bytes']} B >= 102400 B)")
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()

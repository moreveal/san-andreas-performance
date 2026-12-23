"""Identify SAP's supported game/client contracts before touching a live game."""

import hashlib
import json
import os
import struct
from pathlib import Path


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


class PeImage:
    def __init__(self, path):
        self.content = path.read_bytes()
        if self.content[:2] != b"MZ":
            raise ValueError(f"{path.name}: missing DOS header")
        offset, = struct.unpack_from("<I", self.content, 0x3C)
        if self.content[offset:offset + 4] != b"PE\0\0":
            raise ValueError(f"{path.name}: missing PE header")
        machine, count, _, _, _, optional_size, _ = struct.unpack_from("<HHIIIHH", self.content, offset + 4)
        if machine != 0x14C or count > 96:
            raise ValueError(f"{path.name}: expected a Win32 image")
        optional = offset + 24
        magic, = struct.unpack_from("<H", self.content, optional)
        if magic != 0x10B or optional_size < 96:
            raise ValueError(f"{path.name}: expected a PE32 optional header")
        self.base, = struct.unpack_from("<I", self.content, optional + 28)
        self.sections = []
        section = optional + optional_size
        for index in range(count):
            entry = section + index * 40
            _, rva, raw_size, file_offset = struct.unpack_from("<IIII", self.content, entry + 8)
            characteristics, = struct.unpack_from("<I", self.content, entry + 36)
            if file_offset + raw_size > len(self.content):
                raise ValueError(f"{path.name}: section extends past end of file")
            self.sections.append((rva, raw_size, file_offset, characteristics))

    def code(self, rva, size):
        for start, raw_size, offset, characteristics in self.sections:
            if characteristics & 0x20000000 and start <= rva and rva + size <= start + raw_size:
                file_offset = offset + rva - start
                return self.content[file_offset:file_offset + size]
        return None

    def contract(self, rva, size, expected, masked=()):
        data = self.code(rva, size)
        if data is None:
            return False
        data = bytearray(data)
        for operand in masked:
            position = operand - rva
            if not 0 <= position <= size - 4:
                raise ValueError("invalid compatibility mask")
            data[position:position + 4] = b"\0" * 4
        digest = 14695981039346656037
        for byte in data:
            digest = ((digest ^ byte) * 1099511628211) & 0xffffffffffffffff
        return digest == expected


def identify(root):
    gta = PeImage(root / "gta_sa.exe")
    client_path = root / "samp.dll"
    client = PeImage(client_path) if client_path.is_file() else None
    layouts = {
        "0.3.7 R1": (0xF720, 0x2839250DEA4A8102),
        "0.3.7 R3": (0x12880, 0x6F1ED3A98FC6AB20),
        "0.3.7 R5": (0x12BD0, 0x586ACE4557157FE9),
    }
    matches = [
        name for name, (rva, expected) in layouts.items()
        if client and client.contract(rva, 0x20D, expected)
    ]
    return {
        "gta_frame_contract": gta.base == 0x400000 and gta.contract(
            0x13E96D, 20, 0x489906708B7AA91A, (0x13E96E, 0x13E973)
        ),
        "samp_present": client is not None,
        "samp_object_sort_layouts": matches,
        "samp_attachment_contract": bool(client and client.contract(0x137F0, 0xCE, 0x95F32B5B064BB824)),
        "samp_r3_object_input_contract": bool(
            client and client.contract(0x12580, 0x100, 0x8BD1C9598C50564D)
            and client.contract(0x12500, 0x80, 0x4447D3F196CF0532)
            and "0.3.7 R3" in matches
        ),
        "runtime_verified": False,
    }


ASSET_ROOTS = {"anim", "audio", "data", "models", "text", "modloader", "cleo", "moonloader", "scripts"}
MODULE_SUFFIXES = {".exe", ".dll", ".asi", ".cleo", ".cs", ".lua", ".luac", ".ini", ".cfg"}
VOLATILE_SUFFIXES = {".log", ".tmp", ".dmp", ".cache", ".bak"}


def fingerprint(root):
    root = root.resolve(strict=True)
    entries = []
    for folder, directories, files in os.walk(root, followlinks=False):
        directory = Path(folder)
        relative = directory.relative_to(root)
        # Walk only known asset/mod roots. Never read arbitrary user data,
        # browser caches, server logs or directories linked outside the fixture.
        directories[:] = sorted(
            name for name in directories
            if (relative.parts or name.casefold() in ASSET_ROOTS)
            and name.casefold() not in {"cache", "logs", "log", "crashdumps", "screenshots"}
            and not (directory / name).is_symlink()
            and not getattr(directory / name, "is_junction", lambda: False)()
        )
        for name in sorted(files):
            path = directory / name
            suffix = path.suffix.casefold()
            if path.is_symlink() or suffix in VOLATILE_SUFFIXES:
                continue
            if not relative.parts and suffix not in MODULE_SUFFIXES:
                continue
            if relative.parts and relative.parts[0].casefold() in {"scripts", "cleo", "moonloader"} and suffix not in MODULE_SUFFIXES:
                continue
            before = path.stat()
            digest = sha256_file(path)
            after = path.stat()
            if (before.st_size, before.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
                raise ValueError(f"file changed while hashing: {path.relative_to(root)}")
            entries.append({
                "path": path.relative_to(root).as_posix(),
                "size": before.st_size,
                "sha256": digest,
            })
    entries.sort(key=lambda entry: entry["path"].casefold())
    inventory = json.dumps(entries, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    return {"schema_version": 1, "kind": "environment_inventory", "contracts": identify(root),
            "inventory_sha256": hashlib.sha256(inventory).hexdigest(),
            "files": entries, "runtime_verified": False, "replay_validated": False}

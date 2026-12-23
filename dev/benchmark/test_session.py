"""Verify the joint tape serialization and shared timeline, not a game benchmark."""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from session import NATIVE_HEADER, NATIVE_RECORD, inspect_session


def main(lua, source, artifact_root, samp_lib=None):
    with tempfile.TemporaryDirectory(dir=artifact_root, prefix="semantic-contract-") as directory:
        root = Path(directory)
        semantic = root / "events.sapevent"
        native = root / "native.sapctrl"
        command = [lua, str(Path(source) / "test_tape.lua"), source, str(semantic)]
        if samp_lib:
            command.append(samp_lib)
        subprocess.run(command, check=True, timeout=10)
        clock = struct.pack("<I6f8I4B", 10, 60, 1, 1, 1, 1, 1, *([0] * 12))
        native.write_bytes(
            NATIVE_HEADER.pack(b"SAPCTRL1", 1, NATIVE_RECORD.size, 2, 0, 1000, 1, 1)
            + NATIVE_RECORD.pack(4, 10, 3, 1, clock.ljust(136, b"\0"))
            + NATIVE_RECORD.pack(5, 10, 4, 2, bytes(136))
        )
        report = inspect_session(native, semantic)
        assert report["capture_contract_valid"]
        assert report["decoded_gameplay_events"] == {"onInitGame": 1}
        assert report["measured_seconds"] == 1
        assert not report["replay_validated"]


if __name__ == "__main__":
    main(*sys.argv[1:])

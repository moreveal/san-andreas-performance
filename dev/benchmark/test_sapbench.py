"""Verify the binary contract against the C++ writer, not game performance."""

import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from sapbench import INPUT_EVENT, INPUT_HEADER, compare_input_results, compare_observations, inspect_inputs, summarize
from visual import compare_images


def main(executable, artifact_root):
    with tempfile.TemporaryDirectory(dir=artifact_root, prefix="benchmark-contract-") as directory:
        root = Path(directory)
        trace = root / "complete.sapbench"
        dropped = root / "interrupt.sapbench"
        replay = root / "replay.sapbench"
        subprocess.run([executable, str(trace), "complete"], check=True, timeout=10)
        subprocess.run([executable, str(dropped), "interrupt"], check=True, timeout=10)
        subprocess.run([executable, str(replay), "replay"], check=True, timeout=10)
        complete = summarize(trace)
        assert complete["completion"] == "complete"
        assert complete["frame_count"] == 2
        assert complete["warmup_frames"] == 1
        assert complete["events"]["trial"] == 4
        assert complete["features"]["visible"] == ["used"]
        assert math.isclose(complete["statistics"]["fps"], 2, rel_tol=0.01)
        assert math.isclose(complete["inclusive_cpu_us_per_frame"]["service"], 1000, rel_tol=0.01)
        assert summarize(dropped)["completion"] == "focus_lost"
        replay_report = summarize(replay)
        assert replay_report["completion"] == "complete"
        assert replay_report["kind"] == "replay_measurement"
        assert replay_report["frame_count"] == 4 and replay_report["warmup_frames"] == 1
        assert compare_observations([trace], [trace])["verdict"] == "unqualified_workload"
        try:
            compare_observations([trace], [dropped])
        except ValueError:
            pass
        else:
            raise AssertionError("an interrupted trace was accepted for comparison")
        broken = root / "truncated.sapbench"
        broken.write_bytes(trace.read_bytes()[:-1])
        try:
            summarize(broken)
        except ValueError:
            pass
        else:
            raise AssertionError("a truncated trace was accepted")
        input_trace = root / "inputs.sapinputs"
        input_trace.write_bytes(
            INPUT_HEADER.pack(b"SAPINPUT", 1, INPUT_EVENT.size, 2, 0, 1, 1000)
            + INPUT_EVENT.pack(0, 1, 5, 0, 1.0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1)
            + INPUT_EVENT.pack(1, 2, 5, 0, 1.0, 42, 1321, 1, 2, 3, 4, 5, 6, 150, 1)
        )
        inputs = inspect_inputs(input_trace)
        assert inputs["events"]["object_create"] == 1
        assert inputs["empty_object_pool_verified"]
        assert not inputs["full_replay_ready"]
        assert compare_input_results(input_trace, input_trace)["passed"]
        changed_input_trace = root / "changed-inputs.sapinputs"
        changed_input_trace.write_bytes(input_trace.read_bytes()[:-4] + struct.pack("<i", 0))
        assert compare_input_results(input_trace, changed_input_trace)["reason"] == "native_result_differs"
        bitmap = struct.pack("<2sIHHI", b"BM", 62, 0, 0, 54)
        bitmap += struct.pack("<IiiHHIIiiII", 40, 2, -1, 1, 32, 0, 8, 0, 0, 0, 0)
        first = root / "first.bmp"
        second = root / "second.bmp"
        first.write_bytes(bitmap + bytes([10, 20, 30, 0, 40, 50, 60, 0]))
        second.write_bytes(bitmap + bytes([10, 20, 30, 255, 40, 50, 61, 255]))
        difference = compare_images(first, second, 0, 0)
        assert difference["changed_pixels"] == 1
        assert difference["maximum_channel_error"] == 1
        assert not difference["passed"]
        assert compare_images(first, second, 1, 0)["passed"]


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])

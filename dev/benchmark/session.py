"""Read the native clock/control stream and SAMP.Lua semantic event tape."""

import math
import struct
import json
from collections import Counter

from environment import sha256_file

NATIVE_HEADER = struct.Struct("<8s4Iq2I")
NATIVE_RECORD = struct.Struct("<IIqI136s")
NATIVE_CLOCK = struct.Struct("<I6f8I4B")
MAX_RECORD = 1024 * 1024
MAX_TAPE = 1024 * 1024 * 1024
MAX_INVENTORY = 4 * 1024 * 1024


def decode_value(payload):
    offset = 0
    entries = 0

    def take(size):
        nonlocal offset
        if size < 0 or offset + size > len(payload):
            raise ValueError("truncated event payload")
        data = payload[offset:offset + size]
        offset += size
        return data

    def read(depth=0):
        nonlocal entries
        if depth > 32:
            raise ValueError("event nesting limit")
        tag = take(1)
        if tag == b"n":
            return None
        if tag == b"y":
            return True
        if tag == b"f":
            return False
        if tag == b"d":
            number, = struct.unpack("<d", take(8))
            if not math.isfinite(number):
                raise ValueError("nonfinite event number")
            return int(number) if number.is_integer() else number
        if tag == b"s":
            length, = struct.unpack("<I", take(4))
            return take(length)
        if tag == b"t":
            count, = struct.unpack("<I", take(4))
            entries += count
            if entries > 16384:
                raise ValueError("event table limit")
            result = {}
            for _ in range(count):
                key, value = read(depth + 1), read(depth + 1)
                if type(key) not in (int, float, bytes) or key in result or value is None:
                    raise ValueError("invalid event table key or value")
                result[key] = value
            return result
        raise ValueError("unknown event tag")

    value = read()
    if offset != len(payload):
        raise ValueError("trailing event data")
    return value


def semantic_records(path):
    if path.stat().st_size > MAX_TAPE:
        raise ValueError("semantic tape exceeds capacity")
    with path.open("rb") as stream:
        if stream.read(8) != b"SAPEVNT1":
            raise ValueError("unsupported semantic tape")
        while prefix := stream.read(4):
            if len(prefix) != 4:
                raise ValueError("truncated event length")
            size, = struct.unpack("<I", prefix)
            if not 0 < size <= MAX_RECORD:
                raise ValueError("invalid event length")
            payload = stream.read(size)
            if len(payload) != size:
                raise ValueError("truncated event")
            record = decode_value(payload)
            if not isinstance(record, dict):
                raise ValueError("invalid event record")
            yield record


def native_records(path):
    with path.open("rb") as stream:
        magic, version, record_size, count, completion, frequency, frames, controls = NATIVE_HEADER.unpack(
            stream.read(NATIVE_HEADER.size))
        if (magic != b"SAPCTRL1" or version != 1 or record_size != NATIVE_RECORD.size or
                frequency <= 0 or count > 1000000 or completion > 5 or
                path.stat().st_size != NATIVE_HEADER.size + count * NATIVE_RECORD.size):
            raise ValueError("unsupported native input tape")
        yield {"count": count, "completion": completion, "frequency": frequency,
               "frames": frames, "controls": controls}
        previous = 0
        actual = Counter()
        for _ in range(count):
            sequence, frame, ticks, kind, payload = NATIVE_RECORD.unpack(stream.read(NATIVE_RECORD.size))
            if sequence <= previous or ticks < 0 or kind not in (1, 2):
                raise ValueError("invalid native input order")
            if kind == 1:
                clock = NATIVE_CLOCK.unpack_from(payload)
                # The engine's FPS feedback may be nonfinite during startup.
                # Playback intentionally leaves that field live; validate the
                # recorded simulation steps and scales instead.
                if clock[0] != frame or not all(math.isfinite(x) for x in clock[2:7]):
                    raise ValueError("invalid native clock")
            else:
                for offset in (96, 116):
                    if not all(math.isfinite(x) for x in struct.unpack_from("<3f", payload, offset + 8)):
                        raise ValueError("invalid mouse input")
            actual[kind] += 1
            previous = sequence
            yield sequence, frame, ticks, kind
        if actual[1] != frames or actual[2] != controls:
            raise ValueError("inconsistent native input counts")


def inventory_snapshots(path):
    if path.stat().st_size > MAX_INVENTORY:
        raise ValueError("inventory exceeds size limit")
    snapshots = [json.loads(line) for line in path.read_text(encoding="utf-8-sig").splitlines() if line.strip()]
    for snapshot in snapshots:
        if not isinstance(snapshot, dict) or snapshot.get("schema_version") != 1 or snapshot.get("kind") != "loaded_module_inventory":
            raise ValueError("invalid inventory schema")
        modules = snapshot.get("modules")
        if not isinstance(modules, list) or not all(isinstance(module, dict) for module in modules) or snapshot.get("module_count") != len(modules):
            raise ValueError("invalid module inventory count")
    return snapshots


def inspect_inventory(path):
    report = {"present": path.is_file(), "complete": False, "path": str(path.resolve())}
    if not report["present"]:
        return report
    try:
        snapshots = inventory_snapshots(path)
        stages = []
        for snapshot in snapshots:
            modules = snapshot["modules"]
            stages.append({"stage": snapshot.get("stage"), "module_count": len(modules),
                           "complete": snapshot.get("complete") is True,
                           "sap_module_seen": snapshot.get("sap_module_seen") is True,
                           "renderer_code_owner_seen": snapshot.get("renderer_code_owner_seen") is True,
                           "game_modules": sum(module.get("location") == "game" for module in modules),
                           "external_modules": sum(module.get("location") == "external" for module in modules)})
        complete = ([stage["stage"] for stage in stages] == ["gameplay_begin", "completion"] and
                    all(stage["complete"] and stage["sap_module_seen"] for stage in stages))
        return {**report, "complete": complete, "sha256": sha256_file(path), "stages": stages}
    except (OSError, ValueError, TypeError):
        return {**report, "reason": "incomplete or invalid runtime inventory"}


def event_counts(value):
    if not isinstance(value, dict):
        raise ValueError("invalid incoming event counts")
    result = {}
    for kind, ids in value.items():
        if kind not in (b"rpc", b"packet") or not isinstance(ids, dict):
            raise ValueError("invalid incoming event category")
        if any(type(event_id) is not int or event_id < 0 or type(count) is not int or count < 0 for event_id, count in ids.items()):
            raise ValueError("invalid incoming event identifier/count")
        result[kind.decode("ascii")] = {str(event_id): count for event_id, count in sorted(ids.items())}
    return result


def inspect_session(native_path, events_path):
    native = native_records(native_path)
    header = next(native)
    clocks = []
    controls = []
    sequence = {}
    first_native = last_native = None
    for seq, frame, ticks, kind in native:
        sequence[seq] = ticks
        (clocks if kind == 1 else controls).append((seq, frame, ticks))
        metadata = {"sequence": seq, "frame": frame, "ticks": ticks, "kind": "clock" if kind == 1 else "control"}
        if first_native is None:
            first_native = metadata
        last_native = metadata
    events = semantic_records(events_path)
    first = next(events, None)
    if not first or first.get(b"kind") != b"header" or first.get(b"schema") != 1:
        raise ValueError("semantic tape header missing")
    counts = Counter()
    previous = 0
    attached = None
    attach_metadata = first_event = last_event = None
    initial_sequences = []
    begin = end = status = None
    record_count = 1
    for event in events:
        kind = event.get(b"kind")
        if status is not None:
            raise ValueError("records after tape end")
        if kind == b"end":
            if event.get(b"records") != record_count:
                raise ValueError("semantic tape count mismatch")
            status = event.get(b"status")
            if not isinstance(status, dict):
                raise ValueError("invalid capture status")
            continue
        stamp = event.get(b"stamp")
        if not isinstance(stamp, dict):
            raise ValueError("missing semantic event timestamp")
        seq, tick, frame = stamp.get(b"sequence"), stamp.get(b"ticks"), stamp.get(b"frame")
        if type(seq) is not int or type(tick) is not int or type(frame) is not int or frame < 0 or seq <= previous or tick < 0 or seq in sequence:
            raise ValueError("invalid shared event order")
        previous = seq
        sequence[seq] = tick
        if kind == b"event":
            name = event.get(b"name")
            if not isinstance(name, bytes) or not name.startswith(b"on"):
                raise ValueError("invalid event name")
            name = name.decode("ascii")
            counts[name] += 1
            metadata = {"name": name, "sequence": seq, "frame": frame, "ticks": tick}
            source = event.get(b"source")
            if source in (b"rpc", b"packet"):
                metadata["source"] = source.decode("ascii")
            event_id = event.get(b"id")
            if type(event_id) is int and event_id >= 0:
                metadata["id"] = event_id
            if first_event is None:
                first_event = metadata
            last_event = metadata
            if name == "onInitGame":
                initial_sequences.append(seq)
        elif kind == b"measure_begin":
            if begin is not None:
                raise ValueError("duplicate measurement start")
            begin = seq
        elif kind == b"measure_end":
            if end is not None:
                raise ValueError("duplicate measurement end")
            end = seq
        elif kind == b"attach":
            if attached is not None:
                raise ValueError("duplicate semantic attachment")
            attached = seq
            attach_metadata = {"sequence": seq, "frame": frame, "ticks": tick}
        else:
            raise ValueError("unsupported semantic tape record")
        record_count += 1
    footer_present = status is not None
    status = status or {}
    ordered = sorted(sequence)
    missing = (ordered[-1] - len(ordered)) if ordered else 0
    nonmonotonic = sum(sequence[b] < sequence[a] for a, b in zip(ordered, ordered[1:]))
    measured_clocks = [frame for seq, frame, _ in clocks if begin is not None and end is not None and begin <= seq <= end]
    measured_controls = [frame for seq, frame, _ in controls if begin is not None and end is not None and begin <= seq <= end]
    measured_seconds = (sequence[end] - sequence[begin]) / header["frequency"] if begin and end and end > begin else 0
    unclassified = event_counts(status.get(b"unclassified_incoming", {}))
    excluded = event_counts(status.get(b"excluded_incoming", {}))
    unclassified_count = sum(sum(ids.values()) for ids in unclassified.values())
    footer_errors = status.get(b"errors")
    readiness = {
        "native_capture_incomplete": header["completion"] != 0 or status.get(b"native_complete") is not True,
        "semantic_footer_missing": not footer_present,
        "semantic_footer_incomplete": status.get(b"complete") is not True,
        "initialization_missing_or_duplicate": status.get(b"initialization_seen") is not True or counts["onInitGame"] != 1,
        "attachment_or_measurement_boundary_invalid": not (attached is not None and begin is not None and end is not None and attached < begin < end),
        "initialization_outside_preamble": not (len(initial_sequences) == 1 and attached is not None and begin is not None and attached < initial_sequences[0] < begin),
        "measurement_missing": not (measured_clocks and measured_controls and measured_seconds > 0),
        "adapter_errors": footer_errors != 0,
        "unclassified_incoming": unclassified_count != 0,
        "shared_timeline_inconsistent": missing != 0 or nonmonotonic != 0,
    }
    failures = [reason for reason, failed in readiness.items() if failed]
    valid = not failures
    known_events = sum(counts.values())
    diagnostic_errors = status.get(b"diagnostic_errors")
    approximate_ready = valid or (
        footer_present and status.get(b"diagnostic_complete") is True and
        status.get(b"native_complete") is True and status.get(b"measured_gameplay") is True and
        header["completion"] == 0 and type(diagnostic_errors) is int and diagnostic_errors == 0 and known_events > 0 and
        type(status.get(b"known_events_captured")) is int and status.get(b"known_events_captured") == known_events and
        not readiness["attachment_or_measurement_boundary_invalid"] and not readiness["measurement_missing"] and
        not readiness["shared_timeline_inconsistent"])
    footer_reason = "complete" if status.get(b"complete") is True else next(
        (reason for reason in ("semantic_footer_missing", "initialization_missing_or_duplicate", "adapter_errors",
                               "unclassified_incoming", "native_capture_incomplete", "measurement_missing") if reason in failures),
        "semantic_footer_incomplete")
    inventory = inspect_inventory(native_path.parent / "functional.sapchkp.runtime.jsonl")
    return {
        "schema_version": 1,
        "kind": "semantic_gameplay_capture",
        "native_tape_sha256": sha256_file(native_path),
        "event_tape_sha256": sha256_file(events_path),
        "native_completion": header["completion"],
        "initialization_seen": bool(status.get(b"initialization_seen")),
        "initialization_sequences": initial_sequences,
        "semantic_attachment": attach_metadata,
        "first_native_record": first_native,
        "last_native_record": last_native,
        "first_decoded_event": first_event,
        "last_decoded_event": last_event,
        "attachment_after_native_start": (None if not first_native or not attach_metadata else attached > first_native["sequence"]),
        "native_to_attachment_seconds": (None if not first_native or not attach_metadata else (attach_metadata["ticks"] - first_native["ticks"]) / header["frequency"]),
        "measurement_begin_sequence": begin,
        "measurement_end_sequence": end,
        "semantic_footer_present": footer_present,
        "semantic_footer_complete": status.get(b"complete") is True,
        "semantic_footer_reason": footer_reason,
        "semantic_footer_diagnostic_complete": status.get(b"diagnostic_complete") is True,
        "known_event_records": known_events,
        "diagnostic_adapter_errors": diagnostic_errors,
        "semantic_footer_native_complete": status.get(b"native_complete") is True,
        "semantic_footer_measured_gameplay": status.get(b"measured_gameplay") is True,
        "capture_readiness_failures": failures,
        "measured_seconds": measured_seconds,
        "clock_records": len(clocks),
        "control_records": len(controls),
        "native_records": header["count"],
        "last_native_sequence": max((seq for seq, _, _ in clocks + controls), default=0),
        "measured_clock_records": len(measured_clocks),
        "measured_control_records": len(measured_controls),
        "decoded_gameplay_events": dict(sorted(counts.items())),
        "unclassified_incoming": unclassified,
        "unclassified_incoming_count": unclassified_count,
        "excluded_incoming": excluded,
        "excluded_incoming_count": sum(sum(ids.values()) for ids in excluded.values()),
        "missing_sequence_records": missing,
        "timestamp_order_errors": nonmonotonic,
        "adapter_errors": footer_errors,
        "runtime_inventory": inventory,
        "capture_contract_valid": valid,
        "approximate_capture_ready": approximate_ready,
        **({"derived_benchmark_clip": True, "incoming_counts_scope": "full_source_capture_upper_bound"}
           if status.get(b"derived_benchmark_clip") is True else {}),
        "capture_fidelity": "approximate_measured_prefix" if approximate_ready and status.get(b"derived_benchmark_clip") is True else
                            "complete_input_contract" if valid else "approximate_known_gameplay_events" if approximate_ready else "incomplete",
        "replay_validated": False,
    }

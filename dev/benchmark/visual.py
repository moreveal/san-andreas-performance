"""Compare validation-only, uncompressed 32-bit BMP captures."""

import math
import struct


def bitmap_layout(stream, path):
    header = stream.read(54)
    if len(header) != 54:
        raise ValueError(f"{path}: truncated BMP header")
    magic, size, _, _, offset = struct.unpack_from("<2sIHHI", header)
    info, width, height, planes, bits, compression = struct.unpack_from("<IiiHHI", header, 14)
    if (magic != b"BM" or info != 40 or planes != 1 or bits != 32 or compression != 0
            or not 1 <= width <= 16384 or not 1 <= abs(height) <= 16384 or offset < 54
            or size != path.stat().st_size or offset + width * abs(height) * 4 > size):
        raise ValueError(f"{path}: expected an uncompressed 32-bit BMP")
    return width, height, offset


def compare_images(baseline, candidate, tolerance, maximum_changed):
    if not 0 <= tolerance <= 255 or not 0 <= maximum_changed <= 1:
        raise ValueError("invalid image comparison tolerance")
    result = {
        "schema_version": 1,
        "kind": "validation_image_comparison",
        "baseline": str(baseline.resolve()), "candidate": str(candidate.resolve()),
        "channel_tolerance": tolerance, "maximum_changed_fraction": maximum_changed,
        "replay_validated": False,
    }
    with baseline.open("rb") as a, candidate.open("rb") as b:
        width_a, height_a, offset_a = bitmap_layout(a, baseline)
        width_b, height_b, offset_b = bitmap_layout(b, candidate)
        height = abs(height_a)
        if width_a != width_b or height != abs(height_b):
            return {**result, "passed": False, "reason": "resolution_mismatch",
                    "baseline_size": [width_a, height], "candidate_size": [width_b, abs(height_b)]}
        width = width_a
        stride = width * 4
        changed = difference = squared = maximum = 0
        for y in range(height):
            a.seek(offset_a + stride * (y if height_a < 0 else height - y - 1))
            b.seek(offset_b + stride * (y if height_b < 0 else height - y - 1))
            row_a, row_b = a.read(stride), b.read(stride)
            if len(row_a) != stride or len(row_b) != stride:
                raise ValueError("snapshot changed or was truncated during comparison")
            if row_a == row_b:
                continue
            for x in range(0, stride, 4):
                errors = [abs(row_a[x + channel] - row_b[x + channel]) for channel in range(3)]
                pixel_max = max(errors)
                changed += pixel_max > tolerance
                difference += sum(errors)
                squared += sum(error * error for error in errors)
                maximum = max(maximum, pixel_max)
    pixels = width * height
    fraction = changed / pixels
    return {
        **result,
        "resolution": [width, height],
        "changed_pixels": changed,
        "changed_fraction": fraction,
        "mean_absolute_channel_error": difference / (pixels * 3),
        "root_mean_square_channel_error": math.sqrt(squared / (pixels * 3)),
        "maximum_channel_error": maximum,
        "passed": fraction <= maximum_changed,
        "reason": "within_tolerance" if fraction <= maximum_changed else "tolerance_exceeded",
    }

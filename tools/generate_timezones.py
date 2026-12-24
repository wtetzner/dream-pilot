#!/usr/bin/env python3
"""Generate DreamPilot's compiled timezone table from IANA TZif files.

The IANA Time Zone Database (https://www.iana.org/time-zones) data is in the
public domain. The input directory must contain zone.tab, tzdata.zi, and the
compiled zone files from that same release. Build the receiver without Python
or a system timezone database by checking the generated files into the repo.
"""

import argparse
import calendar
from datetime import datetime, timedelta, timezone
from pathlib import Path
import re
import struct
from zoneinfo import ZoneInfo


EPOCH = datetime(1970, 1, 1, tzinfo=timezone.utc)
END = datetime(2087, 1, 1, tzinfo=timezone.utc)
END_SECONDS = int(END.timestamp())
TZIF_HEADER = struct.Struct(">4sc15x6I")
ABBR = r"(?:[a-zA-Z]+|<[^>]+>)"
HMS = r"[+-]?\d+(?::\d{1,2}(?::\d{1,2})?)?"
POSIX_OFFSETS = re.compile(rf"{ABBR}({HMS}){ABBR}({HMS})?")
MONTH_RULE = re.compile(rf"M(\d+)\.(\d+)\.(\d+)(?:/({HMS}))?")


def data_block_end(data, position, time_size):
    magic, version, ut_count, std_count, leap_count, time_count, type_count, char_count = (
        TZIF_HEADER.unpack_from(data, position))
    if magic != b"TZif":
        raise ValueError("not a TZif file")
    size = (time_count * (time_size + 1) + type_count * 6 + char_count
            + leap_count * (time_size + 4) + std_count + ut_count)
    return version, time_count, position + TZIF_HEADER.size + size


def transition_times_and_footer(data):
    # TZif v2+ starts with a compatibility block containing 32-bit times.
    # The second block contains the full 64-bit transitions and POSIX footer.
    version, _, position = data_block_end(data, 0, 4)
    if version not in (b"2", b"3", b"4"):
        raise ValueError("expected TZif v2 or later")
    _, count, end = data_block_end(data, position, 8)
    times = struct.unpack_from(f">{count}q", data, position + TZIF_HEADER.size)
    footer = data[end:].decode("ascii")
    if not footer.startswith("\n") or not footer.endswith("\n"):
        raise ValueError("missing TZif footer")
    return times, footer.strip("\n")


def hms_seconds(text):
    fields = [int(field) for field in text.lstrip("+-").split(":")]
    result = sum(field * scale for field, scale in zip(fields, (3600, 60, 1)))
    return -result if text.startswith("-") else result


def transition_at(year, rule, previous_offset):
    """Compute a transition using the TZif footer's local wall-time rule."""
    match = MONTH_RULE.fullmatch(rule)
    if not match:
        raise ValueError(f"unsupported TZif month rule {rule!r}")
    month, week, weekday = map(int, match.groups()[:3])
    first_weekday, last_day = calendar.monthrange(year, month)
    # POSIX numbers Sunday as 0; Python numbers Monday as 0.
    weekday = (weekday + 6) % 7
    day = 1 + (weekday - first_weekday) % 7 + 7 * (week - 1)
    if day > last_day:
        day -= 7
    seconds = hms_seconds(match[4]) if match[4] else 2 * 3600
    local = datetime(year, month, day, tzinfo=timezone.utc) + timedelta(seconds=seconds)
    return int(local.timestamp()) - previous_offset


def future_transitions(footer, last_explicit):
    # A fixed-offset footer contains no daylight-saving transition rules.
    if "," not in footer:
        return []
    offsets, start, end = footer.split(",")
    match = POSIX_OFFSETS.fullmatch(offsets)
    if not match:
        raise ValueError(f"unsupported TZif offset rule {offsets!r}")
    # POSIX TZ offsets have the opposite sign from local-minus-UTC offsets.
    standard = -hms_seconds(match[1])
    daylight = -hms_seconds(match[2]) if match[2] else standard + 3600
    first_year = 1970 if last_explicit < 0 else datetime.fromtimestamp(last_explicit, timezone.utc).year
    times = []
    for year in range(first_year, END.year + 1):
        for instant in (transition_at(year, start, standard), transition_at(year, end, daylight)):
            if max(-1, last_explicit) < instant < END_SECONDS:
                times.append(instant)
    return times


def zone_transitions(path):
    with path.open("rb") as file:
        zone = ZoneInfo.from_file(file)
    explicit, footer = transition_times_and_footer(path.read_bytes())

    def offset_at(seconds):
        return int(datetime.fromtimestamp(seconds, zone).utcoffset().total_seconds())

    times = [instant for instant in explicit if 0 < instant < END_SECONDS]
    last_explicit = explicit[-1] if explicit else -1
    if last_explicit < END_SECONDS:
        times.extend(future_transitions(footer, last_explicit))

    result = [(0, offset_at(0))]
    for instant in sorted(set(times)):
        offset = offset_at(instant)
        if offset != result[-1][1]:
            result.append((instant, offset))

    # Cross-check against Python's independent interpretation of the same
    # TZif data, including future DST rules and the initial offset.
    transition = 0
    for year in range(EPOCH.year, END.year):
        for month in range(1, 13):
            instant = int(datetime(year, month, 15, tzinfo=timezone.utc).timestamp())
            while transition + 1 < len(result) and result[transition + 1][0] <= instant:
                transition += 1
            if result[transition][1] != offset_at(instant):
                raise ValueError(f"generated offset mismatch in {path} at {year}-{month:02d}")
    return tuple(result)


def generate(tzdir, output):
    source = (tzdir / "tzdata.zi").read_text(encoding="utf-8")
    version = re.search(r"^# version (\S+)", source, re.MULTILINE)[1]
    names = ["UTC"] + sorted({line.split()[2] for line in (tzdir / "zone.tab").read_text().splitlines()
                              if line.strip() and not line.startswith("#")})

    # Multiple regions have identical offset histories. Share those sequences.
    sequences = {}
    entries = []
    transitions = []
    for name in names:
        sequence = zone_transitions(tzdir / name)
        if sequence not in sequences:
            sequences[sequence] = len(transitions)
            transitions.extend(sequence)
        entries.append((name, sequences[sequence], len(sequence)))

    header = [
        "/* Generated by tools/generate_timezones.py. Do not edit.",
        f"   IANA tzdb {version}, public-domain data (https://www.iana.org/time-zones).",
        "   UTC offset transitions from 1970 through 2086, inclusive. */",
        "",
        "static const struct zone_transition zone_transitions[] = {",
    ]
    header.extend(f"    {{{seconds}u, {offset}}}," for seconds, offset in transitions)
    header.append("};\n")
    header.append("static const struct zone_definition zones[] = {")
    header.extend(f'    {{"{name}", {first}u, {count}u}},' for name, first, count in entries)
    header.append("};\n")
    header.append("/* Immutable labels for every fixed offset in minute increments. */")
    header.append("static const char fixed_offset_names[][10] = {")
    for minutes in range(-12 * 60, 14 * 60 + 1):
        sign = "-" if minutes < 0 else "+"
        hours, remainder = divmod(abs(minutes), 60)
        header.append(f'    "UTC{sign}{hours:02d}:{remainder:02d}",')
    header.append("};")
    header.append("_Static_assert(sizeof(fixed_offset_names) / sizeof(fixed_offset_names[0]) ==")
    header.append("               RECEIVER_ZONE_MAX_OFFSET - RECEIVER_ZONE_MIN_OFFSET + 1,")
    header.append('               "fixed offset names match the supported range");\n')
    dreamcast_src = output / "dreamcast" / "src"
    dreamcast_src.mkdir(parents=True, exist_ok=True)
    (dreamcast_src / "receiver_timezones_data.h").write_text("\n".join(header), encoding="utf-8")
    assets = output / "client" / "assets"
    assets.mkdir(parents=True, exist_ok=True)
    (assets / "timezones.txt").write_text("\n".join(names) + "\n", encoding="utf-8")
    print(f"tzdb {version}: {len(names)} names, {len(sequences)} unique offset histories, "
          f"{len(transitions)} transitions")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tzdir", type=Path, default=Path("/usr/share/zoneinfo"))
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    generate(args.tzdir, args.output)


if __name__ == "__main__":
    main()

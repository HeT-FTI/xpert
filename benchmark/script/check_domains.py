#!/usr/bin/env python3
"""Run a full xpert benchmark and verify that every domain produced a result."""

import argparse
import re
import subprocess
import sys
from collections import Counter


RULE_CASES = (
    "rule_pipeline_1",
    "rule_pipeline_8",
    "rule_derive_only",
    "rule_route_only",
    "dryer_rule",
    "dishwasher_rule",
    "refrigerator_rule",
    "hvac_rule",
    "water_heater_rule",
    "irrigation_rule",
    "ev_charging_rule",
    "maintenance_rule",
    "triage_rule",
)
BAYES_CASES = (
    "bayes_load_model_bytes",
    "bayes_normalize",
    "bayes_marginalize",
    "bayes_update_alpha",
    "state_export",
    "washing_bayes_loop",
    "dryer_bayes_loop",
    "dishwasher_bayes_loop",
    "refrigerator_bayes_loop",
    "hvac_bayes_loop",
    "water_heater_bayes_loop",
    "irrigation_bayes_loop",
    "ev_charging_bayes_loop",
    "maintenance_bayes_loop",
    "triage_bayes_loop",
)
EXPECTED = set(RULE_CASES + BAYES_CASES)


def validate(output: str) -> list[str]:
    lines = [line.strip() for line in output.splitlines()]
    errors = []
    module = f"MODULE|xpert|cases={len(EXPECTED)}"
    markers = ("BENCHMARK_START", module, "UNIT|ns_per_call", "BENCHMARK_END")
    for marker in markers:
        if lines.count(marker) != 1:
            errors.append(f"expected exactly one {marker}")
    if sum(line.startswith("MODULE|") for line in lines) != 1:
        errors.append("expected exactly one MODULE line")
    if sum(line.startswith("UNIT|") for line in lines) != 1:
        errors.append("expected exactly one UNIT line")
    if all(lines.count(marker) == 1 for marker in markers):
        positions = [lines.index(marker) for marker in markers]
        if positions != sorted(positions):
            errors.append("benchmark markers are out of order")
        start, end = positions[2], positions[3]
        if any(
            (line.startswith("REPEAT|") or line.startswith("RESULT|")) and not start < i < end
            for i, line in enumerate(lines)
        ):
            errors.append("case output outside benchmark markers")
    if any(line.startswith("CASE_ERROR|") for line in lines):
        errors.append("benchmark reported CASE_ERROR")

    positions_by_kind: dict[str, dict[str, int]] = {"REPEAT": {}, "RESULT": {}}
    for prefix in ("REPEAT", "RESULT"):
        counts: Counter[str] = Counter()
        for index, line in enumerate(lines):
            if not line.startswith(f"{prefix}|"):
                continue
            match = re.fullmatch(rf"{prefix}\|([^|]+)\|([0-9]+)", line)
            if not match:
                errors.append(f"malformed {prefix} line: {line}")
                continue
            name, number = match.groups()
            counts[name] += 1
            positions_by_kind[prefix][name] = index
            if prefix == "REPEAT" and int(number) == 0:
                errors.append(f"{name} has zero repeats")
        for name in sorted(EXPECTED - counts.keys()):
            errors.append(f"missing {prefix} for {name}")
        for name in sorted(counts.keys() - EXPECTED):
            errors.append(f"unexpected {prefix} for {name}")
        for name, count in counts.items():
            if count != 1:
                errors.append(f"{prefix} for {name} appears {count} times")
    for name in positions_by_kind["REPEAT"].keys() & positions_by_kind["RESULT"].keys():
        if positions_by_kind["REPEAT"][name] > positions_by_kind["RESULT"][name]:
            errors.append(f"RESULT for {name} precedes REPEAT")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", nargs=argparse.REMAINDER, help="command to execute, after --")
    args = parser.parse_args()
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        parser.error("provide a benchmark command after --")
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    errors = validate(result.stdout)
    if result.returncode:
        errors.append(f"command exited with status {result.returncode}")
    if errors:
        for error in errors:
            print(f"check_domains: {error}", file=sys.stderr)
        return 1
    print(f"check_domains: all {len(EXPECTED)} cases passed", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Replay stationary and motion traces from the Daniş et al. indoor BLE dataset.

Usage and measurement protocol are in TESTING.md. Requires NumPy and a host C++ compiler.
"""
import argparse
import ast
import csv
import json
import math
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path

import numpy as np


ROOT = Path(__file__).resolve().parents[1]
FILTER = Path("components/filtering")
# Both binaries use the firmware estimator and the host suite's millisecond clock.
DRIVER = """
#include "AdaptivePercentileRSSI.cpp"
#include <cstdio>

int main() {
    AdaptivePercentileRSSI filter;
    unsigned ms;
    float rssi;
    while (std::scanf("%u %f", &ms, &rssi) == 2) {
        fake_now_us = (60000LL + ms) * 1000;
        filter.addMeasurement(rssi);
        std::printf("%.7f\\n", filter.ESTIMATE());
    }
}
"""


def build_filters(work, baseline):
    original = work / "original"
    original.mkdir()
    for name in ("AdaptivePercentileRSSI.cpp", "AdaptivePercentileRSSI.h"):
        source = subprocess.check_output(["git", "show", f"{baseline}:{FILTER / name}"], cwd=ROOT)
        (original / name).write_bytes(source)

    driver = work / "replay.cpp"
    driver.write_text(DRIVER)
    binaries = []
    for name, path, getter in [("baseline", original, "getMedianIQR"), ("candidate", ROOT / FILTER, "getFilteredRSSI")]:
        binary = work / name
        subprocess.run(["c++", "-std=c++17", "-O2", f"-DESTIMATE={getter}", f"-I{path}",
                        f"-I{ROOT / 'test/test_native_median_iqr'}", driver, "-o", binary], check=True)
        binaries.append(binary)
    return binaries


def calibration(dataset):
    # Set 1 is a different collection day. Fit RSSI = intercept + slope * log10(distance)
    # per receiver from the mean of each stationary histogram, weighting positions equally.
    lines = (dataset / "hst/set_1/tetam_multi_rssi.hst").read_text().splitlines()
    fields = {key: json.loads(value) for key, value in (line.split(":", 1) for line in lines if line)}
    locations = {key: info[0] for key, info in fields["Dongles"].items()}
    observations = defaultdict(list)
    for point, receivers in fields["Fingerprints"].items():
        for receiver, beacons in receivers.items():
            weights, = beacons.values()
            mean = np.average(fields["Bins"][:-1], weights=weights)
            distance = math.dist(ast.literal_eval(point), locations[receiver])
            observations[receiver].append((math.log10(distance), mean))
    return locations, {key: np.polyfit(*np.array(rows).T, 1) for key, rows in observations.items()}


def traces(path, stationary, locations):
    rows = defaultdict(list)
    point = list(map(float, path.stem.split("_")[1:])) if stationary else None
    with path.open() as stream:
        for time, receiver, beacon, rssi, *annotation in csv.reader(stream):
            position = point if stationary else list(map(float, annotation[:3]))
            rows[receiver, beacon].append((float(time), int(rssi), math.dist(position, locations[receiver])))
    for (receiver, _), trace in rows.items():
        time, rssi, distance = np.array(sorted(trace)).T
        ms = np.rint((time - time[0]) * 1000).astype(int)
        yield receiver, ms, rssi, distance


def evaluate(paths, stationary, locations, fits, binaries):
    scores = []
    packets = 0
    for path in sorted(paths):
        for receiver, ms, rssi, truth in traces(path, stationary, locations):
            inputs = "".join(f"{t} {r:g}\n" for t, r in zip(ms, rssi)).encode()
            keep = ms >= (60000 if stationary else 0)
            if not np.any(keep):
                continue
            slope, intercept = fits[receiver]
            pair = []
            for binary in binaries:
                output = subprocess.check_output([binary], input=inputs)
                estimate = np.fromstring(output.decode(), sep=" ")[keep]
                distance = 10 ** ((estimate - intercept) / slope)
                pair.append((estimate.std(), distance.std(), np.abs(distance - truth[keep]).mean()))
            scores.append(pair)
            packets += len(ms)
    if not scores:
        raise ValueError("No scorable traces found. Check the dataset checkout against TESTING.md.")
    scores = np.array(scores)
    print(f"{len(scores)} receiver traces, {packets:,} packets. Baseline and candidate:")
    if stationary:
        print("  Median within-trace RSSI SD (dB)", np.median(scores[:, :, 0], axis=0))
        print("  Median within-trace distance SD (m)", np.median(scores[:, :, 1], axis=0))
        print("  Traces with lower distance SD", np.sum(scores[:, 1, 1] < scores[:, 0, 1]))
    print("  Mean of per-trace range MAE (m)", scores[:, :, 2].mean(axis=0))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dataset", type=Path)
    parser.add_argument("--baseline", default="v5.0.1", help="Git revision with the original fenced mean")
    args = parser.parse_args()
    locations, fits = calibration(args.dataset)
    with tempfile.TemporaryDirectory() as tmp:
        binaries = build_filters(Path(tmp), args.baseline)
        print("Stationary")
        evaluate((args.dataset / "hst/set_2").glob("*.mbd"), True, locations, fits, binaries)
        print("Moving")
        evaluate((args.dataset / "trk").glob("*_all_sensors.mbd"), False, locations, fits, binaries)

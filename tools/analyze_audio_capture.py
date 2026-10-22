"""Summarize local audio evidence without interpreting counters as listening proof.

Python standard library only. Original PCM stays in audio.pcm; records.jsonl
contains lossless byte ranges and integer timestamps for signal analysis.
"""
import argparse
import collections
import json
from pathlib import Path

NONE = (1 << 64) - 1


def analyze(directory):
    directory = Path(directory)
    pcm = directory / "audio.pcm"
    summary_file = directory / "summary.json"
    summary = json.loads(summary_file.read_text()) if summary_file.exists() else {}
    groups = collections.defaultdict(list)
    requests = []
    configs = []
    notices = []
    size = pcm.stat().st_size
    expected_offset = 0
    with (directory / "records.jsonl").open(encoding="utf-8") as records:
        for line in records:
            r = json.loads(line)
            offset, count = r["pcmOffset"], r["pcmBytes"]
            if offset != expected_offset or offset + count > size:
                raise ValueError("PCM offsets are discontinuous or exceed the recorded file")
            expected_offset += count
            if r["stage"] == "device-request":
                requests.append(r)
            if r["stage"].endswith("-config"):
                configs.append(r)
            if r["stage"].startswith("device-hook-"):
                notices.append(r["stage"])
            groups[(r["stage"], r["pipelineEpoch"], r["branchId"], r["branchGeneration"],
                    r["trackGeneration"], r["segmentRevision"], r.get("pipelineId", ""),
                    r.get("presentationClockEpoch", 0), r.get("sessionGeneration", 0))].append(r)
    if expected_offset != size:
        raise ValueError("PCM has an unindexed tail (capture may have been interrupted)")
    result = []
    for key, rows in sorted(groups.items()):
        previous = None
        gaps, regressions, duration_errors = [], 0, 0
        for row in rows:
            if row["frames"] and row["rate"]:
                if row["duration"] != NONE and abs(row["duration"] - row["frames"] * 1e9 / row["rate"]) > 1e9 / row["rate"] + 1:
                    duration_errors += 1
                if row["pts"] != NONE:
                    if previous:
                        delta = row["pts"] - previous["pts"] - previous["frames"] * 1e9 / previous["rate"]
                        if abs(delta) > 1e9 / row["rate"] + 1:
                            gaps.append(delta / 1e6)
                        if row["pts"] < previous["pts"]:
                            regressions += 1
                    previous = row
        maxima = {name: max(r.get(name, 0) for r in rows) for name in (
            "ingressBuffers", "ingressBytes", "ingressWouldBlock", "appsrcBuffers", "appsrcBytes", "appsrcTime",
            "queueBuffers", "queueBytes", "queueTime")}
        result.append(dict(stage=key[0], pipelineEpoch=key[1], branchId=key[2], branchGeneration=key[3],
                           trackGeneration=key[4], segmentRevision=key[5], records=len(rows),
                           pipelineId=key[6], presentationClockEpoch=key[7], sessionGeneration=key[8],
                           pcmBytes=sum(r["pcmBytes"] for r in rows), frames=sum(r["frames"] for r in rows),
                           formats=sorted({(r["format"], r["rate"], r["channels"], r["layout"]) for r in rows if r["frames"]}),
                           ptsGapCount=len(gaps), ptsGapMinMs=min(gaps, default=0), ptsGapMaxMs=max(gaps, default=0),
                           ptsRegressions=regressions, sampleDurationDisagreements=duration_errors, queueMaxima=maxima))
    ratios = [r["outputFrames"] / r["inputFrames"] for r in requests if r["inputFrames"] > 0]
    return dict(schemaVersion=1, directory=str(directory.resolve()), summary=summary,
                evidenceComplete=bool(summary.get("closed") and not summary.get("ioFailed") and summary.get("rejectedBlocks") == 0),
                nativeHookNotices=notices,
                nativePostSlavePcmAvailable=any(r["stage"] == "device-ringbuffer" and r["pcmBytes"] for rows in groups.values() for r in rows),
                deviceRequestCount=len(requests), deviceOutputInputFrameRatioMin=min(ratios, default=None),
                deviceOutputInputFrameRatioMax=max(ratios, default=None), configs=configs, stages=result,
                limitations=["PTS may only be compared within the same clock domain, epoch, branch and segment.",
                             "WebRTC helper PTS is distinct from product PTS; correlate using hostNs and handoff evidence.",
                             "Device ring PCM is post-slave scheduled audio, not hardware loopback or an audible-quality verdict.",
                             "A rejected capture block is evidence loss, not a proven media playback drop."])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = analyze(args.directory)
    encoded = json.dumps(result, indent=2, ensure_ascii=False) + "\n"
    if args.output:
        args.output.write_text(encoded, encoding="utf-8")
    else:
        print(encoded, end="")


if __name__ == "__main__":
    main()

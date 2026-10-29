"""Known timing/byte corpus for the audio diagnostic report oracle."""
import importlib.util
import json
from pathlib import Path
import tempfile
import sys
sys.dont_write_bytecode = True

spec = importlib.util.spec_from_file_location("report", Path(__file__).parents[1] / "tools/analyze_audio_capture.py")
report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(report)
with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    (root / "audio.pcm").write_bytes(b"\0" * 24)
    (root / "summary.json").write_text(json.dumps(dict(closed=True, ioFailed=False, rejectedBlocks=0)))
    def row(epoch, pts, offset):
        return dict(stage="before-mixer", pipelineEpoch=epoch, branchId=1, branchGeneration=1,
                    trackGeneration=1, segmentRevision=1, frames=4, rate=1000, channels=1,
                    duration=4000000, pts=pts, format="S16LE", layout="interleaved", pcmOffset=offset, pcmBytes=8)
    rows = [row(1, 9007199254740993, 0), row(1, 9007199260740993, 8), row(2, 0, 16)]
    (root / "records.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
    result = report.analyze(root)
    assert result["evidenceComplete"] and not result["nativePostSlavePcmAvailable"]
    assert len(result["stages"]) == 2, "epochs must not be merged into false timestamp regressions"
    first, second = result["stages"]
    assert first["ptsGapCount"] == 1 and first["ptsGapMaxMs"] == 2.0
    assert second["ptsRegressions"] == 0
    (root / "summary.json").write_text(json.dumps(dict(closed=True, ioFailed=False, rejectedBlocks=1)))
    assert not report.analyze(root)["evidenceComplete"], "capture loss must invalidate complete-evidence claims"
    with (root / "audio.pcm").open("ab") as file:
        file.write(b"tail")
    try:
        report.analyze(root)
        raise AssertionError("unindexed PCM must be rejected")
    except ValueError:
        pass
print("Audio report oracle: uint64 timing, known gap, epoch separation, evidence loss and byte integrity passed")

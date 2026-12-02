"""Exercise the MLT/GL export path with generated media. Requires ffmpeg and ffprobe."""
import array
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path


def run(*args):
    return subprocess.check_output(args)


def frame(path, time=2):
    return run("ffmpeg", "-v", "error", "-ss", str(time), "-i", path, "-frames:v", "1",
               "-vf", "scale=96:54", "-pix_fmt", "rgb24", "-f", "rawvideo", "-")


def tone_strength(samples, frequency):
    angle = 2 * math.pi * frequency / 48000
    real = sum(x * math.cos(angle * i) for i, x in enumerate(samples))
    imag = sum(x * math.sin(angle * i) for i, x in enumerate(samples))
    return math.hypot(real, imag) / len(samples)


def test(executable, shader):
    with tempfile.TemporaryDirectory() as temp:
        base = Path(temp)
        source, music, dry, wet = [base / f for f in ("source.mp4", "music.wav", "dry.mp4", "wet.mp4")]
        run("ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=25:d=6",
            "-f", "lavfi", "-i", "sine=frequency=440:duration=6", "-c:v", "libx264",
            "-c:a", "aac", source)
        run("ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=880:duration=4", music)
        run(executable, source, "--export", dry, "--frames", "125")
        run(executable, source, "--audio", music, "--effect", shader, "--export", wet, "--frames", "125")
        streams = json.loads(run("ffprobe", "-v", "error", "-show_streams", "-of", "json", wet))["streams"]
        video, audio = sorted(streams, key=lambda s: s["codec_type"], reverse=True)
        assert (video["codec_name"], video["nb_frames"], video["width"], video["height"]) == ("h264", "125", 1280, 720)
        assert (audio["codec_name"], audio["channels"], audio["sample_rate"]) == ("aac", 2, "48000")
        before, after = frame(dry), frame(wet)
        for right in (False, True):
            errors = []
            for i, (a, b) in enumerate(zip(before, after)):
                x = (i // 3) % 96
                if x in (47, 48) or (x > 48) != right:
                    continue
                errors.append(abs((255 - a if right else a) - b))
            assert sum(errors) / len(errors) < 8, "Unexpected effect pixels"
        for start, music_expected in ((1, True), (4.25, False)):
            samples = array.array("f")
            samples.frombytes(run("ffmpeg", "-v", "error", "-ss", str(start), "-i", wet, "-t", "0.5",
                                  "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"))
            assert tone_strength(samples, 440) > 0.02, "Missing camera audio"
            assert (tone_strength(samples, 880) > 0.02) == music_expected, "Unexpected soundtrack duration"

        # Layer two different sounds over camera audio, leaving the middle sound row empty.
        effect = base / "effect.wav"
        run("ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=1320:duration=1", effect)
        layered = base / "layered.mp4"
        run(executable, source, "--audio", music, "--audio-track", "3", "--audio-at", "25", effect,
            "--export", layered, "--frames", "75")
        for time, effect_expected in ((0.25, False), (1.25, True), (2.25, False)):
            samples = array.array("f")
            samples.frombytes(run("ffmpeg", "-v", "error", "-ss", str(time), "-i", layered, "-t", "0.5",
                                  "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"))
            assert all(tone_strength(samples, hz) > 0.02 for hz in (440, 880)), "Missing underlying audio"
            assert (tone_strength(samples, 1320) > 0.02) == effect_expected, "Sound 3 timing or mix"

        aligned = base / "aligned.mp4"
        run(executable, "--video-at", "50", source, "--audio-at", "25", music,
            "--audio-at", "225", music, "--export", aligned)
        count = run("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                    "stream=nb_frames", "-of", "csv=p=0", aligned)
        assert int(count) == 325, "Final audio clip must extend export"
        for time, visible in ((1.96, False), (2, True), (7.96, True), (8, False)):
            assert (max(frame(aligned, time)) > 20) == visible, "Picture gap or cut is misplaced"
        for time, camera, soundtrack in ((0.25, False, False), (1.25, False, True),
                                          (2.25, True, True), (6.25, True, False),
                                          (8.25, False, False), (9.25, False, True)):
            samples = array.array("f")
            samples.frombytes(run("ffmpeg", "-v", "error", "-ss", str(time), "-i", aligned, "-t", "0.5",
                                  "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"))
            assert (tone_strength(samples, 440) > 0.02) == camera
            assert (tone_strength(samples, 880) > 0.02) == soundtrack


if __name__ == "__main__":
    test(Path(sys.argv[1]).resolve(), Path(__file__).resolve().parents[1] / "assets/Half-Invert.shader")
    print("Verified five-second export, effect placement, and multitrack audio.")

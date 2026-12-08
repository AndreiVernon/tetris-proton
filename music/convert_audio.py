"""Convert music/*.flac to the raw audio embedded by src/audio_data.S.

Output: music/bin/<name>.bin, G.711 mu-law mono 44.1 kHz, one byte per sample.
mu-law steps are fine near zero and coarse near full scale, so quiet passages and fades
keep detail that 8-bit linear loses.

Every track is normalized to the same integrated loudness (ITU BS.1770, via pyloudnorm).
BS.1770 needs at least one 400 ms block, so shorter clips are measured looped; looping
leaves the mean square, and so the loudness, unchanged.

Samples pushed past full scale by the gain are clipped instead of turning the whole track
down, since a few outlier samples would otherwise cost every other sample resolution.
If clipping would remove more than --max-clip-err of the track's energy, the clipped part
is the sound itself rather than outliers, so that track's gain is lowered until it doesn't.

Requires: pip install numpy scipy soundfile pyloudnorm
After converting, clean the PlatformIO build: it does not notice changed .bin files.
"""

import argparse
from math import ceil, gcd
from pathlib import Path

import numpy as np
import pyloudnorm as pyln
import soundfile as sf
from scipy.signal import resample_poly

RATE = 44100
BLOCK_S = 0.4  # BS.1770 gating block



def mulaw_decode_table():
    # G.711 mu-law expansion, must match src/sound.c
    table = []
    for byte in range(256):
        b = ~byte & 0xFF
        sample = ((((b & 0x0F) << 3) + 0x84) << ((b >> 4) & 7)) - 0x84
        table.append(-sample if b & 0x80 else sample)
    return np.array(table)


MULAW = mulaw_decode_table()
MULAW_MAX = MULAW.max()  # 32124: full scale is a little under 16-bit full scale


def load_mono(path):
    data, rate = sf.read(path, dtype="float64", always_2d=True)
    mono = data.mean(axis=1)
    if rate != RATE:
        g = gcd(rate, RATE)
        mono = resample_poly(mono, RATE // g, rate // g)
    return mono


def loudness(meter, x):
    min_len = int(BLOCK_S * RATE) + 1
    if len(x) < min_len:
        x = np.tile(x, ceil(min_len / len(x)))
    return meter.integrated_loudness(x)


def clip_err_db(y):
    # energy removed by clipping, relative to the signal
    full = MULAW_MAX / 32768
    err = y - np.clip(y, -full, full)
    e = np.sum(err**2)
    return 10 * np.log10(e / np.sum(y**2)) if e > 0 else float("-inf")


def longest_run(mask):
    best = run = 0
    for m in mask:
        run = run + 1 if m else 0
        best = max(best, run)
    return best


def mulaw_encode(x):
    """Each sample becomes the code that decodes closest to it.
    Returns the codes, which samples clipped, and the noise the encoding adds in dB of the signal."""
    values, codes = np.unique(MULAW, return_index=True)
    s = x * 32768
    hi = np.clip(np.searchsorted(values, s), 1, len(values) - 1)
    nearest = np.where(s - values[hi - 1] < values[hi] - s, hi - 1, hi)
    decoded = values[nearest]
    clipped = np.abs(s) > MULAW_MAX
    unclipped = np.clip(s, -MULAW_MAX, MULAW_MAX)
    noise = np.sum((decoded - unclipped) ** 2)
    noise_db = 10 * np.log10(noise / np.sum(s**2)) if noise else float("-inf")
    return codes[nearest].astype(np.uint8).tobytes(), clipped, noise_db


def main():
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("-t", "--target", type=float, default=-16.0, help="target loudness in LUFS (default -16)")
    parser.add_argument("-c", "--max-clip-err", type=float, default=-40.0,
                        help="most clipping allowed, in dB of the track's energy (default -40)")
    parser.add_argument("-i", "--input", type=Path, default=here, help="folder of .flac files (default: this folder)")
    parser.add_argument("-o", "--output", type=Path, default=here / "bin", help="output folder (default: bin/)")
    args = parser.parse_args()

    args.output.mkdir(exist_ok=True)
    meter = pyln.Meter(RATE)

    print(f"{'track':16} {'LUFS':>6} {'gain':>6} {'peak':>7}  {'clipped':>8} {'%':>7} {'run':>4} {'clip err':>9} {'mu-law err':>10}")
    for path in sorted(args.input.glob("*.flac")):
        x = load_mono(path)
        lufs = loudness(meter, x)
        gain_db = args.target - lufs
        limited = False
        while clip_err_db(x * 10 ** (gain_db / 20)) > args.max_clip_err:
            gain_db -= 0.1
            limited = True
        y = x * 10 ** (gain_db / 20)

        codes, clipped, codec_db = mulaw_encode(y)
        (args.output / f"{path.stem}.bin").write_bytes(codes)

        peak_db = 20 * np.log10(np.max(np.abs(y)) * 32768 / MULAW_MAX)
        n_clip = int(clipped.sum())
        print(
            f"{path.stem:16} {lufs:6.1f} {gain_db:+6.1f} {peak_db:+6.1f}dB"
            f"  {n_clip:8} {100 * n_clip / len(y):6.3f}% {longest_run(clipped):4} {clip_err_db(y):7.1f}dB"
            f" {codec_db:8.1f}dB"
            + ("  (gain limited)" if limited else ""),
            flush=True,
        )

    print("\npeak: before clipping, relative to full scale")
    print("run: longest stretch of consecutive clipped samples")
    print("clip err: energy removed by clipping, relative to the track")
    print("mu-law err: noise added by the mu-law encoding, relative to the track")
    print(f"gain limited: lowered from the target so clip err stays under {args.max_clip_err:g} dB")
    print("Clean the PlatformIO build before building: it does not notice changed .bin files")


if __name__ == "__main__":
    main()

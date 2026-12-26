"""Your voice in, SC-02 phonemes out: calibration, recognition and mimicry, with plain signal processing (no trained model).

How it works, 100 times a second on a 25 ms slice of 16 kHz audio:
  - loudness (silence or not), and pitch with voicing by YIN (de Cheveigne & Kawahara, 2002);
  - the spectrum's shape as 12 mel-cepstral coefficients, compared with the frames you recorded for each sound when you
    calibrated (nearest neighbours), with a penalty when voicing disagrees;
  - a best path through those per-frame costs (Viterbi) with a price on every change, so a sound must hold to be heard;
  - stops (p t k b d g) from their pattern: a short silence, then a burst, then a vowel; which one from the burst's spectrum.
Then each sound becomes an SC-02 phoneme with its length, and your pitch, relative to your own normal pitch, becomes @semi.

Needs numpy (and, to record, PulseAudio or PipeWire, or else sounddevice).  Command line: sc02py --calibrate, --mimic (see the README).
"""
import json
import os
import sys
import wave

import numpy as np

from . import pulse

SR = 16000          # analysis rate
HOP = 160           # 10 ms
WIN = 400           # 25 ms for the spectrum
PWIN = 640          # 40 ms for pitch
FMIN, FMAX = 60.0, 500.0
NCEP = 12

# The calibration script: (what to show, label, kind).  "word": an hVd word, its vowel is the label; "hold": a sound held.
SCRIPT = [
    ("heed", "IY", "word"), ("hid", "IH", "word"), ("head", "EH", "word"), ("had", "AE", "word"),
    ("hod (as in 'odd')", "AA", "word"), ("hawed (as in 'awed')", "AO", "word"), ("hood", "UH", "word"),
    ("who'd", "UW", "word"), ("hud (as in 'mud')", "AH", "word"), ("heard", "ER", "word"), ("hoed", "OW", "word"),
    ("a long 'sss' (hiss)", "S", "hold"), ("a long 'shh'", "SH", "hold"), ("a long 'fff'", "F", "hold"),
    ("a long 'th' (as in 'thin')", "TH", "hold"), ("a long 'vvv'", "V", "hold"), ("a long 'zzz'", "Z", "hold"),
    ("a long 'mmm'", "M", "hold"), ("a long 'nnn'", "N", "hold"), ("a long 'lll'", "L", "hold"),
    ("a long 'rrr' (as in 'err')", "R", "hold"), ("a long breathy 'hhh' (a sigh)", "HH", "hold"),
]
VOICED = {"IY", "IH", "EH", "AE", "AA", "AO", "UH", "UW", "AH", "ER", "OW", "V", "Z", "M", "N", "L", "R"}
VOWELS = {"IY", "IH", "EH", "AE", "AA", "AO", "UH", "UW", "AH", "ER", "OW"}

# recognised sound -> SC-02 phonemes; the duration digit is filled in from how long you held it
TO_SC02 = {"IY": "E", "IH": "I", "EH": "EH", "AE": "AE", "AA": "AH", "AO": "AW", "UH": "OO", "UW": "U", "AH": "UH3",
           "ER": "ER", "OW": "O", "S": "S", "SH": "SCH", "F": "F", "TH": "TH", "V": "V", "Z": "Z", "M": "M", "N": "N",
           "L": "L", "R": "R", "HH": "HF", "SIL": "PA"}
STOPS = {"P": "P.2", "T": "T.2 TH.3", "K": "K.2", "B": "HVC.2 B.3", "D": "D.2", "G": "K.2 KV.3"}


class ListenError(Exception):
    pass


# --------------------------------------------------------------------------------------------------------- audio in

def read_wav(path):
    """A WAV file (8/16/24/32-bit PCM, any rate, mono or stereo) -> float mono at 16 kHz."""
    with wave.open(path, "rb") as w:
        ch, width, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    if width == 1:
        x = (np.frombuffer(raw, np.uint8).astype(np.float32) - 128.0) / 128.0
    elif width == 2:
        x = np.frombuffer(raw, "<i2").astype(np.float32) / 32768.0
    elif width == 3:
        b = np.frombuffer(raw, np.uint8).reshape(-1, 3).astype(np.int32)
        x = ((b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)) << 8 >> 8).astype(np.float32) / 8388608.0
    elif width == 4:
        x = np.frombuffer(raw, "<i4").astype(np.float32) / 2147483648.0
    else:
        raise ListenError("%s: unsupported sample width" % path)
    x = x.reshape(-1, ch).mean(axis=1)
    return resample(x, rate)


def resample(x, rate, to=SR):
    """Resample by windowed-sinc lowpass then linear interpolation (good enough for analysis)."""
    x = np.asarray(x, np.float32)
    if rate == to:
        return x
    if rate > to:                                   # lowpass below the new Nyquist first
        fc = 0.45 * to / rate
        n = np.arange(-64, 65)
        h = np.sinc(2 * fc * n) * np.hamming(len(n))
        x = np.convolve(x, (h / h.sum()).astype(np.float32), mode="same")
    t = np.arange(0, len(x) * to / rate) * rate / to
    return np.interp(t, np.arange(len(x)), x).astype(np.float32)


def record(seconds, prompt=None):
    """Record at 16 kHz from the microphone chosen in the system's sound settings (without a sound server: PortAudio's
    default one)."""
    if prompt:
        print(prompt, flush=True)
    try:
        return np.frombuffer(pulse.record(seconds, SR), np.float32)
    except pulse.Unavailable:
        pass
    try:
        import sounddevice as sd
    except (ImportError, OSError) as e:
        raise ListenError("recording needs PulseAudio or PipeWire, or sounddevice (./setup.sh installs it): %s" % e)
    try:
        x = sd.rec(int(seconds * SR), samplerate=SR, channels=1, dtype="float32")
        sd.wait()
    except Exception as e:                          # PortAudio: no microphone, device busy...
        raise ListenError("could not record from the microphone: %s" % e)
    return x[:, 0]


# ------------------------------------------------------------------------------------------------------ analysis

def _mel_bank(nfft=512, nbands=26, lo=80.0, hi=7600.0):
    mel = lambda f: 2595.0 * np.log10(1.0 + f / 700.0)
    imel = lambda m: 700.0 * (10 ** (m / 2595.0) - 1.0)
    pts = imel(np.linspace(mel(lo), mel(hi), nbands + 2))
    bins = np.fft.rfftfreq(nfft, 1.0 / SR)
    fb = np.zeros((nbands, len(bins)), np.float32)
    for i in range(nbands):
        l, c, r = pts[i], pts[i + 1], pts[i + 2]
        fb[i] = np.clip(np.minimum((bins - l) / (c - l), (r - bins) / (r - c)), 0, None)
    return fb


_FB = _mel_bank()
_DCT = np.cos(np.pi / 26 * (np.arange(26)[None, :] + 0.5) * np.arange(NCEP + 1)[:, None]).astype(np.float32)


def analyse(x, last=False):
    """-> dict of per-frame arrays (100 a second): db (loudness), f0 (Hz, 0 if unvoiced), ap (aperiodicity 0..1),
    cep (frames x 12), hf (share of energy above 3.5 kHz), cent (spectral centroid, Hz).
    last=True: only the newest frame whose windows fit in x (for live use; give it at least 40 ms)."""
    x = np.asarray(x, np.float32)
    pad = np.concatenate([np.zeros(PWIN, np.float32), x, np.zeros(PWIN, np.float32)])
    if last:
        centres = np.array([PWIN + len(x) - PWIN // 2])
    else:
        centres = PWIN + np.arange(max(0, len(x) // HOP)) * HOP + HOP // 2
    # spectrum
    pre = np.concatenate([[0.0], pad[1:] - 0.97 * pad[:-1]]).astype(np.float32)
    idx = centres[:, None] + np.arange(-WIN // 2, WIN // 2)[None, :]
    fr = pre[idx] * np.hamming(WIN).astype(np.float32)
    P = np.abs(np.fft.rfft(fr, 512, axis=1)) ** 2 + 1e-12
    logmel = np.log(P @ _FB.T + 1e-9)
    cep = logmel @ _DCT.T
    raw = pad[idx]
    db = 10 * np.log10(np.mean(raw ** 2, axis=1) + 1e-12)
    freqs = np.fft.rfftfreq(512, 1.0 / SR)
    tot = P.sum(axis=1)
    hf = P[:, freqs > 3500].sum(axis=1) / tot
    cent = (P * freqs).sum(axis=1) / tot
    f0, ap = _yin(pad, centres)
    return {"db": db, "f0": f0, "ap": ap, "cep": cep[:, 1:NCEP + 1], "hf": hf, "cent": cent}


def _yin(pad, centres):
    maxlag, minlag = int(SR / FMIN), int(SR / FMAX)
    W = PWIN - maxlag
    idx = centres[:, None] + np.arange(-PWIN // 2, PWIN // 2)[None, :]
    fr = pad[idx].astype(np.float64)
    fr -= fr.mean(axis=1, keepdims=True)
    M = 1 << int(np.ceil(np.log2(PWIN + W)))
    A = np.fft.rfft(fr[:, :W], M, axis=1)
    B = np.fft.rfft(fr, M, axis=1)
    r = np.fft.irfft(np.conj(A) * B, M, axis=1)[:, :maxlag + 1]
    c = np.concatenate([np.zeros((len(fr), 1)), np.cumsum(fr ** 2, axis=1)], axis=1)
    e0 = c[:, W][:, None]
    tau = np.arange(maxlag + 1)
    et = c[:, tau + W] - c[:, tau]
    d = np.maximum(e0 + et - 2 * r, 0.0)
    cm = np.cumsum(d[:, 1:], axis=1)
    dn = np.ones_like(d)
    dn[:, 1:] = d[:, 1:] * tau[1:] / np.maximum(cm, 1e-12)
    f0 = np.zeros(len(fr))
    ap = np.ones(len(fr))
    for i in range(len(fr)):
        row = dn[i]
        below = np.nonzero(row[minlag:maxlag] < 0.15)[0]
        if len(below):
            t = minlag + below[0]
            while t + 1 < maxlag and row[t + 1] < row[t]:
                t += 1
        else:
            t = minlag + int(np.argmin(row[minlag:maxlag]))
        ap[i] = row[t]
        if 1 <= t < maxlag:                                  # parabolic refinement
            a, b, cc = row[t - 1], row[t], row[t + 1]
            den = a - 2 * b + cc
            t = t + (0.5 * (a - cc) / den if den > 0 else 0.0)
        f0[i] = SR / t if ap[i] < 0.3 else 0.0
    return f0, ap


def speech_spans(db, floor, min_len=12, min_gap=25):
    """Runs of frames louder than the floor: [(start, end)], gaps shorter than min_gap merged, runs shorter than min_len
    dropped."""
    on = db > floor
    spans, i, n = [], 0, len(db)
    while i < n:
        if on[i]:
            j = i
            while j < n and on[j]:
                j += 1
            spans.append([i, j])
            i = j
        else:
            i += 1
    merged = []
    for s in spans:
        if merged and s[0] - merged[-1][1] < min_gap:
            merged[-1][1] = s[1]
        else:
            merged.append(s)
    return [(a, b) for a, b in merged if b - a >= min_len]


def _levels(db):
    """(noise floor, speech level) in dB from a recording's loudness histogram"""
    lo, hi = np.percentile(db, 10), np.percentile(db, 95)
    return lo, hi


def speech_floor(noise, speech):
    """the loudness above which a frame is speech: 10 dB over the room, but never more than 45 dB under the speech (so
    weak sounds like f and th count, and a noisy room does not)"""
    return max(noise + 10.0, speech - 45.0) if speech - noise > 12.0 else noise + 0.5 * (speech - noise)


# --------------------------------------------------------------------------------------------------- calibration

def default_profile_path():
    if os.environ.get("SC02PY_PROFILE"):
        return os.environ["SC02PY_PROFILE"]
    if sys.platform == "win32":
        base = os.environ.get("APPDATA", os.path.expanduser("~"))
    else:
        base = os.environ.get("XDG_CONFIG_HOME", os.path.join(os.path.expanduser("~"), ".config"))
    return os.path.join(base, "sc02py", "voice.json")


def script_text():
    lines = ["Read these aloud in order, at your normal pitch and loudness, with about a second of silence before the",
             "first and between each one.  For 'a long ...' hold the sound for about a second.", ""]
    for k, (prompt, _, _) in enumerate(SCRIPT, 1):
        lines.append("  %2d. %s" % (k, prompt))
    return "\n".join(lines)


def _take_frames(a, span, kind):
    """the steady frames of one calibration item"""
    s, e = span
    if kind == "word":                         # the vowel: voiced frames, then the loudest middle part of those
        v = [i for i in range(s, e) if a["f0"][i] > 0]
        if len(v) < 5:
            v = list(range(s, e))
        v0, v1 = v[0], v[-1] + 1
        n = v1 - v0
        return list(range(v0 + n // 4, v1 - n // 4)) or v
    n = e - s
    return list(range(s + n // 5, e - n // 5)) or list(range(s, e))


def build_profile(items, noise_db):
    """items: [(label, analysis, span)] -> the profile dict"""
    ex, f0s, levels = {}, [], []
    for label, a, span in items:
        fr = _take_frames(a, span, next(k for _, l, k in SCRIPT if l == label))
        ex.setdefault(label, []).extend(a["cep"][fr].tolist())
        if label in VOWELS:
            f0s.extend(float(f) for f in a["f0"][fr] if f > 0)
            levels.extend(a["db"][fr].tolist())
    allc = np.array([c for v in ex.values() for c in v])
    mean, std = allc.mean(axis=0), allc.std(axis=0) + 1e-6
    if not f0s:
        raise ListenError("no voiced vowels found in the calibration: check the microphone and try again")
    return {"version": 1, "exemplars": ex, "mean": mean.tolist(), "std": std.tolist(),
            "f0": float(np.median(f0s)), "noise_db": float(noise_db), "speech_db": float(np.median(levels))}


def calibrate_from_wav(path):
    x = read_wav(path)
    a = analyse(x)
    noise, speech = _levels(a["db"])
    spans = speech_spans(a["db"], speech_floor(noise, speech))
    if len(spans) != len(SCRIPT):
        found = ", ".join("%.1f-%.1fs" % (s / 100.0, e / 100.0) for s, e in spans)
        raise ListenError("%s: expected %d items separated by pauses, found %d (%s).  Leave a clear second of silence "
                          "between items and try again." % (path, len(SCRIPT), len(spans), found))
    return build_profile([(SCRIPT[k][1], a, spans[k]) for k in range(len(SCRIPT))], noise)


def calibrate_live():
    print("Calibration: say each item when asked, at your normal pitch and loudness.  Ctrl-C stops.\n")
    input("First, the room's noise: press Enter, then stay quiet for a second. ")
    q = analyse(record(1.0, "  (quiet...)"))
    noise = float(np.percentile(q["db"], 50))
    items = []
    k = 0
    while k < len(SCRIPT):
        prompt, label, kind = SCRIPT[k]
        input("\n%2d/%d  Say: %s   [Enter, then speak] " % (k + 1, len(SCRIPT), prompt))
        x = record(2.5 if kind == "hold" else 2.0, "  (recording...)")
        a = analyse(x)
        spans = speech_spans(a["db"], noise + 10.0, min_len=8)
        if not spans:
            print("  I didn't hear anything there; once more.")
            continue
        if np.max(np.abs(x)) > 0.99:
            print("  (that was loud enough to clip: a little further from the microphone may help)")
        items.append((label, a, max(spans, key=lambda s: s[1] - s[0])))
        k += 1
    return build_profile(items, noise)


def save_profile(profile, path):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w") as f:
        json.dump(profile, f)


def load_profile(path):
    try:
        with open(path) as f:
            p = json.load(f)
    except FileNotFoundError:
        raise ListenError("no voice profile at %s: run  sc02py --calibrate  first" % path)
    return p


# --------------------------------------------------------------------------------------------------- recognition

class Recogniser:
    def __init__(self, profile, k=5):
        self.p = profile
        self.labels = sorted(profile["exemplars"]) + ["SIL"]
        self.mean = np.array(profile["mean"])
        self.std = np.array(profile["std"])
        self.ex = {l: (np.array(v) - self.mean) / self.std for l, v in profile["exemplars"].items()}
        self.k = k

    def costs(self, a, floor):
        """per-frame cost of each label: distance to that label's nearest calibration frames, plus voicing and silence
        penalties"""
        z = (a["cep"] - self.mean) / self.std
        n = len(z)
        C = np.zeros((n, len(self.labels)))
        loud = a["db"] > floor
        voiced = a["f0"] > 0
        for j, l in enumerate(self.labels[:-1]):
            d = np.sqrt(((z[:, None, :] - self.ex[l][None, :, :]) ** 2).sum(axis=2))
            kk = min(self.k, d.shape[1])
            C[:, j] = np.sort(d, axis=1)[:, :kk].mean(axis=1) / np.sqrt(NCEP)
            C[:, j] += np.where(voiced != (l in VOICED), 0.8, 0.0)
            C[:, j] += np.where(loud, 0.0, 3.0)
        C[:, -1] = np.where(loud, 3.0, 0.0)
        return C

    @staticmethod
    def viterbi(C, switch=1.2):
        n, m = C.shape
        if n == 0:
            return []
        D = C[0].copy()
        back = np.zeros((n, m), np.int32)
        for t in range(1, n):
            best = int(np.argmin(D))
            stay = D
            move = D[best] + switch
            back[t] = np.where(stay <= move, np.arange(m), best)
            D = np.minimum(stay, move) + C[t]
        path = [int(np.argmin(D))]
        for t in range(n - 1, 0, -1):
            path.append(int(back[t][path[-1]]))
        return path[::-1]

    def segments(self, a, floor):
        """-> [(label, start_frame, end_frame)] with stops found and very short pieces absorbed"""
        path = self.viterbi(self.costs(a, floor))
        segs = []
        for t, j in enumerate(path):
            l = self.labels[j]
            if segs and segs[-1][0] == l:
                segs[-1][2] = t + 1
            else:
                segs.append([l, t, t + 1])
        return _find_stops([tuple(s) for s in segs], a)


UNVOICED_FRIC = ("S", "SH", "F", "TH", "HH")


def _find_stops(segs, a):
    """Stops from their pattern.  A short hiss (70 ms or less) after a silence or between voiced sounds, before a voiced
    one, is a burst: p t k by where its energy sits.  A short silence (under 150 ms) inside speech then a sudden vowel is
    a voiced stop: b d g the same way."""
    out = []
    i = 0
    while i < len(segs):
        l, s, e = segs[i]
        nxt = segs[i + 1] if i + 1 < len(segs) else None
        prev_ok = not out or out[-1][0] == "SIL" or out[-1][0] in VOICED
        if l in UNVOICED_FRIC and e - s <= 7 and prev_ok and nxt and nxt[0] in VOICED:
            cent = float(np.mean(a["cent"][s:e]))
            stop = "T" if cent > 4000 else "K" if cent > 2000 else "P"
            if out and out[-1][0] == "SIL" and out[-1][2] - out[-1][1] <= 15:       # its closure joins it
                _, cs, _ = out.pop()
                s = cs
            out.append((stop, s, e))
            i += 1
            continue
        if l == "SIL" and 2 <= e - s <= 15 and out and out[-1][0] != "SIL" and nxt and nxt[0] in VOWELS:
            ns, ne = nxt[1], nxt[2]
            burst = list(range(ns, min(ns + 2, ne)))
            jump = float(np.max(a["db"][burst]) - np.mean(a["db"][s:e]))
            if jump > 12:
                cent = float(np.mean(a["cent"][burst]))
                out.append(("D" if cent > 3000 else "G" if cent > 1500 else "B", s, ns + 1))
                out.append((nxt[0], ns + 1, ne))
                i += 2
                continue
        out.append((l, s, e))
        i += 1
    return out


# ------------------------------------------------------------------------------------------------ to SC-02 phonemes

def frame_ms(rate, xck=1000000):
    return 4096.0 * (16 - rate) / xck * 1000.0


def to_phonemes(segs, a, profile, rate=10, follow="relative", scale=1.0, clamp=12):
    """segments -> an SC-02 phoneme string: each sound as long as you held it (in the chip's frames at this rate, longer
    ones repeated), and with follow="relative" your pitch relative to your normal pitch as @semi."""
    fm = frame_ms(rate)
    out, cur = [], None
    base = profile["f0"]
    for l, s, e in segs:
        ms = (e - s) * 10.0
        if l in STOPS:
            out.append(STOPS[l])
            continue
        name = TO_SC02.get(l)
        if name is None:
            continue
        n = max(1, int(round(ms / fm)))
        chunks = []
        while n > 0:
            c = min(4, n)
            chunks.append(c)
            n -= c
        pos = s
        for c in chunks:
            span = max(1, int(round(c * fm / 10.0)))
            if follow == "relative" and l in VOICED:
                f = a["f0"][pos:pos + span]
                f = f[f > 0]
                if len(f):
                    semi = int(round(12 * np.log2(np.median(f) / base) * scale))
                    semi = max(-clamp, min(clamp, semi))
                    if semi != cur:
                        out.append("@semi=%+d" % semi if semi else "@semi=0")
                        cur = semi
            out.append("%s.%d" % (name, 4 - c))
            pos += span
    while out and out[-1].startswith("PA"):
        out.pop()
    return " ".join(out + ["PA"])


def mimic_wav(path, profile, rate=10, follow="relative", scale=1.0):
    x = read_wav(path)
    a = analyse(x)
    noise = min(profile["noise_db"], float(np.percentile(a["db"], 10)))
    floor = speech_floor(noise, profile["speech_db"])
    segs = Recogniser(profile).segments(a, floor)
    return to_phonemes(segs, a, profile, rate, follow, scale), segs


# ------------------------------------------------------------------------------------------------------- the mask

class Mask:
    """Live: your voice in, the chip out, 10 ms at a time.  feed() takes a block of input at `rate` and returns the same
    number of output samples.  The phoneme changes when a new sound has held for `hold` frames; pitch and loudness follow
    every frame.  Writes the chip's registers directly (strict A/R timing, so writes land at once)."""

    def __init__(self, profile, rate=48000, pitch=100.0, follow="relative", scale=1.0, clamp=12, tone=None, bass=0,
                 lowpass=0, hold=3, artic=5, chip_rate=None):
        from . import Chip, phoneme_code
        if rate % SR:
            raise ListenError("the mask runs at a multiple of 16 kHz (48000 or 32000); got %d" % rate)
        self.rate, self.dec = rate, rate // SR
        self.p, self.rec = profile, Recogniser(profile)
        self.labels = self.rec.labels
        self.follow, self.scale, self.clamp, self.hold = follow, scale, clamp, hold
        self.noise = profile["noise_db"]
        self.floor = speech_floor(self.noise, profile["speech_db"])
        self.chip = Chip(out_rate=chip_rate or rate, strict_ar=True)
        self.chip.set_bass(bass)
        self.chip.set_lowpass(lowpass)
        self.tone = 0xE4 if tone is None else tone
        self.artic = artic
        self.chip.power_on(3, rate=10, artic=artic, amp=0, tone=self.tone)
        self.chip.set_tract("PA")          # a neutral tract: from the power-up zeros, the first sound glided in like an R
        self.code = {name: phoneme_code(name) for name in set(TO_SC02.values()) | {"P", "T", "K", "B", "D", "KV"}}
        n = np.arange(-24, 25)
        h = np.sinc(2 * 0.45 / self.dec * n) * np.hamming(len(n))
        self.lp = (h / h.sum()).astype(np.float32)
        self.tail = np.zeros(len(self.lp) - 1, np.float32)
        self.phase = 0
        self.buf = np.zeros(PWIN + 2 * HOP, np.float32)
        self.cur, self.cand, self.count = "SIL", None, 0
        self.quiet = 0                     # frames of silence so far (for stops)
        self.quiet_db = []
        self.f0s = []
        self.semi, self.amp = None, 0
        self._bank = 1 if pitch >= 1e6 / (8 * 2048) * 0.94 else 0
        self.base = pitch
        self._write_pitch(0)
        self._phoneme("PA")

    # ---- the chip side
    def _write_pitch(self, semi):
        if semi == self.semi:
            return
        self.semi = semi
        hz = self.base * 2 ** (semi / 12.0)
        b = self._bank
        I = b * 2048 + np.arange(32)[:, None] * 64 + np.arange(8)[None, :]
        f = 1e6 / (8.0 * (4096 - I))
        hi, lo = np.unravel_index(np.argmin(np.abs(np.log(f / hz))), f.shape)
        self.chip.write(1, (int(hi) << 3) | 2)                               # a quick glide: it changes every 10 ms
        self.chip.write(2, (10 << 4) | (b << 3) | int(lo))

    def _write_amp(self, amp):
        if amp != self.amp:
            self.amp = amp
            self.chip.write(3, (self.artic << 4) | amp)

    def _phoneme(self, name, dur=0):
        self.chip.write(0, (dur << 6) | self.code[name])

    # ---- one 10 ms frame of analysis and control
    def _frame(self):
        a = analyse(self.buf, last=True)
        db, f0, cent = float(a["db"][0]), float(a["f0"][0]), float(a["cent"][0])
        loud = db > self.floor
        if loud:
            j = int(np.argmin(self.rec.costs(a, self.floor)[0]))
            label = self.labels[j]
        else:
            label = "SIL"
        # stops: a sudden start after a silence
        if self.cur == "SIL" and loud and self.quiet >= 3 and self.quiet_db:
            jump = db - float(np.mean(self.quiet_db[-10:]))
            if jump > 15:
                if f0 <= 0:
                    stop = "T" if cent > 4000 else "K" if cent > 2000 else "P"
                elif self.quiet <= 15:
                    stop = "D" if cent > 3000 else "KV" if cent > 1500 else "B"
                else:
                    stop = None
                if stop:
                    self._phoneme(stop, 2)
                    self.cur, self.cand, self.count = stop, None, 0
                    self.quiet = 0
                    return
        if loud:
            self.quiet = 0
        else:
            self.quiet += 1
            self.quiet_db.append(db)
            del self.quiet_db[:-20]
        # the phoneme: switch once a new sound has held long enough (silence a little sooner)
        if label == self.cur:
            self.cand, self.count = None, 0
        elif label == self.cand:
            self.count += 1
        else:
            self.cand, self.count = label, 1
        if self.cand is not None and self.count >= (2 if self.cand == "SIL" else self.hold):
            self.cur, self.cand, self.count = self.cand, None, 0
            self._phoneme(TO_SC02[self.cur])
        # loudness: 15 at your normal level, a step down for every 2 dB under it
        self._write_amp(0 if not loud else int(max(1, min(15, 15 + round((db - self.p["speech_db"]) / 2.0)))))
        # pitch: relative to your normal pitch, the median of the last few voiced frames
        if f0 > 0:
            self.f0s.append(f0)
            del self.f0s[:-5]
            if self.follow == "relative":
                semi = 12 * np.log2(float(np.median(self.f0s)) / self.p["f0"]) * self.scale
                self._write_pitch(int(max(-self.clamp, min(self.clamp, round(semi)))))

    def feed(self, block):
        """block: float input at self.rate -> float output, the same length"""
        x = np.concatenate([self.tail, np.asarray(block, np.float32)])
        y = np.convolve(x, self.lp, mode="valid")
        self.tail = x[-(len(self.lp) - 1):]
        start = (-self.phase) % self.dec
        d = y[start::self.dec]
        self.phase = (self.phase + len(block)) % self.dec
        out = []
        for k in range(0, len(d), HOP):
            piece = d[k:k + HOP]
            self.buf = np.concatenate([self.buf[len(piece):], piece])
            if len(piece) == HOP:
                self._frame()
        n = len(block)
        return np.frombuffer(self.chip.render(n, floats=True), np.float32)


def mask_wav(path, profile, out_rate=48000, **kw):
    """the mask on a recording, 10 ms blocks at a time, exactly as live: -> float output at out_rate"""
    x = read_wav(path)
    x = resample(x, SR, out_rate) if out_rate != SR else x
    m = Mask(profile, rate=out_rate, **kw)
    blk = out_rate // 100
    return np.concatenate([m.feed(x[i:i + blk]) for i in range(0, len(x) - blk + 1, blk)])


def _mask_pulse(m, rate, hello):
    blk = rate // 100
    with pulse.open_stream(rate, latency=0.04) as out, \
            pulse.open_stream(rate, record=True, latency=0.01, name="microphone") as mic:
        print(hello, flush=True)
        try:
            while True:
                out.write(m.feed(np.frombuffer(mic.read(blk * 4), np.float32)).tobytes())
        except KeyboardInterrupt:
            pass


def mask_live(profile, rate=48000, device=None, **kw):
    """run the mask until Ctrl-C, on the microphone and speakers chosen in the system's sound settings; with device=, or
    without a sound server, on PortAudio's"""
    m = Mask(profile, rate=rate, **kw)
    hello = "Speak: the chip says it back.  Use headphones, or it will hear itself.  Ctrl-C stops."
    if device is None:
        try:
            return _mask_pulse(m, rate, hello)
        except pulse.Unavailable:
            pass
    try:
        import sounddevice as sd
    except (ImportError, OSError) as e:
        raise ListenError("the mask needs PulseAudio or PipeWire, or sounddevice (./setup.sh installs it): %s" % e)
    errors = []

    def cb(indata, outdata, frames, t, status):
        try:
            outdata[:, 0] = m.feed(indata[:, 0])
        except Exception as e:                       # never let the audio thread die silently
            errors.append(e)
            outdata[:] = 0
            raise sd.CallbackAbort

    print(hello, flush=True)
    try:
        stream = sd.Stream(samplerate=rate, blocksize=rate // 100, channels=1, dtype="float32", latency="low",
                           device=device, callback=cb)
    except Exception as e:
        raise ListenError("could not open the microphone and speakers together: %s (try --device)" % e)
    with stream:
        try:
            while not errors:
                sd.sleep(200)
        except KeyboardInterrupt:
            pass
    if errors:
        raise errors[0]

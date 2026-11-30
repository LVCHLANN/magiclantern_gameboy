#!/usr/bin/env python3
"""Turn the music in your own Doom WAD into WAV files for Doom on the Canon 200D.

Needs Python 3.8 or newer and nothing else. The music is played by a small built-in
FM synthesiser, using the AdLib instruments stored in the WAD itself (GENMIDI). It is
an approximation of an AdLib card, not an exact emulation.

  ./doom_music.py DOOM.WAD --list
  ./doom_music.py DOOM.WAD                          convert everything into ./doom_music_wav
  ./doom_music.py DOOM.WAD --tracks E1M1,E1M2       convert some
  ./doom_music.py DOOM.WAD --install --card /Volumes/EOS_DIGITAL    convert and put on the card

Doom's music is copyrighted. The WAVs are for your own use: don't share or upload them.

Part of the 200D Doom port. GPL version 2 or later.
"""
import argparse
import array
import concurrent.futures
import hashlib
import math
import os
import shutil
import struct
import sys
import tempfile

RATE = 48000          # the only format tested on the camera: 48 kHz, 16-bit, stereo
TICKS = 140           # MUS ticks per second
BLOCK = 64            # samples between parameter updates
MAX_VOICES = 18       # like an OPL3
PERCUSSION = 15       # MUS percussion channel
MAX_SECONDS = 20 * 60


class MusicError(Exception):
    pass


# ---------------------------------------------------------------- WAD

def read_wad(path):
    """Return {lump name: bytes} for the music lumps and GENMIDI."""
    size = os.path.getsize(path)
    lumps = {}
    with open(path, "rb") as f:
        head = f.read(12)
        if len(head) < 12 or head[:4] not in (b"IWAD", b"PWAD"):
            raise MusicError("%s is not a WAD file" % path)
        count, offset = struct.unpack("<ii", head[4:])
        if count < 0 or offset < 12 or offset + count * 16 > size:
            raise MusicError("%s is damaged: its directory is outside the file" % path)
        f.seek(offset)
        directory = f.read(count * 16)
        for i in range(count):
            pos, length, raw = struct.unpack_from("<ii8s", directory, i * 16)
            name = raw.split(b"\0")[0].decode("ascii", "replace").upper()
            if name != "GENMIDI" and not name.startswith("D_"):
                continue
            # the name becomes a file name, so only allow plain ones
            if not all(c.isalnum() or c == "_" for c in name):
                continue
            if pos < 0 or length < 0 or pos + length > size:
                raise MusicError("%s is damaged: %s is outside the file" % (path, name))
            f.seek(pos)
            lumps[name] = f.read(length)   # like Doom, the last one wins
    return lumps


# ---------------------------------------------------------------- instruments

class Operator:
    __slots__ = ("mult", "vib", "trem", "sustained", "ksr", "attack", "decay",
                 "sustain_db", "release", "wave", "ksl", "level_db")

    def __init__(self, b):
        self.trem = bool(b[0] & 0x80)
        self.vib = bool(b[0] & 0x40)
        self.sustained = bool(b[0] & 0x20)
        self.ksr = bool(b[0] & 0x10)
        self.mult = (0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15)[b[0] & 15]
        self.attack, self.decay = b[1] >> 4, b[1] & 15
        s = b[2] >> 4
        self.sustain_db = 93.0 if s == 15 else 3.0 * s
        self.release = b[2] & 15
        self.wave = b[3] & 3
        self.ksl = (b[4] >> 6) & 3
        self.level_db = 0.75 * (b[5] & 0x3F)


class VoiceDef:
    __slots__ = ("mod", "car", "feedback", "additive", "offset")

    def __init__(self, b):
        self.mod = Operator(b[0:6])
        self.feedback = (b[6] >> 1) & 7
        self.additive = bool(b[6] & 1)
        self.car = Operator(b[7:13])
        self.offset = struct.unpack("<h", b[14:16])[0]


class Instrument:
    __slots__ = ("fixed", "double", "fine", "note", "voices")

    def __init__(self, b):
        flags, self.fine, self.note = struct.unpack("<HBB", b[:4])
        self.fixed = bool(flags & 1)
        self.double = bool(flags & 4)
        self.voices = (VoiceDef(b[4:20]), VoiceDef(b[20:36]))


def read_genmidi(data):
    if data[:8] != b"#OPL_II#" or len(data) < 8 + 175 * 36:
        raise MusicError("GENMIDI (the instrument data) is missing or damaged")
    return [Instrument(data[8 + i * 36:8 + (i + 1) * 36]) for i in range(175)]


# ---------------------------------------------------------------- MUS

def read_mus(data):
    """Return (events, length in ticks). Events are (tick, kind, channel, a, b)."""
    if data[:4] == b"MThd":
        raise MusicError("is a MIDI file, which this script can't play yet")
    if data[:4] != b"MUS\x1a" or len(data) < 16:
        raise MusicError("is not Doom MUS music")
    length, start = struct.unpack_from("<HH", data, 4)
    pos, end = start, min(len(data), start + length)
    events, tick = [], 0
    volume = [100] * 16

    def byte():
        nonlocal pos
        if pos >= end:
            raise MusicError("ends too early")
        pos += 1
        return data[pos - 1]

    while True:
        head = byte()
        kind, ch = (head >> 4) & 7, head & 15
        if kind == 0:
            events.append((tick, "off", ch, byte() & 127, 0))
        elif kind == 1:
            note = byte()
            if note & 128:
                volume[ch] = byte() & 127
            events.append((tick, "on", ch, note & 127, volume[ch]))
        elif kind == 2:
            events.append((tick, "bend", ch, byte(), 0))
        elif kind == 3:
            events.append((tick, "ctl", ch, byte() & 127, 0))
        elif kind == 4:
            ctl = byte() & 127
            events.append((tick, "ctl", ch, ctl, byte() & 127))
        elif kind == 6:
            break
        elif kind == 7:
            byte()
        if head & 128:
            delay = 0
            while True:
                b = byte()
                delay = delay * 128 + (b & 127)
                if not b & 128:
                    break
            tick += delay
            if tick > MAX_SECONDS * TICKS:
                raise MusicError("is longer than %d minutes" % (MAX_SECONDS // 60))
    return events, tick


# ---------------------------------------------------------------- FM synthesiser

_SIN = [math.sin(2 * math.pi * (i + 0.5) / 1024) for i in range(1024)]
WAVES = (
    _SIN,
    [max(0.0, v) for v in _SIN],
    [abs(v) for v in _SIN],
    [abs(v) if (i & 255) == (i & 511) else 0.0 for i, v in enumerate(_SIN)],
)
_KSL_ROM = (0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64)
# how MIDI volumes map to AdLib levels (interpolated)
_VOL = ((0, 0), (16, 25), (32, 50), (48, 73), (64, 89), (80, 102), (96, 111), (112, 120), (127, 127))
BLOCK_SECONDS = BLOCK / RATE


def map_volume(v):
    for (x0, y0), (x1, y1) in zip(_VOL, _VOL[1:]):
        if v <= x1:
            return y0 + (y1 - y0) * (v - x0) / (x1 - x0)
    return 127


def opl_pitch(freq):
    """AdLib octave block and frequency number for a frequency."""
    block = 0
    fnum = freq * 1048576 / 49716
    while fnum >= 1024 and block < 7:
        fnum /= 2
        block += 1
    return block, min(1023, int(fnum))


class Envelope:
    """Attack, decay, sustain, release in decibels of attenuation."""
    __slots__ = ("op", "state", "att", "base", "da", "dd", "dr")

    def __init__(self, op, freq):
        block, fnum = opl_pitch(freq)
        scale = block * 2 + (fnum >> 9)
        if not op.ksr:
            scale >>= 2
        self.op, self.state, self.att = op, 0, 96.0
        k = {0: 0.0, 1: 0.5, 2: 0.25, 3: 1.0}[op.ksl]
        self.base = k * 0.1875 * max(0, (_KSL_ROM[fnum >> 6] << 2) - ((8 - block) << 5))

        def per_block(rate, slowest):
            # fraction of the full range covered in one block; every 4 steps doubles it
            if rate == 0:
                return 0.0
            r = min(63, rate * 4 + scale)
            return BLOCK_SECONDS / (slowest / 2 ** ((r - 4) / 4.0))

        self.da = 1.0 if op.attack * 4 + scale >= 60 and op.attack else per_block(op.attack, 2.826)
        self.dd = 96 * per_block(op.decay, 39.28)
        self.dr = 96 * per_block(op.release, 39.28)

    def step(self):
        if self.state == 0:
            if self.da >= 1.0:
                self.att = 0.0
            else:
                # roughly exponential, like the chip
                self.att -= self.att * min(1.0, 6 * self.da) + 96 * self.da * 0.05
            if self.att <= 0.1:
                self.att, self.state = 0.0, 1
        elif self.state == 1:
            self.att += self.dd
            if self.att >= self.op.sustain_db:
                self.att = max(self.att - self.dd, self.op.sustain_db) if self.dd else self.att
                self.state = 2
        elif self.state == 2:
            if not self.op.sustained:
                self.att += self.dr
        else:
            self.att += self.dr
        if self.att > 96:
            self.att = 96.0
        return self.att + self.base


class Voice:
    __slots__ = ("ch", "key", "vol", "vd", "note", "fine", "em", "ec", "pm", "pc", "o1", "o2", "held", "age")

    def __init__(self, ch, key, vol, vd, note, fine, bend, age):
        self.ch, self.key, self.vol, self.vd = ch, key, vol, vd
        self.note, self.fine, self.age = note, fine, age
        f = self.freq(bend)
        self.em, self.ec = Envelope(vd.mod, f), Envelope(vd.car, f)
        self.pm = self.pc = self.o1 = self.o2 = 0.0
        self.held = True

    def freq(self, bend):
        # AdLib note numbers sound an octave above MIDI ones; instruments allow for that
        return 440.0 * 2 ** ((self.note + 12 - 69 + self.fine + bend) / 12.0)

    def release(self):
        self.held = False
        self.em.state = self.ec.state = 3

    def render(self, out, start, count, chan_vol, bend, lfo_t):
        """Add count samples to out. Returns False once silent."""
        vd = self.vd
        dm, dc = self.em.step(), self.ec.step()
        full = map_volume(self.vol) * 2 * (map_volume(chan_vol) + 1) / 512.0
        vol_db = 0.75 * (63 - min(63.0, full))
        dc += vol_db
        dm += max(vd.mod.level_db, vol_db) if vd.additive else vd.mod.level_db
        trem = 0.5 + 0.5 * math.sin(2 * math.pi * 3.7 * lfo_t)
        if vd.mod.trem:
            dm += trem
        if vd.car.trem:
            dc += trem
        heard = min(dc, dm) if vd.additive else dc
        if heard > 78 and (self.ec.state >= 2):
            return False
        ma = 10 ** (-dm / 20) if dm < 96 else 0.0
        ca = 10 ** (-dc / 20) if dc < 96 else 0.0
        step = self.freq(bend) * 1024 / RATE
        vib = 2 ** (math.sin(2 * math.pi * 6.1 * lfo_t) * 0.07 / 12)
        im = step * vd.mod.mult * (vib if vd.mod.vib else 1)
        ic = step * vd.car.mult * (vib if vd.car.vib else 1)
        wm, wc = WAVES[vd.mod.wave], WAVES[vd.car.wave]
        pm, pc, o1, o2 = self.pm, self.pc, self.o1, self.o2
        fb = 1024.0 * 2 ** (vd.feedback - 7) if vd.feedback else 0.0
        if vd.additive:
            for i in range(start, start + count):
                v = wm[int(pm + (o1 + o2) * fb) & 1023] * ma
                o2 = o1
                o1 = v
                out[i] += v + wc[int(pc) & 1023] * ca
                pm += im
                pc += ic
        else:
            for i in range(start, start + count):
                v = wm[int(pm + (o1 + o2) * fb) & 1023] * ma
                o2 = o1
                o1 = v
                out[i] += wc[int(pc + v * 4096.0) & 1023] * ca
                pm += im
                pc += ic
        self.pm, self.pc, self.o1, self.o2 = pm % 1024, pc % 1024, o1, o2
        return True


def wrap_note(n):
    while n < 0:
        n += 12
    while n > 95:
        n -= 12
    return n


def synthesise(mus, genmidi):
    """Return the song as an array of mono floats, exactly as long as the score."""
    instruments = read_genmidi(genmidi)
    events, ticks = read_mus(mus)
    total = ticks * RATE // TICKS
    if total < RATE // 10:
        raise MusicError("is too short")
    out = array.array("d", bytes(8 * total))
    program, chan_vol, bend = [0] * 16, [100] * 16, [0.0] * 16
    voices, age, ev, pos = [], 0, 0, 0

    while pos < total:
        while ev < len(events) and events[ev][0] * RATE // TICKS <= pos:
            _, kind, ch, a, b = events[ev]
            ev += 1
            if kind == "on":
                if ch == PERCUSSION:
                    if not 35 <= a <= 81:
                        continue
                    inst, note = instruments[128 + a - 35], 60
                else:
                    inst, note = instruments[program[ch]], a
                for v in voices:
                    if v.held and v.ch == ch and v.key == a:
                        v.release()
                for n, vd in enumerate(inst.voices[:2 if inst.double else 1]):
                    if inst.fixed:
                        pitch = inst.note
                    else:
                        pitch = wrap_note(note + vd.offset)
                    fine = ((inst.fine // 2) - 64) / 32.0 if n else 0.0
                    if len(voices) >= MAX_VOICES:
                        # drop a released voice if there is one, otherwise the oldest
                        voices.remove(min(voices, key=lambda v: (v.held, v.age)))
                    age += 1
                    voices.append(Voice(ch, a, b, vd, pitch, fine, bend[ch], age))
            elif kind == "off":
                for v in voices:
                    if v.held and v.ch == ch and v.key == a:
                        v.release()
            elif kind == "bend":
                bend[ch] = ((a >> 1) - 64) / 32.0
            elif a == 0:
                program[ch] = b
            elif a == 3:
                chan_vol[ch] = b
            elif a == 10:
                voices = [v for v in voices if v.ch != ch]
            elif a == 11:
                for v in voices:
                    if v.held and v.ch == ch:
                        v.release()
            elif a == 14:
                chan_vol[ch], bend[ch] = 100, 0.0
        count = min(BLOCK, total - pos)
        t = pos / RATE
        voices = [v for v in voices if v.render(out, pos, count, chan_vol[v.ch], bend[v.ch], t)]
        pos += count
    return out


# ---------------------------------------------------------------- sound for a tiny speaker

def lowpass(freq, q=0.7071):
    w = 2 * math.pi * freq / RATE
    c, a = math.cos(w), math.sin(w) / (2 * q)
    return ((1 - c) / 2 / (1 + a), (1 - c) / (1 + a), (1 - c) / 2 / (1 + a), -2 * c / (1 + a), (1 - a) / (1 + a))


def highpass(freq, q=0.7071):
    w = 2 * math.pi * freq / RATE
    c, a = math.cos(w), math.sin(w) / (2 * q)
    return ((1 + c) / 2 / (1 + a), -(1 + c) / (1 + a), (1 + c) / 2 / (1 + a), -2 * c / (1 + a), (1 - a) / (1 + a))


def filtered(x, *stages):
    for b0, b1, b2, a1, a2 in stages:
        out = array.array("d", bytes(8 * len(x)))
        z1 = z2 = 0.0
        for i, v in enumerate(x):
            y = b0 * v + z1
            z1 = b1 * v - a1 * y + z2
            z2 = b2 * v - a2 * y
            out[i] = y
        x = out
    return x


BASS_CUT = 250.0    # the camera's speaker makes next to nothing below this
TOP_CUT = 9000.0


def for_small_speaker(x):
    """Drop what the speaker can't play, but keep the bass line as harmonics it can."""
    steep_cut = (highpass(BASS_CUT, 0.5412), highpass(BASS_CUT, 1.3066))
    main = filtered(x, *steep_cut, lowpass(TOP_CUT))
    low = filtered(x, lowpass(BASS_CUT), lowpass(BASS_CUT))
    # squash the bass into a buzz of the same size: lots of harmonics, whatever its level
    size, fall = 0.0, math.exp(-1 / (0.08 * RATE))
    for i, v in enumerate(low):
        size = max(abs(v), size * fall)
        low[i] = size * math.tanh(3.0 * v / size + 0.5) if size > 1e-5 else 0.0
    harmonics = filtered(low, *steep_cut, lowpass(1500.0))
    for i, v in enumerate(harmonics):
        main[i] += 1.3 * v
    return main


# how ears weigh frequencies: the ITU-R BS.1770 curve at 48 kHz
EAR = ((1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585),
       (1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621))
TARGET = 0.153      # about -14 LUFS once both channels are counted


def block_levels(x, size):
    return [math.sqrt(sum(v * v for v in x[i:i + size]) / len(x[i:i + size])) for i in range(0, len(x), size)]


def loudness(x):
    """RMS of the parts that are actually playing (quiet stretches don't count)."""
    levels = block_levels(x, RATE // 5)
    for gate in (0.0, 0.2):
        mean = math.sqrt(sum(v * v for v in levels) / len(levels))
        levels = [v for v in levels if v >= mean * gate] or levels
    return math.sqrt(sum(v * v for v in levels) / len(levels))


def even_out(x):
    """Bring quiet passages up and loud ones down, gently, without raising silence."""
    size = RATE // 100
    target = loudness(x)
    if not target:
        return x
    power, gain = target * target, 1.0
    out = array.array("d", bytes(8 * len(x)))
    for b, level in enumerate(block_levels(x, size)):
        if level > target * 0.02:        # hold during rests
            power += (level * level - power) * (0.10 if level * level > power else 0.02)
        want = min(2.8, max(0.5, (target / math.sqrt(power)) ** 0.7))
        start = b * size
        chunk = x[start:start + size]
        step = (want - gain) * 0.2 / len(chunk)
        for i, v in enumerate(chunk):
            gain += step
            out[start + i] = v * gain
    return out


# ---------------------------------------------------------------- WAV

def write_wav(path, mono, gain, sound="camera"):
    """Level the sound, then write the exact header the camera's player expects (44 bytes)."""
    if not any(mono):
        raise MusicError("came out silent")
    if sound == "camera":
        mono = even_out(for_small_speaker(mono))
    level = loudness(filtered(mono, *EAR))
    if not level:
        raise MusicError("came out silent")
    scale = TARGET * gain / level
    # rare peaks are rounded off instead of making the whole song quieter
    pcm = array.array("h", bytes(4 * len(mono)))
    edge = int(0.005 * RATE)
    n = len(mono)
    for i, v in enumerate(mono):
        x = v * scale
        if x > 0.7 or x < -0.7:
            over = abs(x) - 0.7
            x = math.copysign(0.7 + 0.25 * math.tanh(over / 0.25), x)
        if i < edge:
            x *= i / edge
        elif n - i <= edge:
            x *= (n - 1 - i) / edge
        pcm[2 * i] = pcm[2 * i + 1] = int(x * 32767)
    if sys.byteorder == "big":
        pcm.byteswap()
    data = pcm.tobytes()
    header = (b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt " +
              struct.pack("<IHHIIHH", 16, 1, 2, RATE, RATE * 4, 4, 16) +
              b"data" + struct.pack("<I", len(data)))
    folder = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(suffix=".tmp", dir=folder)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(header)
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)   # never leaves a half-written WAV behind
    except BaseException:
        if os.path.exists(tmp):
            os.remove(tmp)
        raise
    return n / RATE


def convert(job):
    """Runs in its own process. Returns (name, seconds or None, error or None)."""
    name, mus, genmidi, path, gain, sound = job
    try:
        return name, write_wav(path, synthesise(mus, genmidi), gain, sound), None
    except MusicError as e:
        return name, None, str(e)


# ---------------------------------------------------------------- command line

def lump_name(text):
    text = text.strip().upper()
    return text if text.startswith("D_") else "D_" + text


def same_file(a, b):
    if os.path.getsize(a) != os.path.getsize(b):
        return False
    with open(a, "rb") as fa, open(b, "rb") as fb:
        while True:
            x, y = fa.read(1 << 20), fb.read(1 << 20)
            if x != y:
                return False
            if not x:
                return True


def copy_to_card(card, pairs, force):
    """Copy (source, target) pairs. Checks everything first, so it either starts safely or not at all."""
    pairs = [(s, t) for s, t in pairs if not (os.path.exists(t) and same_file(s, t))]
    taken = [t for _, t in pairs if os.path.exists(t)]
    if taken and not force:
        raise MusicError("the card already has different music (%s); add --force to replace it"
                         % ", ".join(os.path.basename(t) for t in taken[:3]))
    need = sum(os.path.getsize(s) for s, _ in pairs)
    if shutil.disk_usage(card).free < need:
        raise MusicError("not enough space on the card (needs %d MB)" % (need // 1000000 + 1))
    for s, t in pairs:
        os.makedirs(os.path.dirname(t), exist_ok=True)
        shutil.copyfile(s, t)
        if not same_file(s, t):
            raise MusicError("%s didn't copy correctly" % t)
        print("Installed %s" % t, flush=True)
    if not pairs:
        print("The card already has this music.")


def check_card(card):
    if not os.path.isdir(os.path.join(card, "DCIM")):
        raise MusicError("%s doesn't look like the camera's card (no DCIM folder)" % card)
    if not os.path.isdir(os.path.join(card, "DOOM")):
        raise MusicError("%s has no DOOM folder; set Doom up on the card first" % card)


def self_test():
    """Check the synthesiser with made-up data (no WAD needed)."""
    op_silent = bytes((0x21, 0xF0, 0x0F, 0, 0, 0x3F))   # modulator off: the carrier is a plain sine
    op_sine = bytes((0x21, 0xF0, 0x0F, 0, 0, 0))
    voice = op_silent + b"\0" + op_sine + b"\0" + struct.pack("<h", -12)
    genmidi = b"#OPL_II#" + (struct.pack("<HBB", 0, 128, 0) + voice * 2) * 175
    score = bytes((0x40, 0, 0, 0x90, 69 | 128, 127, 0x81, 0x0C, 0x80, 69, 70, 0x60))
    mus = b"MUS\x1a" + struct.pack("<HHHHHH", len(score), 16, 1, 0, 0, 0) + score
    out = synthesise(mus, genmidi)
    body = out[2000:RATE - 2000]
    rises = sum(1 for a, b in zip(body, body[1:]) if a < 0 <= b)
    freq = rises * RATE / len(body)
    assert abs(len(out) / RATE - 1.5) < 0.01, "length %f" % (len(out) / RATE)
    assert abs(freq - 440) < 2, "pitch %f" % freq
    assert max(abs(v) for v in out[-RATE // 10:]) < 0.01, "note didn't stop"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "t.wav")
        write_wav(path, out, 1.0)
        # a deep note must lose its bottom but keep harmonics; a middle one must survive
        for freq, keep in ((60, False), (1000, True)):
            tone = array.array("d", (math.sin(2 * math.pi * freq * i / RATE) for i in range(RATE)))
            done = for_small_speaker(tone)[RATE // 2:]

            def part(f):
                re = sum(v * math.cos(2 * math.pi * f * i / RATE) for i, v in enumerate(done))
                im = sum(v * math.sin(2 * math.pi * f * i / RATE) for i, v in enumerate(done))
                return 2 * math.hypot(re, im) / len(done)
            assert (part(freq) > 0.8) if keep else (part(freq) < 0.02), "%d Hz: %f" % (freq, part(freq))
            assert keep or sum(part(60 * k) for k in range(5, 12)) > 0.15, "bass harmonics missing"
        # a quiet half must come up towards a loud half
        step = array.array("d", ((0.1 if i < 4 * RATE else 0.5) * math.sin(i / 8) for i in range(8 * RATE)))
        ev = even_out(step)
        assert loudness(ev[5 * RATE:7 * RATE]) / loudness(ev[2 * RATE:3 * RATE]) < 3, "not evened out"
        with open(path, "rb") as f:
            head = f.read(44)
        assert os.path.getsize(path) == 44 + len(out) * 4
        assert head[:4] == b"RIFF" and head[36:40] == b"data"
        for bad in (b"", b"MThd", b"MUS\x1a", mus[:-1], mus[:20]):
            assert convert(("x", bad, genmidi, path, 1.0, "camera"))[2], "bad music was accepted"
        for bad in (b"", b"IWAD", b"PWAD" + struct.pack("<ii", 9, 12), b"IWAD" + struct.pack("<ii", -1, 12)):
            with open(path, "wb") as f:
                f.write(bad)
            try:
                read_wad(path)
            except MusicError:
                continue
            raise AssertionError("bad WAD was accepted")
    print("Self-test passed.")


def main():
    p = argparse.ArgumentParser(description="Convert your Doom WAD's music to WAV for Doom on the Canon 200D.",
                                epilog="The WAVs are copyrighted music for your own use. Don't share them.")
    p.add_argument("wad", nargs="?", help="your own DOOM.WAD or DOOM2.WAD")
    p.add_argument("--list", action="store_true", help="show the tracks and stop")
    p.add_argument("--tracks", help="only these, separated by commas, such as E1M1,E1M2")
    p.add_argument("--out", default="doom_music_wav", help="output folder (default: %(default)s)")
    p.add_argument("--gain", type=float, default=1.0, help="loudness, 0.1 to 3 (default: %(default)s)")
    p.add_argument("--sound", choices=("camera", "flat"), default="camera",
                   help="camera: suited to its tiny speaker (default); flat: untouched tone")
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="how many to convert at once")
    p.add_argument("--force", action="store_true", help="replace files that already exist")
    p.add_argument("--install", action="store_true", help="also put the tracks on the camera's card")
    p.add_argument("--card", help="where the card is mounted, such as /Volumes/EOS_DIGITAL")
    p.add_argument("--self-test", action="store_true", help="check the script itself; needs no WAD")
    a = p.parse_args()
    if a.self_test:
        return self_test()
    if not a.wad:
        p.error("give your WAD file")
    if a.install and not a.card:
        p.error("--install needs --card")
    if a.install:
        check_card(a.card)
    if not 0.1 <= a.gain <= 3:
        p.error("--gain must be between 0.1 and 3")
    lumps = read_wad(a.wad)
    genmidi = lumps.pop("GENMIDI", None)
    if not lumps:
        raise MusicError("no music found in %s" % a.wad)
    if a.list:
        for name in lumps:
            try:
                print("%-9s %d:%02d" % ((name,) + divmod(read_mus(lumps[name])[1] // TICKS, 60)))
            except MusicError as e:
                print("%-9s %s" % (name, e))
        return None
    if genmidi is None:
        raise MusicError("%s has no GENMIDI instruments; use the main game WAD" % a.wad)
    if a.tracks:
        wanted = [lump_name(t) for t in a.tracks.split(",") if t.strip()]
    else:
        wanted = list(lumps)
    wanted = list(dict.fromkeys(wanted))
    missing = [n for n in wanted if n not in lumps]
    if missing:
        raise MusicError("not in this WAD: %s (try --list)" % ", ".join(missing))
    os.makedirs(a.out, exist_ok=True)

    paths = {n: os.path.join(a.out, n + ".WAV") for n in wanted}
    todo = [n for n in wanted if a.force or not os.path.exists(paths[n])]
    for n in wanted:
        if n not in todo:
            print("%-9s already there" % n)
    # several levels share a song, so convert each one once
    first, copies = {}, []
    for n in todo:
        key = hashlib.sha256(lumps[n]).digest()
        if key in first:
            copies.append((n, first[key]))
        else:
            first[key] = n
    jobs = [(n, lumps[n], genmidi, paths[n], a.gain, a.sound) for n in first.values()]
    failed = set()
    if jobs:
        print("Converting %d tracks, please wait..." % len(jobs))
        with concurrent.futures.ProcessPoolExecutor(max(1, min(a.jobs, len(jobs)))) as pool:
            for done in concurrent.futures.as_completed([pool.submit(convert, j) for j in jobs]):
                name, seconds, error = done.result()
                if error:
                    failed.add(name)
                    print("%-9s FAILED: %s" % (name, error))
                else:
                    print("%-9s %d:%02d" % ((name,) + divmod(int(seconds), 60)), flush=True)
    for n, source in copies:
        if source in failed:
            failed.add(n)
        else:
            shutil.copyfile(paths[source], paths[n])
            print("%-9s same as %s" % (n, source))
    print("WAVs are in %s" % os.path.abspath(a.out))
    if a.install:
        folder = os.path.join(a.card, "DOOM", "MUSIC")
        copy_to_card(a.card, [(paths[n], os.path.join(folder, n + ".WAV")) for n in wanted if n not in failed], a.force)
    if failed:
        raise MusicError("%d tracks failed" % len(failed))
    return None


if __name__ == "__main__":
    try:
        main()
    except (MusicError, OSError) as e:
        sys.exit("doom_music: %s" % e)
    except KeyboardInterrupt:
        sys.exit("doom_music: stopped")

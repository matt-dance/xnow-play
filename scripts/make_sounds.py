#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generates the 8 UI/UX sound cues (Monolith Tactile) as 48 kHz 16-bit stereo WAVs in xbox/Assets/Sounds/."""
import math
import os
import random
import struct
import wave

SR = 48000
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "xbox", "Assets", "Sounds")


def clamp(v, lo=-1.0, hi=1.0):
    return lo if v < lo else (hi if v > hi else v)


def biquad_sweep(samples, f0, f1, q=0.75, mode="lp", curve=1.0):
    n = len(samples)
    out = [0.0] * n
    x1 = x2 = y1 = y2 = 0.0
    inv_n = 1.0 / max(1, n - 1)
    for i, x in enumerate(samples):
        u = (i * inv_n) ** curve
        fc = clamp(f0 * ((f1 / f0) ** u), 28.0, SR * 0.42)
        w0 = 2.0 * math.pi * fc / SR
        cw, sw = math.cos(w0), math.sin(w0)
        alpha = sw / (2.0 * q)
        if mode == "bp":
            b0, b1, b2 = alpha, 0.0, -alpha
        elif mode == "lp":
            b0, b1, b2 = (1.0 - cw) * 0.5, 1.0 - cw, (1.0 - cw) * 0.5
        else:
            b0, b1, b2 = (1.0 + cw) * 0.5, -(1.0 + cw), (1.0 + cw) * 0.5
        inv_a0 = 1.0 / (1.0 + alpha)
        y = (b0 * x + b1 * x1 + b2 * x2 + 2.0 * cw * y1 - (1.0 - alpha) * y2) * inv_a0
        x2, x1 = x1, x
        y2, y1 = y1, y
        out[i] = y
    return out


def biquad_arch(samples, f_start, f_peak, f_end, peak_pos=0.28, q=0.78):
    n = len(samples)
    out = [0.0] * n
    x1 = x2 = y1 = y2 = 0.0
    pk = max(1, int(n * peak_pos))
    for i, x in enumerate(samples):
        if i < pk:
            fc = f_start * ((f_peak / f_start) ** (i / pk))
        else:
            fc = f_peak * ((f_end / f_peak) ** ((i - pk) / max(1, n - 1 - pk)))
        fc = clamp(fc, 28.0, SR * 0.42)
        w0 = 2.0 * math.pi * fc / SR
        cw, sw = math.cos(w0), math.sin(w0)
        alpha = sw / (2.0 * q)
        b0 = (1.0 - cw) * 0.5
        b1 = 1.0 - cw
        b2 = b0
        inv_a0 = 1.0 / (1.0 + alpha)
        y = (b0 * x + b1 * x1 + b2 * x2 + 2.0 * cw * y1 - (1.0 - alpha) * y2) * inv_a0
        x2, x1 = x1, x
        y2, y1 = y1, y
        out[i] = y
    return out


def allpass(samples, delay_samples, gain=0.50):
    out = [0.0] * len(samples)
    buf = [0.0] * delay_samples
    idx = 0
    for i, x in enumerate(samples):
        d = buf[idx]
        v = x - gain * d
        buf[idx] = v
        out[i] = d + gain * v
        idx = (idx + 1) % delay_samples
    return out


def spatial_hall(left, right, wet=0.26, tail_s=0.45, damp_hz=2800.0):
    tail = int(tail_s * SR)
    in_l = left + [0.0] * tail
    in_r = right + [0.0] * tail
    n = len(in_l)
    dl = allpass(allpass(allpass(allpass(in_l, 179, 0.50), 419, 0.48), 863, 0.46), 1621, 0.44)
    dr = allpass(allpass(allpass(allpass(in_r, 223, 0.50), 491, 0.48), 977, 0.46), 1789, 0.44)
    cl = [0.0] * n
    cr = [0.0] * n
    d1, d2, d3 = int(0.023 * SR), int(0.059 * SR), int(0.113 * SR)
    for i in range(n):
        sl = dl[i] * 0.55
        sr = dr[i] * 0.55
        if i >= d1:
            sl += dr[i - d1] * 0.35
            sr += dl[i - d1] * 0.35
        if i >= d2:
            sl += dl[i - d2] * 0.22
            sr += dr[i - d2] * 0.22
        if i >= d3:
            sl += dr[i - d3] * 0.14
            sr += dl[i - d3] * 0.14
        cl[i] = sl
        cr[i] = sr
    wl = biquad_sweep(cl, damp_hz, damp_hz * 0.5, q=0.707, mode="lp")
    wr = biquad_sweep(cr, damp_hz, damp_hz * 0.5, q=0.707, mode="lp")
    return [in_l[i] + wl[i] * wet for i in range(n)], [in_r[i] + wr[i] * wet for i in range(n)]


def pan_pair(mono, pan=0.0, delay_s=0.0):
    d0 = int(delay_s * SR)
    lg = math.cos((pan + 1.0) * math.pi * 0.25)
    rg = math.sin((pan + 1.0) * math.pi * 0.25)
    return [0.0] * d0 + [x * lg for x in mono], [0.0] * d0 + [x * rg for x in mono]


def pink_noise(n, seed):
    rng = random.Random(seed)
    out = [0.0] * n
    b0 = b1 = b2 = b3 = 0.0
    for i in range(n):
        w = rng.uniform(-1.0, 1.0)
        b0 = 0.99886 * b0 + w * 0.0555179
        b1 = 0.99332 * b1 + w * 0.0750759
        b2 = 0.96900 * b2 + w * 0.1538520
        b3 = 0.86650 * b3 + w * 0.3104856
        out[i] = (b0 + b1 + b2 + b3 + w * 0.18) * 0.25
    return out


def felt_tap(dur_s=0.024, f0=310.0, f1=125.0, decay_ms=5.0, lp_hz=1950.0, click_amp=0.26, body_amp=0.36, pan=0.0, delay_s=0.0, seed=1):
    n = int(dur_s * SR)
    att = max(1, int(0.0008 * SR))
    tau = decay_ms * 0.001
    body = [0.0] * n
    phase = 0.0
    for i in range(n):
        t = i / SR
        freq = f1 + (f0 - f1) * math.exp(-t / max(0.0018, tau * 0.40))
        phase += 2.0 * math.pi * freq / SR
        env = (0.5 - 0.5 * math.cos(math.pi * i / att)) if i < att else math.exp(-(i - att) / (tau * SR))
        body[i] = math.sin(phase) * env * body_amp
    noise = pink_noise(n, seed)
    tex = [noise[i] * math.exp(-i / (0.0018 * SR)) * click_amp for i in range(n)]
    tex = biquad_sweep(tex, lp_hz * 1.4, lp_hz * 0.7, q=0.8, mode="bp")
    mono = biquad_sweep([body[i] + tex[i] for i in range(n)], lp_hz, lp_hz * 0.75, q=0.707, mode="lp")
    return pan_pair(mono, pan, delay_s)


def glass_bloom(dur_s, notes_hz, amp=0.22, attack_ms=30.0, decay_ms=200.0, lp_start=600.0, lp_peak=2400.0, lp_end=650.0, detune=0.004, delay_s=0.0, pan0=0.0, pan1=0.0):
    d0 = int(delay_s * SR)
    n = int(dur_s * SR)
    att = max(1, int(attack_ms * 0.001 * SR))
    tau = decay_ms * 0.001
    fade = max(1, int(0.035 * SR))
    raw_l = [0.0] * n
    raw_r = [0.0] * n
    for idx, (hz, w) in enumerate(notes_hz):
        spread = detune * (1.0 + 0.35 * (idx % 3))
        ph_l = (idx * 1.37) % (2.0 * math.pi)
        ph_r = (idx * 2.11) % (2.0 * math.pi)
        w_l = 2.0 * math.pi * hz * (1.0 - spread) / SR
        w_r = 2.0 * math.pi * hz * (1.0 + spread) / SR
        for i in range(n):
            if i < att:
                env = (0.5 - 0.5 * math.cos(math.pi * i / att)) ** 1.15
            else:
                env = math.exp(-(i - att) / (tau * SR))
            if i > n - fade:
                env *= 0.5 * (1.0 + math.cos(math.pi * (i - (n - fade)) / fade))
            al = ph_l + w_l * i
            ar = ph_r + w_r * i
            sl = math.sin(al) + 0.14 * math.sin(2.0 * al) + 0.03 * math.sin(3.0 * al)
            sr = math.sin(ar) + 0.14 * math.sin(2.0 * ar) + 0.03 * math.sin(3.0 * ar)
            if pan0 != 0.0 or pan1 != 0.0:
                u = i / max(1, n - 1)
                pan = pan0 + (pan1 - pan0) * u
                lg = math.cos((pan + 1.0) * math.pi * 0.25)
                rg = math.sin((pan + 1.0) * math.pi * 0.25)
            else:
                lg = rg = 0.70710678
            raw_l[i] += sl * w * env * amp * lg * 1.414
            raw_r[i] += sr * w * env * amp * rg * 1.414
    out_l = biquad_arch(raw_l, lp_start, lp_peak, lp_end, peak_pos=0.28, q=0.78)
    out_r = biquad_arch(raw_r, lp_start, lp_peak, lp_end, peak_pos=0.28, q=0.78)
    return [0.0] * d0 + out_l, [0.0] * d0 + out_r


def sub_cushion(dur_s, f0=96.0, f1=55.0, amp=0.40, attack_ms=14.0, decay_ms=180.0, delay_s=0.0):
    n = int(dur_s * SR)
    att = max(1, int(attack_ms * 0.001 * SR))
    tau = decay_ms * 0.001
    mono = [0.0] * n
    phase = 0.0
    fade = max(1, int(0.025 * SR))
    for i in range(n):
        t = i / SR
        freq = f1 + (f0 - f1) * math.exp(-t / max(0.015, tau * 0.45))
        phase += 2.0 * math.pi * freq / SR
        env = (0.5 - 0.5 * math.cos(math.pi * i / att)) if i < att else math.exp(-(i - att) / (tau * SR))
        if i > n - fade:
            env *= 0.5 * (1.0 + math.cos(math.pi * (i - (n - fade)) / fade))
        mono[i] = math.sin(phase) * env * amp
    return pan_pair(mono, 0.0, delay_s)


def mix(*layers):
    n = max(len(l) for l, _ in layers)
    ol = [0.0] * n
    or_ = [0.0] * n
    for l, r in layers:
        for i in range(len(l)):
            ol[i] += l[i]
            or_[i] += r[i]
    return ol, or_


def polish(left, right, target_peak=0.42, pad_ms=24):
    l = [math.tanh(x * 1.05) / 1.05 for x in left]
    r = [math.tanh(x * 1.05) / 1.05 for x in right]
    peak = max(max((abs(x) for x in l), default=0.0), max((abs(x) for x in r), default=0.0))
    if peak > 1e-6:
        s = target_peak / peak
        l = [x * s for x in l]
        r = [x * s for x in r]
    thresh = 0.00035
    end = len(l)
    while end > 1 and abs(l[end - 1]) < thresh and abs(r[end - 1]) < thresh:
        end -= 1
    end = min(len(l), end + int(pad_ms * 0.001 * SR))
    l, r = l[:end], r[:end]
    fade = min(end, int(0.016 * SR))
    for i in range(fade):
        g = 0.5 * (1.0 + math.cos(math.pi * i / fade))
        l[end - fade + i] *= g
        r[end - fade + i] *= g
    return l, r


def write_wav(path, left, right):
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(SR)
        frames = bytearray()
        for l, r in zip(left, right):
            frames += struct.pack("<hh", int(clamp(l) * 32767.0), int(clamp(r) * 32767.0))
        wf.writeframes(frames)


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    cues = {}

    l, r = felt_tap(0.022, f0=310, f1=125, decay_ms=4.8, lp_hz=1950, click_amp=0.28, body_amp=0.34, seed=501)
    cues["focus_move.wav"] = polish(*spatial_hall(l, r, wet=0.06, tail_s=0.05, damp_hz=2200), target_peak=0.24)

    l, r = mix(
        felt_tap(0.028, f0=260, f1=115, decay_ms=7.0, lp_hz=1650, click_amp=0.18, body_amp=0.32, pan=-0.20, seed=503),
        glass_bloom(0.22, [(392.0, 0.55), (587.33, 0.45), (880.0, 0.16)],
                    amp=0.16, attack_ms=14, decay_ms=68, lp_start=650, lp_peak=2200, lp_end=600,
                    detune=0.0035, delay_s=0.008, pan0=-0.38, pan1=0.38),
    )
    cues["tab_switch.wav"] = polish(*spatial_hall(l, r, wet=0.22, tail_s=0.22, damp_hz=2800), target_peak=0.32)

    l, r = mix(
        felt_tap(0.036, f0=235, f1=90, decay_ms=10.5, lp_hz=1600, click_amp=0.24, body_amp=0.44, seed=504),
        glass_bloom(0.26, [(523.25, 0.80), (783.99, 0.48), (1174.66, 0.18)],
                    amp=0.17, attack_ms=8, decay_ms=76, lp_start=950, lp_peak=2500, lp_end=700, detune=0.0035),
    )
    cues["select.wav"] = polish(*spatial_hall(l, r, wet=0.20, tail_s=0.24, damp_hz=3000), target_peak=0.38)

    l, r = mix(
        felt_tap(0.034, f0=180, f1=78, decay_ms=10.0, lp_hz=920, click_amp=0.10, body_amp=0.42, seed=505),
        glass_bloom(0.18, [(329.63, 0.52), (440.0, 0.22)],
                    amp=0.11, attack_ms=8, decay_ms=52, lp_start=1100, lp_peak=1150, lp_end=420,
                    detune=0.003, pan0=0.18, pan1=-0.18),
    )
    cues["back.wav"] = polish(*spatial_hall(l, r, wet=0.16, tail_s=0.16, damp_hz=2000), target_peak=0.32)

    l, r = mix(
        felt_tap(0.020, f0=360, f1=160, decay_ms=4.5, lp_hz=2400, click_amp=0.28, body_amp=0.30, seed=507),
        felt_tap(0.022, f0=420, f1=195, decay_ms=5.2, lp_hz=2800, click_amp=0.22, body_amp=0.20, delay_s=0.009, seed=508),
    )
    cues["toggle.wav"] = polish(*spatial_hall(l, r, wet=0.10, tail_s=0.09, damp_hz=2800), target_peak=0.28)

    l, r = mix(
        sub_cushion(0.36, f0=104, f1=65, amp=0.34, attack_ms=18, decay_ms=130),
        felt_tap(0.026, f0=220, f1=100, decay_ms=7.5, lp_hz=1200, click_amp=0.10, body_amp=0.22, seed=509),
        glass_bloom(0.58, [(261.63, 0.72), (392.0, 0.64), (587.33, 0.46), (783.99, 0.28), (1174.66, 0.12)],
                    amp=0.21, attack_ms=36, decay_ms=195, lp_start=520, lp_peak=2450, lp_end=640, detune=0.0042, delay_s=0.008),
    )
    cues["quick_menu.wav"] = polish(*spatial_hall(l, r, wet=0.36, tail_s=0.42, damp_hz=2900), target_peak=0.38)

    l, r = mix(
        sub_cushion(0.66, f0=94, f1=54, amp=0.46, attack_ms=16, decay_ms=250),
        felt_tap(0.032, f0=210, f1=88, decay_ms=10.0, lp_hz=1300, click_amp=0.12, body_amp=0.26, seed=510),
        glass_bloom(0.95, [(196.0, 0.72), (293.66, 0.72), (392.0, 0.66), (587.33, 0.52), (783.99, 0.38), (1174.66, 0.22)],
                    amp=0.22, attack_ms=48, decay_ms=330, lp_start=440, lp_peak=3100, lp_end=680, detune=0.005, delay_s=0.012),
    )
    cues["launch_game.wav"] = polish(*spatial_hall(l, r, wet=0.40, tail_s=0.55, damp_hz=3300), target_peak=0.44)

    l, r = mix(
        felt_tap(0.042, f0=145, f1=68, decay_ms=13.0, lp_hz=420, click_amp=0.05, body_amp=0.44, seed=511),
        felt_tap(0.048, f0=125, f1=60, decay_ms=16.0, lp_hz=360, click_amp=0.04, body_amp=0.34, delay_s=0.056, seed=512),
    )
    cues["error_soft.wav"] = polish(*spatial_hall(l, r, wet=0.07, tail_s=0.07, damp_hz=800), target_peak=0.34)

    total = 0
    for name, (l, r) in sorted(cues.items()):
        p = os.path.join(OUT_DIR, name)
        write_wav(p, l, r)
        sz = os.path.getsize(p)
        total += sz
        print(f"  {name:18s} {len(l)/SR:.2f}s  {sz//1024:3d} KB")
    print(f"Total: {total//1024} KB in {OUT_DIR}")


if __name__ == "__main__":
    main()

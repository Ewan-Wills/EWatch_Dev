#!/usr/bin/env python3
"""Synthetic wrist accelerometer traces for the pedometer host test.

Stdlib only, fixed seeds: the same files every run. Each trace is a CSV
`t_ms,ax,ay,az` in MMA8451 raw counts (4096 = 1 g, each axis clipped to the
+-2 g range and rounded to an integer, as the sensor reports). The manifest
(manifest.csv) gives each trace's kind and true step count.

Physics (world frame, z up, x forward): the accelerometer measures specific
force f = a + (0, 0, 1 g).
  * trunk: vertical bounce at the step frequency (alternate steps weaker:
    the watch arm's side vs the other) plus a heel-strike ring (damped
    12-18 Hz) at each foot contact;
  * arm: a pendulum (shoulder to wrist r = 0.62 m) swinging at HALF the step
    frequency (one swing per stride), giving tangential r*th'' and centripetal
    r*th'^2 terms; the sensor is rotated with the forearm (gravity moves
    between axes), plus a fixed random mounting tilt;
  * cadence jitter per step, slow tempo drift, sensor noise ~4 mg/axis,
    optional reader jitter (the awake I/O task reads at ~47 Hz).
Negative controls model the things a wrist does that are not steps.
"""
import math
import os
import random
import sys

G = 4096.0          # counts per g
FS = 50.0           # MMA8451 output data rate
OUT = sys.argv[1] if len(sys.argv) > 1 else "out"


def rot_y(v, a):
    c, s = math.cos(a), math.sin(a)
    x, y, z = v
    return (c * x + s * z, y, -s * x + c * z)


def rot_x(v, a):
    c, s = math.cos(a), math.sin(a)
    x, y, z = v
    return (x, c * y - s * z, s * y + c * z)


def rot_z(v, a):
    c, s = math.cos(a), math.sin(a)
    x, y, z = v
    return (c * x - s * y, s * x + c * y, z)


def to_counts(v, rng, noise_g=0.004):
    out = []
    for c in v:
        c = c + rng.gauss(0, noise_g)
        n = int(round(c * G))
        out.append(max(-8192, min(8191, n)))
    return out


def sample_times(dur_s, rng, reader_jitter):
    """Sample times in ms. reader_jitter: sample-and-hold of the 50 Hz grid
    read every 20..23 ms (the awake taskIO path)."""
    if not reader_jitter:
        return [i * 20 for i in range(int(dur_s * FS))], None
    t, ts, grid = 0, [], []
    while t < dur_s * 1000:
        ts.append(t)
        grid.append((t // 20) * 20)       # latest completed sensor sample
        t += 20 + rng.randint(0, 3)
    return ts, grid


class Writer:
    def __init__(self, name, kind, steps, note):
        self.name, self.kind, self.steps, self.note = name, kind, steps, note
        self.rows = []

    def add(self, t, c):
        self.rows.append((t, c[0], c[1], c[2]))


def still_vec(mount):
    return rot_z(rot_x(rot_y((0, 0, 1.0), mount[0]), mount[1]), mount[2])


# ---------------------------------------------------------------- walking
def walk_segment(rng, n_steps, f_step, theta0, trunk_g, asym, impact_g, mount,
                 jitter=0.04, still_before=2.0, still_after=2.0, reader_jitter=False,
                 t0_ms=0, writer=None, arm_r=0.62):
    """Append a walking bout to writer; returns the end time in ms and the
    number of steps placed."""
    # step contact times with jitter + slow drift
    contacts, t = [], still_before
    period = 1.0 / f_step
    for k in range(n_steps):
        drift = 1.0 + 0.05 * math.sin(2 * math.pi * k / 37.0)
        contacts.append(t)
        t += period * drift * (1.0 + rng.gauss(0, jitter))
    walk_end = t
    dur = walk_end + still_after

    # phase of the arm swing: one full swing per two steps, continuous
    def stride_phase(tt):
        # piecewise-linear phase that advances pi per step interval
        if tt <= contacts[0]:
            return 0.0, 0.0
        for i in range(len(contacts) - 1):
            a, b = contacts[i], contacts[i + 1]
            if tt < b:
                return math.pi * (i + (tt - a) / (b - a)), math.pi / (b - a)
        last = contacts[-1]
        dt = contacts[-1] - contacts[-2] if len(contacts) > 1 else period
        k = (tt - last) / dt
        if k > 1.0:
            return math.pi * len(contacts), 0.0
        return math.pi * (len(contacts) - 1 + k), math.pi / dt

    # envelope: ramp the swing up over the first 2 steps and down after the last
    def env(tt):
        if tt < contacts[0] or tt > walk_end:
            return 0.0
        e1 = min(1.0, (tt - contacts[0]) / (2 * period))
        e2 = min(1.0, (walk_end - tt) / (1.0 * period))
        return max(0.0, min(e1, e2))

    r = arm_r
    ts, grid = sample_times(dur, rng, reader_jitter)
    for i, tm in enumerate(ts):
        tt = (grid[i] if grid else tm) / 1000.0
        e = env(tt)
        ph, w = stride_phase(tt)
        th = theta0 * e * math.sin(ph)
        thd = theta0 * e * w * math.cos(ph)
        thdd = -theta0 * e * w * w * math.sin(ph)
        # arm pendulum acceleration in world frame (x forward, z up), m/s^2 -> g
        ax_w = r * (thdd * math.cos(th) - thd * thd * math.sin(th)) / 9.81
        az_w = r * (thdd * math.sin(th) + thd * thd * math.cos(th)) / 9.81
        # trunk vertical bounce + heel strike rings
        trunk = 0.0
        for k, c in enumerate(contacts):
            d = tt - c
            if -0.3 < d < 0.6:
                amp = trunk_g * (asym if k % 2 else 1.0)
                # bounce: raised-cosine pulse centred ~80 ms after contact
                if -0.15 < d - 0.08 < 0.25:
                    x = (d - 0.08) / 0.25
                    trunk += amp * 0.5 * (1 + math.cos(math.pi * max(-1, min(1, x))))
                if 0 <= d < 0.12:
                    fr = 15.0
                    trunk += impact_g * (asym if k % 2 else 1.0) * math.exp(-d / 0.025) * math.sin(2 * math.pi * fr * d)
        trunk -= trunk_g * 0.35 * e   # bounce has zero mean over a step (roughly)
        fw = (ax_w, 0.0, az_w + trunk + 1.0)
        # into the forearm frame: rotate by the swing angle, then the mount
        fd = rot_y(fw, -th)
        fd = rot_z(rot_x(rot_y(fd, mount[0]), mount[1]), mount[2])
        writer.add(t0_ms + tm, to_counts(fd, rng))
    return t0_ms + int(dur * 1000), n_steps


def mount_rand(rng, hanging=True):
    # Arm hanging: gravity along the forearm (device x). Random small tilts.
    base = (math.pi / 2 if hanging else 0.0)
    return (base + rng.gauss(0, 0.15), rng.gauss(0, 0.25), rng.uniform(-math.pi, math.pi))


def trace_walk(name, seed, n, f, theta0, trunk_g, asym, impact_g, reader_jitter=False, note="", arm_r=0.62):
    rng = random.Random(seed)
    w = Writer(name, "walk", n, note)
    walk_segment(rng, n, f, theta0, trunk_g, asym, impact_g, mount_rand(rng),
                 reader_jitter=reader_jitter, writer=w, arm_r=arm_r)
    return w


def trace_bouts(name, seed, bouts, n_each, f, gap_s, note=""):
    rng = random.Random(seed)
    w = Writer(name, "walk", bouts * n_each, note)
    t0 = 0
    m = mount_rand(rng)
    for b in range(bouts):
        t0, _ = walk_segment(rng, n_each, f * rng.uniform(0.95, 1.05), 0.35, 0.25, 0.8, 0.3, m,
                             still_before=1.0, still_after=gap_s, t0_ms=t0, writer=w)
    return w


# ---------------------------------------------------------------- negatives
def trace_still(name, seed, dur_s=120):
    rng = random.Random(seed)
    w = Writer(name, "neg", 0, "watch on a desk, random orientation, sensor noise + slow drift")
    m = (rng.uniform(0, math.pi), rng.uniform(0, math.pi), rng.uniform(0, math.pi))
    for i in range(int(dur_s * FS)):
        t = i / FS
        v = still_vec(m)
        drift = 0.003 * math.sin(2 * math.pi * t / 40.0)
        w.add(i * 20, to_counts((v[0] + drift, v[1], v[2]), rng, noise_g=0.006))
    return w


def trace_typing(name, seed, dur_s=90):
    rng = random.Random(seed)
    w = Writer(name, "neg", 0, "typing: forearm level, keystroke jolts (Poisson ~6/s), hand repositioning")
    m = (rng.gauss(0, 0.2), rng.gauss(0, 0.2), rng.uniform(-math.pi, math.pi))
    keys, t = [], 0.3
    while t < dur_s:
        keys.append((t, rng.uniform(0.02, 0.14), rng.choice([0, 1, 2])))
        t += rng.expovariate(6.0)
    moves = [(rng.uniform(1, dur_s - 1), rng.uniform(0.1, 0.3)) for _ in range(int(dur_s / 8))]
    for i in range(int(dur_s * FS)):
        tt = i / FS
        a = [0.0, 0.0, 0.0]
        for (kt, amp, ax) in keys:
            d = tt - kt
            if 0 <= d < 0.08:
                a[ax] += amp * math.exp(-d / 0.02) * math.sin(2 * math.pi * 20 * d)
        for (mt, amp) in moves:
            d = tt - mt
            if 0 <= d < 0.4:
                a[0] += amp * math.sin(2 * math.pi * d / 0.4)
        v = still_vec(m)
        w.add(i * 20, to_counts((v[0] + a[0], v[1] + a[1], v[2] + a[2]), rng))
    return w


def wave_seg(rng, w, t0_ms, dur_s, f_hand, amp_rad, m, still_s=2.0):
    """Hand waving: forearm vertical (hand up), rotating about the elbow
    (r = 0.3 m) side to side at f_hand."""
    r = 0.30
    wv = 2 * math.pi * f_hand
    n = int((dur_s + 2 * still_s) * FS)
    for i in range(n):
        tt = i / FS - still_s
        e = 1.0 if 0 <= tt <= dur_s else 0.0
        if 0 <= tt < 0.3:
            e = tt / 0.3
        if dur_s - 0.3 < tt <= dur_s:
            e = (dur_s - tt) / 0.3
        th = amp_rad * e * math.sin(wv * tt)
        thd = amp_rad * e * wv * math.cos(wv * tt)
        thdd = -amp_rad * e * wv * wv * math.sin(wv * tt)
        # pendulum inverted (hand above elbow): world y lateral, z up
        ay_w = r * (thdd * math.cos(th) - thd * thd * math.sin(th)) / 9.81
        az_w = -r * (thdd * math.sin(th) + thd * thd * math.cos(th)) / 9.81
        fw = (0.0, ay_w, az_w + 1.0)
        fd = rot_x(fw, -th)
        fd = rot_z(rot_x(rot_y(fd, m[0]), m[1]), m[2])
        w.add(t0_ms + i * 20, to_counts(fd, rng))
    return t0_ms + n * 20


def trace_wave(name, seed, f_hand, dur_s, amp, reps=1, note=""):
    rng = random.Random(seed)
    w = Writer(name, "neg", 0, note)
    m = (-math.pi / 2 + rng.gauss(0, 0.15), rng.gauss(0, 0.2), rng.uniform(-math.pi, math.pi))
    t = 0
    for _ in range(reps):
        t = wave_seg(rng, w, t, dur_s * rng.uniform(0.85, 1.15), f_hand * rng.uniform(0.9, 1.1), amp, m)
    return w


def trace_shake(name, seed, shakes=1, note="single wrist shake: 4 cycles at 5 Hz, +-1.5 g (saturates)"):
    rng = random.Random(seed)
    w = Writer(name, "neg", 0, note)
    m = (rng.uniform(0, 1), rng.uniform(0, 1), rng.uniform(0, 3))
    i = 0
    for s in range(shakes):
        for k in range(int(2.0 * FS)):            # still
            w.add(i * 20, to_counts(still_vec(m), rng)); i += 1
        for k in range(int(0.8 * FS)):            # 4 cycles @ 5 Hz
            tt = k / FS
            a = 1.5 * math.sin(2 * math.pi * 5 * tt)
            v = still_vec(m)
            w.add(i * 20, to_counts((v[0] + a, v[1] + 0.3 * a, v[2]), rng)); i += 1
    for k in range(int(3.0 * FS)):
        w.add(i * 20, to_counts(still_vec(m), rng)); i += 1
    return w


def trace_glances(name, seed, n=8):
    rng = random.Random(seed)
    w = Writer(name, "neg", 0, "raise to look at the watch and lower again, %d times" % n)
    i = 0
    hang = (math.pi / 2, 0.0, 0.3)
    look = (0.1, 1.2, 0.3)
    def pose(a):
        return tuple(hang[j] + (look[j] - hang[j]) * a for j in range(3))
    for g in range(n):
        seq = [(rng.uniform(1.5, 3.5), 0.0, 0.0), (0.6, 0.0, 1.0), (rng.uniform(1.0, 2.5), 1.0, 1.0), (0.6, 1.0, 0.0)]
        for dur, a0, a1 in seq:
            for k in range(int(dur * FS)):
                x = k / (dur * FS)
                s = 0.5 - 0.5 * math.cos(math.pi * x)
                a = a0 + (a1 - a0) * s
                # the motion itself: a short acceleration then deceleration
                lin = 0.25 * math.sin(2 * math.pi * x) if a0 != a1 else 0.0
                v = still_vec(pose(a))
                w.add(i * 20, to_counts((v[0] + lin, v[1], v[2] + 0.5 * lin), rng)); i += 1
    return w


def main():
    os.makedirs(OUT, exist_ok=True)
    traces = [
        trace_walk("walk_normal_100", 1, 100, 1.80, 0.35, 0.25, 0.80, 0.35, note="normal walk, 1.8 steps/s"),
        trace_walk("walk_brisk_200", 2, 200, 2.10, 0.45, 0.30, 0.85, 0.45, note="brisk walk, 2.1 steps/s, big arm swing"),
        trace_walk("walk_slow_150", 3, 150, 1.40, 0.20, 0.18, 0.60, 0.20, note="slow walk, 1.4 steps/s, weak alternate steps"),
        trace_walk("walk_pocket_120", 4, 120, 1.75, 0.05, 0.22, 0.85, 0.25, note="hardly any arm swing (carrying something)"),
        trace_walk("walk_jitter47_150", 5, 150, 1.90, 0.35, 0.25, 0.80, 0.35, reader_jitter=True,
                   note="awake read path: 50 Hz sensor read every 20-23 ms (sample and hold)"),
        trace_walk("walk_long_500", 6, 500, 1.95, 0.40, 0.25, 0.80, 0.35, note="500 steps, tempo drift"),
        trace_bouts("walk_bouts_4x30", 7, 4, 30, 1.85, 6.0, note="4 bouts of 30 steps, 6 s standing between"),
        trace_walk("run_2p7", 8, 200, 2.70, 0.60, 0.55, 0.90, 0.80, arm_r=0.40,
                   note="running 2.7 steps/s, elbow bent (wrist 0.40 m from the shoulder pivot); peaks clip at +-2 g"),
    ]
    # Randomised walkers over a wide envelope (not hand-picked): cadence,
    # arm swing, bounce, asymmetry, impact, jitter, read path all drawn.
    for k in range(16):
        r = random.Random(1000 + k)
        f = r.uniform(1.3, 2.3)
        traces.append(trace_walk("walk_rand_%02d" % k, 2000 + k, r.randint(60, 220), f,
                                 r.uniform(0.03, 0.5), r.uniform(0.12, 0.35), r.uniform(0.5, 1.0),
                                 r.uniform(0.1, 0.5), reader_jitter=r.random() < 0.5,
                                 note="random walker f=%.2f" % f))
    for k in range(3):   # every negative control with several seeds
        traces += [
            trace_still("still_120s_s%d" % k, 11 + 100 * k),
            trace_typing("typing_90s_s%d" % k, 12 + 100 * k),
            trace_wave("wave_fast_8s_s%d" % k, 13 + 100 * k, 3.0, 8.0, 0.5, note="waving hello, hand at 3 Hz for 8 s"),
            trace_wave("wave_bursts_s%d" % k, 14 + 100 * k, 1.4, 2.0, 0.6, reps=5,
                       note="5 slow waves of 2 s (1.4 Hz) with pauses: each burst shorter than the regulation run"),
            trace_shake("shake_single_s%d" % k, 15 + 100 * k),
            trace_shake("shake_x3_s%d" % k, 16 + 100 * k, shakes=3, note="three separate wrist shakes"),
            trace_glances("glances_8_s%d" % k, 17 + 100 * k),
        ]
    # Documented limitations: reported, not pass/fail.
    info = [
        # a sustained slow wave is rhythmically indistinguishable from walking by magnitude alone
        trace_wave("wave_slow_15s_LIMIT", 18, 1.1, 15.0, 0.6, note="sustained slow wave 15 s (known limitation)"),
        # straight-arm sprint swing: most peaks clip at the +-2 g range
        trace_walk("run_straightarm_LIMIT", 19, 200, 2.70, 0.60, 0.55, 0.90, 0.80,
                   note="running with a straight arm swing: heavy clipping at +-2 g (known limitation)"),
    ]
    for t in info:
        t.kind = "info"
    traces += info
    with open(os.path.join(OUT, "manifest.csv"), "w") as mf:
        mf.write("name,kind,steps,note\n")
        for t in traces:
            with open(os.path.join(OUT, t.name + ".csv"), "w") as f:
                f.write("t_ms,ax,ay,az\n")
                for r in t.rows:
                    f.write("%d,%d,%d,%d\n" % r)
            mf.write('%s,%s,%d,"%s"\n' % (t.name, t.kind, t.steps, t.note))
    print("gen_traces: %d traces -> %s" % (len(traces), OUT))


if __name__ == "__main__":
    main()

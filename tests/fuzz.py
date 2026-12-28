#!/usr/bin/env python3
"""fuzz.py [ROUNDS] [SEED] - random escape codes, resizes, scrolling, damaged
fonts and config files, run through ./screen with its memory checks."""
import os, random, subprocess, sys, tempfile

here = os.path.dirname(os.path.abspath(__file__))
rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(1 << 30)
R = random.Random(seed)
FONTS = [f for f in ("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                     "/usr/share/fonts/truetype/ancient-scripts/Symbola_hint.ttf",
                     "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Regular.otf") if os.path.exists(f)]

def num():
    return R.choice(["", "0", "1", "2", "3", "5", "9", "24", "80", "255", "9999", "99999999999"])

def piece():
    k = R.randrange(14)
    if k < 3:
        return bytes(R.randrange(32, 127) for _ in range(R.randrange(1, 90)))
    if k < 7:
        return ("\x1b[" + R.choice(["", "", "", "?", ">", "="]) + R.choice(";:").join(num() for _ in range(R.randrange(0, 6)))
                + R.choice(["", "", "", " ", "$", "!"]) + R.choice("@ABCDEFGHIJKLMPSTXZ`abcdefghlmnpqrstu")).encode()
    if k == 7:
        return "".join(R.choice("日本語한국😀🚀éñ\u0301\u0302\u200d\ufe0f€\u0323\U000f024b\u0e01\u0e34─│┌▀░⣿\U0001fb00") for _ in range(R.randrange(1, 40))).encode()
    if k == 8:
        m = R.choice([1, 5, 6, 7, 25, 47, 1000, 1002, 1003, 1006, 1047, 1048, 1049, 2004, 2026])
        return f"\x1b[?{m}{R.choice('hl')}".encode()
    if k == 9:
        return ("\x1b[" + ";".join(R.choice(["38;2;%d;%d;%d", "48;2;%d;%d;%d", "38:2::%d:%d:%d"]) % tuple(R.randrange(256) for _ in range(3))
                for _ in range(R.randrange(1, 4))) + "mx").encode()
    if k == 10:
        return R.choice([b"\r\n", b"\n", b"\x1bM", b"\x1bD", b"\x1b7", b"\x1b8", b"\x1bc", b"\x1b#8", b"\x08", b"\t", b"\x1bH", b"\x1b(0", b"\x1b(B", b"\x0e", b"\x0f"])
    if k == 11:
        return R.choice([b"\x1b]0;t\x07", b"\x1b]4;1;?\x07", b"\x1b]11;#123456\x1b\\", b"\x1b]52;c;aGk=\x07", b"\x1bP$qm\x1b\\", b"\x1bP+q41\x1b\\", b"\x1b]104\x07", b"\x1b[22t", b"\x1b[23t", b"\x1b[5b", b"\x1b_x\x1b\\", b"\x1b]" + b"9" * R.randrange(5000)])
    if k == 12:
        return bytes(R.randrange(256) for _ in range(R.randrange(1, 60)))
    return b"\n" * R.randrange(1, 80)

def size():
    return f"{R.choice([1, 2, 3, 7, 20, 80, 133])}x{R.choice([1, 2, 3, 10, 24, 50])}"

bad = 0
for n in range(rounds):
    with tempfile.TemporaryDirectory() as d:
        args, config = [size()], os.path.join(d, "config")
        lines = ["[scroll]", f"lines = {R.choice([0, 1, 5, 50, 1000])}", "[font]", f"size = {R.choice([4, 9, 12, 30])}"]
        if FONTS and R.random() < .4:
            data = bytearray(open(R.choice(FONTS), "rb").read())
            for _ in range(R.randrange(1, 400)):
                data[R.randrange(R.choice([400, len(data)]))] = R.randrange(256)
            if R.random() < .2:
                del data[R.randrange(12, len(data)):]
            open(os.path.join(d, "f.ttf"), "wb").write(data)
            lines.append(f"file = {d}/f.ttf" if R.random() < .5 else f"fallback = {d}/f.ttf")
        if R.random() < .3:
            lines += ["".join(R.choice("[]=#\" abc+.\t") for _ in range(R.randrange(60))) for _ in range(20)]
        open(config, "w").write("\n".join(lines))
        args.append("config:" + config)
        for i in range(R.randrange(2, 14)):
            k = R.randrange(10)
            if k < 5:
                p = os.path.join(d, f"t{i}")
                open(p, "wb").write(b"".join(piece() for _ in range(R.randrange(1, 150))))
                args.append("file:" + p)
            elif k == 5: args.append("size:" + size())
            elif k == 6: args.append(f"view:{R.randrange(-60, 200)}")
            elif k == 9: args.append(f"zoom:{R.randrange(4, 40)}")
            elif k == 7:
                args += [f"mouse:{t},{R.choice([1, 1, 1, 4, 5])},{R.randrange(140)},{R.randrange(55)},{R.choice([0, 0, 1, 4])}" for t in "pmr"] + ["copied"]
            else: args.append("key:" + R.choice(["Up", "a", "ctrl+shift+c", "ctrl+shift+v", "shift+Prior", "ctrl+shift+Up", "F5"]))
        try:
            r = subprocess.run([here + "/screen", *args, "show", "cells"], capture_output=True, timeout=60,
                               env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1", "HOME": d})
            err = r.stderr.decode(errors="replace")
            ok = r.returncode == 0 or "no usable font" in err
        except subprocess.TimeoutExpired:
            ok, err = False, "TOO SLOW"
        if not ok:
            bad += 1
            keep = os.path.join(tempfile.gettempdir(), f"mote-fuzz-{seed}-{n}")
            subprocess.run(["cp", "-r", d, keep])
            print(f"round {n} (seed {seed}) failed; files in {keep}\n", " ".join(a.replace(d, keep) for a in args), "\n", err[:1800])
            if bad >= 3:
                break
print(f"{n + 1} rounds, {bad} failed (seed {seed})")
sys.exit(bad > 0)

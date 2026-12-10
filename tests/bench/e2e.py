"""End-to-end loopback download benchmark, alternating several dlx builds.

usage: e2e.py PORTFILE OUTDIR REPS CONNS(csv) LABEL=EXE [LABEL=EXE...] [-- extra dlx args]

Windows (uses curl.exe and NUL). Start range_server.py first; PORTFILE is the file it
writes. Times include dlx's final FlushFileBuffers, so on most disks they are bounded by
the disk's sustained write speed, not by the network.
"""
import json
import os
import shutil
import statistics
import subprocess
import sys
import time

argv = sys.argv[1:]
extra = ["--verify", "off"]
if "--" in argv:
    i = argv.index("--")
    extra = argv[i + 1:]
    argv = argv[:i]
portfile, outdir, reps, conns = argv[0], argv[1], int(argv[2]), [int(c) for c in argv[3].split(",")]
exes = dict(a.split("=", 1) for a in argv[4:])
port, digest = open(portfile).read().split()
url = f"http://127.0.0.1:{port}/payload.bin"


def fresh():
    shutil.rmtree(outdir, ignore_errors=True)
    os.makedirs(outdir)


def run_curl(n, size):
    """n parallel range requests discarded to NUL: network + origin ceiling."""
    chunk = size // n
    t0 = time.perf_counter()
    procs = []
    for i in range(n):
        a = i * chunk
        b = size - 1 if i == n - 1 else (i + 1) * chunk - 1
        procs.append(subprocess.Popen(["curl.exe", "-s", "-r", f"{a}-{b}", "-o", "NUL", url]))
    for p in procs:
        p.wait()
    return time.perf_counter() - t0


def run_dlx(exe, n):
    fresh()
    t0 = time.perf_counter()
    r = subprocess.run([exe, "-q", "--json", "-c", str(n), "--dir", outdir, *extra, url],
                       capture_output=True, text=True)
    el = time.perf_counter() - t0
    if r.returncode:
        raise SystemExit(f"dlx failed {r.returncode}: {r.stdout} {r.stderr}")
    done = [json.loads(l) for l in r.stdout.splitlines() if '"done"' in l][0]
    ver = done.get("verification") or {}
    if ver.get("state") == "verified" and ver.get("actual") != digest:
        raise SystemExit("digest mismatch")
    if ver.get("state") not in (None, "verified", "unverified"):
        raise SystemExit(f"unexpected verification {ver}")
    return el, done["size"]


size = int([l for l in subprocess.run(["curl.exe", "-sI", url], capture_output=True, text=True)
            .stdout.splitlines() if l.lower().startswith("content-length")][0].split(":")[1])
mb = size / 1048576
for n in conns:
    res = {k: [] for k in exes}
    curl = []
    for _ in range(reps):
        curl.append(run_curl(n, size))
        for k, exe in exes.items():
            el, got = run_dlx(exe, n)
            assert got == size
            res[k].append(el)
    line = f"conns={n:2d}  curl->NUL {mb/statistics.median(curl):7.1f} MiB/s"
    for k, v in res.items():
        m = statistics.median(v)
        line += f" | {k} {m:6.2f}s {mb/m:7.1f} MiB/s [{' '.join('%.2f' % x for x in v)}]"
    print(line, flush=True)
shutil.rmtree(outdir, ignore_errors=True)

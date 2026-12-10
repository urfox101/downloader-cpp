"""Check bench_core 'vectors' output against hashlib. usage: vectors.py < output"""
import hashlib
import sys

algos = {"md5": hashlib.md5, "sha1": hashlib.sha1, "sha256": hashlib.sha256,
         "sha512": hashlib.sha512, "blake2b": lambda d: hashlib.blake2b(d, digest_size=64)}
cache = {}
checked = bad = 0
for line in sys.stdin:
    algo, n, kind, hexd = line.split()
    n = int(n)
    if n not in cache:
        cache[n] = bytes((i * 7 + 3) & 0xFF for i in range(n))
    want = algos[algo](cache[n]).hexdigest()
    checked += 1
    if want != hexd:
        bad += 1
        if bad < 5:
            print("MISMATCH", algo, n, kind, hexd, want)
print(f"checked {checked} digests, {bad} mismatches")
sys.exit(1 if bad else 0)

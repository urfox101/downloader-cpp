"""Historical public CLI, installer language, and Ninja resource graph contracts."""
import random
import re
import subprocess
import sys
from pathlib import Path


def help_first_line(executable):
    def first(args):
        run = subprocess.run([executable, *args], check=True, capture_output=True,
                             text=True, encoding="utf-8", timeout=10)
        return run.stdout.splitlines()[0]

    version = first(["--version"])
    if not re.fullmatch(r"dlxctl \d+\.\d+\.\d+\S*", version):
        raise ValueError(f"unexpected version: {version!r}")
    rng = random.Random(0x23D3496)
    for i in range(24):
        options = [["--local"], ["--endpoint", "http://127.0.0.1:1"],
                   ["--data-dir", f"unused {rng.randrange(10000)}"]]
        rng.shuffle(options)
        args = [v for pair in options[:i % 4] for v in pair]
        args.append(["-h", "--help", "help"][i % 3])
        line = first(args)
        if not line.startswith(version + " - "):
            raise ValueError(f"{args!r}: bad first line {line!r}")


def license_selection(source_dir):
    installer = source_dir / "installer/downloader-cpp.iss"
    source = installer.read_text(encoding="utf-8-sig")
    default = re.search(r"(?m)^LicenseFile=(.+)$", source).group(1)
    languages = source.split("[Languages]", 1)[1].split("[", 1)[0]
    actual = {}
    for line in languages.splitlines():
        if not line.startswith("Name:"):
            continue
        fields = dict(re.findall(r'(\w+):\s*"([^"]+)"', line))
        path = installer.parent / fields.get("LicenseFile", default).replace("\\", "/")
        actual[fields["Name"]] = path.read_text(encoding="utf-8-sig")
    for name, fragment in (("english", "commercial"), ("chinesetraditional", "付費書面授權")):
        if fragment not in actual[name].lower():
            raise ValueError(f"{name} setup did not select its commercial-use terms")


def ninja_resources(ninja, build_dir, source_dir):
    # Query the generated graph. Each on-disk resource referenced by app.rc must
    # be a normal or implicit prerequisite of the resource object.
    rc = source_dir / "src/gui/app.rc"
    targets = subprocess.check_output([ninja, "-C", build_dir, "-t", "targets", "all"],
                                      encoding="utf-8").splitlines()
    obj = next(t.split(": ", 1)[0] for t in targets if re.search(r"/app\.rc\.(obj|res): ", t))
    graph = subprocess.check_output([ninja, "-C", build_dir, "-t", "query", obj], encoding="utf-8")
    inputs = graph.split("  input:", 1)[1].split("  outputs:", 1)[0]
    deps = set()
    for line in inputs.splitlines()[1:]:
        entry = line.strip()
        if entry and not entry.startswith("||"):
            deps.add((build_dir / entry.removeprefix("| ")).resolve())
    references = re.findall(r'^\s*(?:#include|\S+\s+(?:24|ICON|RCDATA))\s+"([^"]+)"',
                            rc.read_text(), re.MULTILINE)
    missing = [ref for ref in references if (rc.parent / ref).resolve() not in deps]
    if not references or missing:
        raise ValueError(f"resource object lacks rebuild dependencies: {missing}")


if __name__ == "__main__":
    source_dir = Path(sys.argv[2]).resolve()
    if sys.argv[1] == "cli":
        help_first_line(sys.argv[3])
        license_selection(source_dir)
    elif sys.argv[1] == "resources":
        ninja_resources(sys.argv[3], Path(sys.argv[4]).resolve(), source_dir)
    else:
        raise SystemExit("expected cli or resources")

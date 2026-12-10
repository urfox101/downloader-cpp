"""Compile installer procedures with in-memory registry, process, and clock APIs.

The only files written by the compiled program are its result and ordinary Inno
temporary files. The project's disposable-runner smoke test covers real HKCU.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

MOCKS = {
    "RegQueryStringValue", "RegWriteStringValue", "RegWriteExpandStringValue",
    "RegWriteDWordValue", "RegValueExists", "RegDeleteValue", "RegDeleteKeyIfEmpty",
    "RegKeyExists", "FileExists", "Exec", "Sleep",
}


def main(source, compiler, group="all"):
    text = Path(source).read_text(encoding="utf-8-sig").split("[Code]", 1)[1]
    text = text.split("procedure CurStepChanged;", 1)[0].split("procedure CurStepChanged(", 1)[0]
    # The only external declaration reads the type of HKCU\Environment\Path.
    text = re.sub(r"function GetRegistryValue\(.*?external '[^']+';", "", text, flags=re.S)
    # Compile the same callers and conditionals as setup. Replace only OS/UI boundaries.
    text = re.sub(r"\b(" + "|".join(sorted(MOCKS)) + r")\b", r"Fake\1", text)
    text = text.replace("WizardForm.PrevAppDir", "PreviousDir").replace("WizardForm.DirEdit.Text", "ChosenDir")
    text = text.replace("WizardDirValue", "ChosenDir").replace("procedure InitializeWizard;", "procedure ChooseDir;")
    text = text.replace("{autopf}", r"C:\Programs")
    pos = re.search(r"(?m)^(?:function|procedure) ", text).start()
    harness = Path(__file__).with_name("installer_fixture.iss").read_text(encoding="utf-8-sig")
    harness = harness.replace("; INSERT CONSTANTS", text[:pos]).replace("; INSERT PROCEDURES", text[pos:])
    compiler = Path(compiler).resolve()
    with tempfile.TemporaryDirectory(prefix="dlcpp-iss-") as temp:
        temp = Path(temp).resolve()
        script = temp / "fixture.iss"
        script.write_text(harness, encoding="utf-8-sig")
        subprocess.run([compiler, "/Q", "/DTest" + group, script], cwd=temp, check=True, timeout=60)
        proc = subprocess.run([temp / "fixture.exe", "/CURRENTUSER", "/VERYSILENT", "/SUPPRESSMSGBOXES",
                               "/NORESTART", "/RESULT=" + str(temp / "result.txt")],
                              cwd=temp, env={**os.environ, "TMP": str(temp), "TEMP": str(temp)}, timeout=60)
        result = (temp / "result.txt").read_text(encoding="utf-8-sig")
        if result != "PASS":
            raise ValueError(f"installer {group}: {result} (exit {proc.returncode})")


if __name__ == "__main__":
    main(*sys.argv[1:])

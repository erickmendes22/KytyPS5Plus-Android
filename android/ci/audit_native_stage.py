"""Validate the sealed ARM64 stage independently of the APK packaging steps."""
import importlib.util
from pathlib import Path
import os
import re
import subprocess
import sys

import native_cache

def audit(stage, key, readelf=None):
    spec = importlib.util.spec_from_file_location(
        "packaging_audit", Path(__file__).resolve().parents[2] / "scripts/android/audit-apk.py")
    package = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(package)
    manifest = native_cache.verify(stage, key)
    libraries = native_cache.LIBRARIES
    if set(libraries) != package.EXPECTED:
        raise ValueError("Native library manifest differs from packaging policy")
    for name, relative in sorted(libraries.items()):
        path = stage / relative
        if readelf is None:
            report = subprocess.run(["readelf", "-d", str(path)], check=True, capture_output=True, text=True).stdout
        else:
            report = readelf(path)
        deps = set(re.findall(r"Shared library: \[([^]]+)\]", report))
        missing = deps - set(libraries) - package.ANDROID_SYSTEM
        if missing:
            raise ValueError(f"{name}: unresolved dependencies {sorted(missing)}")
    core = (stage / libraries["libmain.so"]).read_bytes()
    for feature, marker in package.EMBEDDED_FEATURES.items():
        if marker not in core:
            raise ValueError(f"Missing native component: {feature}")
    print("PASS: sealed ARM64 stage, exact compatibility key, hashes, dependency closure and embedded components")
    print("Native source revision:", manifest["source_commit"])
    return manifest

if __name__ == "__main__":
    audit(Path(os.environ["RUNNER_TEMP"]) / "native", sys.argv[1])

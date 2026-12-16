#!/usr/bin/env python3
"""
Generate release firmware binaries, merged flash image, SHA256SUMS.txt,
and WebFlash manifest.json directly from real ESP-IDF build/flasher_args.json offsets.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys

def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()

def main() -> int:
    if len(sys.argv) < 4:
        print("Usage: generate_release_artifacts.py <build_dir> <out_dir> <version> [manifest_out]", file=sys.stderr)
        return 2

    build_dir = os.path.abspath(sys.argv[1])
    out_dir = os.path.abspath(sys.argv[2])
    version = sys.argv[3]
    manifest_out = os.path.abspath(sys.argv[4]) if len(sys.argv) > 4 else os.path.join(out_dir, "manifest.json")

    flasher_args_path = os.path.join(build_dir, "flasher_args.json")
    if not os.path.isfile(flasher_args_path):
        print(f"ERROR: flasher_args.json not found in {build_dir}", file=sys.stderr)
        return 1

    with open(flasher_args_path, "r", encoding="utf-8") as f:
        fa = json.load(f)

    os.makedirs(out_dir, exist_ok=True)
    flash_files = fa.get("flash_files", {})
    if not flash_files:
        print("ERROR: No flash_files entries in flasher_args.json", file=sys.stderr)
        return 1

    # Copy individual component binaries and collect exact real offsets
    parts = []
    merge_cmd_pairs = []
    copied_files = []

    for offset_hex, rel_path in sorted(flash_files.items(), key=lambda kv: int(kv[0], 16)):
        src = os.path.join(build_dir, rel_path)
        if not os.path.isfile(src):
            print(f"ERROR: Missing build binary {src}", file=sys.stderr)
            return 1
        base = os.path.basename(rel_path)
        # Rename main app binary to firmware.bin for clarity while preserving esp32cam.bin
        dst_name = "firmware.bin" if base == "esp32cam.bin" else base
        dst = os.path.join(out_dir, dst_name)
        shutil.copy2(src, dst)
        copied_files.append(dst_name)
        offset_int = int(offset_hex, 16)
        parts.append({"path": f"firmware/{dst_name}", "offset": offset_int})
        merge_cmd_pairs.extend([offset_hex, dst])

    # Generate merged full flash image at 0x0 using esptool
    merged_name = f"esp32cam-{version}-merged.bin"
    merged_path = os.path.join(out_dir, merged_name)
    flash_settings = fa.get("flash_settings", {})
    flash_mode = flash_settings.get("flash_mode", "qio")
    flash_freq = flash_settings.get("flash_freq", "80m")
    flash_size = flash_settings.get("flash_size", "16MB")

    esptool_cmd = [
        sys.executable, "-m", "esptool",
        "--chip", "esp32s3",
        "merge_bin",
        "-o", merged_path,
        "--flash_mode", flash_mode,
        "--flash_freq", flash_freq,
        "--flash_size", flash_size,
    ] + merge_cmd_pairs

    print("Running:", " ".join(esptool_cmd))
    subprocess.run(esptool_cmd, check=True)
    copied_files.append(merged_name)

    # Also copy merged image as fixed filename for WebFlash / latest link
    latest_merged = os.path.join(out_dir, "esp32cam-merged.bin")
    shutil.copy2(merged_path, latest_merged)

    # Generate SHA256SUMS.txt
    sums_path = os.path.join(out_dir, "SHA256SUMS.txt")
    with open(sums_path, "w", encoding="utf-8") as sf:
        for fname in sorted(set(copied_files)):
            fpath = os.path.join(out_dir, fname)
            sf.write(f"{sha256_file(fpath)}  {fname}\n")

    # Generate ESP Web Tools manifest.json using REAL offsets from flasher_args.json
    manifest = {
        "name": "ESP32CAM",
        "version": version,
        "home_assistant_domain": "esphome",
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": "ESP32-S3",
                "parts": parts,
            }
        ],
    }
    os.makedirs(os.path.dirname(manifest_out), exist_ok=True)
    with open(manifest_out, "w", encoding="utf-8") as mf:
        json.dump(manifest, mf, indent=2)
        mf.write("\n")

    print(f"Generated release artifacts in {out_dir} and manifest at {manifest_out}")
    print("Real offsets:", json.dumps(parts))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())

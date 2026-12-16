#!/usr/bin/env python3
"""
Generate dual-variant (TFT + Standard) or single-variant release firmware binaries,
merged flash images, SHA256SUMS.txt, and ESP Web Tools manifest(s) directly from
real ESP-IDF build/flasher_args.json offsets.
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


def build_variant(build_dir: str, out_dir: str, version: str, variant: str, manifest_out: str) -> list[str]:
    flasher_args_path = os.path.join(build_dir, "flasher_args.json")
    if not os.path.isfile(flasher_args_path):
        raise FileNotFoundError(f"flasher_args.json not found in {build_dir}")

    with open(flasher_args_path, "r", encoding="utf-8") as f:
        fa = json.load(f)

    os.makedirs(out_dir, exist_ok=True)
    flash_files = fa.get("flash_files", {})
    parts = []
    merge_pairs = []
    produced = []

    for offset_hex, rel_path in sorted(flash_files.items(), key=lambda kv: int(kv[0], 16)):
        src = os.path.join(build_dir, rel_path)
        if not os.path.isfile(src):
            raise FileNotFoundError(f"Missing binary {src}")
        base = os.path.basename(rel_path)
        if base == "esp32cam.bin":
            dst_name = f"esp32cam-{version}-{variant}-ota.bin"
        else:
            dst_name = base
        dst = os.path.join(out_dir, dst_name)
        shutil.copy2(src, dst)
        produced.append(dst_name)
        parts.append({"path": f"firmware/{dst_name}", "offset": int(offset_hex, 16)})
        merge_pairs.extend([offset_hex, dst])

    merged_name = f"esp32cam-{version}-{variant}-merged.bin"
    merged_path = os.path.join(out_dir, merged_name)
    fs = fa.get("flash_settings", {})
    cmd = [
        sys.executable, "-m", "esptool",
        "--chip", "esp32s3",
        "merge-bin",
        "-o", merged_path,
        "--flash-mode", fs.get("flash_mode", "dio"),
        "--flash-freq", fs.get("flash_freq", "80m"),
        "--flash-size", fs.get("flash_size", "16MB"),
    ] + merge_pairs
    subprocess.run(cmd, check=True)
    produced.append(merged_name)

    if variant == "tft":
        shutil.copy2(merged_path, os.path.join(out_dir, "esp32cam-merged.bin"))
        shutil.copy2(os.path.join(out_dir, f"esp32cam-{version}-tft-ota.bin"), os.path.join(out_dir, "firmware.bin"))

    label = "ESP32CAM TFT Edition" if variant == "tft" else "ESP32CAM Standard"
    manifest = {
        "name": label,
        "version": version,
        "new_install_prompt_erase": False,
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

    print(f"[{variant}] Generated {merged_name} & {manifest_out} | parts={parts}")
    return produced


def main() -> int:
    # Usage:
    #   Dual mode:   generate_release_artifacts.py --dual <tft_build> <std_build> <out_dir> <version> <installer_dir>
    #   Single mode: generate_release_artifacts.py <build_dir> <out_dir> <version> [manifest_out]
    if len(sys.argv) == 7 and sys.argv[1] == "--dual":
        _, _, tft_b, std_b, out_dir, version, inst_dir = sys.argv
        files = []
        files.extend(build_variant(tft_b, out_dir, version, "tft", os.path.join(inst_dir, "manifest-tft.json")))
        files.extend(build_variant(std_b, out_dir, version, "standard", os.path.join(inst_dir, "manifest-standard.json")))
        shutil.copy2(os.path.join(inst_dir, "manifest-tft.json"), os.path.join(inst_dir, "manifest.json"))
    elif len(sys.argv) >= 4:
        build_dir, out_dir, version = sys.argv[1:4]
        manifest_out = sys.argv[4] if len(sys.argv) > 4 else os.path.join(out_dir, "manifest.json")
        files = build_variant(build_dir, out_dir, version, "tft", manifest_out)
    else:
        print("Invalid arguments", file=sys.stderr)
        return 2

    sums_path = os.path.join(out_dir, "SHA256SUMS.txt")
    with open(sums_path, "w", encoding="utf-8") as sf:
        for fname in sorted(set(files)):
            sf.write(f"{sha256_file(os.path.join(out_dir, fname))}  {fname}\n")
    print(f"Wrote {sums_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

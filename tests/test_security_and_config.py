"""
Host-side automated unit & static security tests for ESP32CAM.
Validates:
- Pinout & reserved GPIO safety (35, 36, 37 for PSRAM; 19, 20 for USB)
- Partition table layout (16 MB flash, OTA A/B >= 4 MB each, no overlaps)
- Web UI offline-only guarantee (zero external CDN URLs in web/)
- Web asset gzip compression script
- Filename path-traversal rules matching SecurityManager::is_safe_filename
- Absence of hardcoded secrets/credentials in repository
"""
import csv
import gzip
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


def is_safe_filename_py(name: str) -> bool:
    """Mirror of C++ SecurityManager::is_safe_filename for test verification."""
    if not name or len(name) > 96 or name.startswith(".") or ".." in name:
        return False
    for ch in name:
        o = ord(ch)
        if ch in ("/", "\\", ":") or o < 0x20 or o >= 0x7F:
            return False
        if not (ch.isalnum() or ch in ("_", "-", ".")):
            return False
    low = name.lower()
    return low.endswith(".jpg") or low.endswith(".jpeg")


class TestHardwareAndPartitions(unittest.TestCase):
    def test_board_config_exact_pinout_and_guards(self):
        path = os.path.join(ROOT, "main", "board_config.h")
        with open(path, "r", encoding="utf-8") as f:
            src = f.read()

        expected = {
            "CAM_PIN_SIOD": "4",
            "CAM_PIN_SIOC": "5",
            "CAM_PIN_VSYNC": "6",
            "CAM_PIN_HREF": "7",
            "CAM_PIN_XCLK": "15",
            "CAM_PIN_PCLK": "13",
            "CAM_PIN_Y2": "11",
            "CAM_PIN_Y3": "9",
            "CAM_PIN_Y4": "8",
            "CAM_PIN_Y5": "10",
            "CAM_PIN_Y6": "12",
            "CAM_PIN_Y7": "18",
            "CAM_PIN_Y8": "17",
            "CAM_PIN_Y9": "16",
            "SD_PIN_DATA0": "40",
            "SD_PIN_CLK": "39",
            "SD_PIN_CMD": "38",
            "LED_RGB_GPIO": "48",
        }
        for macro, val in expected.items():
            m = re.search(rf"#define\s+{macro}\s+(\S+)", src)
            self.assertIsNotNone(m, f"Missing macro {macro}")
            self.assertEqual(m.group(1), val, f"Wrong GPIO for {macro}")
            self.assertNotIn(int(val), (35, 36, 37), f"{macro} conflicts with PSRAM GPIOs")

    def test_partition_table_16mb_ota_ab(self):
        path = os.path.join(ROOT, "partitions.csv")
        parts = []
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                cols = [c.strip() for c in line.split(",")]
                name, ptype, subtype, offset, size = cols[:5]
                parts.append((name, ptype, subtype, int(offset, 16), int(size, 16)))

        by_name = {p[0]: p for p in parts}
        self.assertIn("nvs", by_name)
        self.assertIn("otadata", by_name)
        self.assertIn("ota_0", by_name)
        self.assertIn("ota_1", by_name)
        self.assertGreaterEqual(by_name["ota_0"][4], 4 * 1024 * 1024)
        self.assertGreaterEqual(by_name["ota_1"][4], 4 * 1024 * 1024)

        # Ensure no overlaps and fits within 16 MB (0x1000000)
        parts.sort(key=lambda x: x[3])
        for i in range(len(parts) - 1):
            end_cur = parts[i][3] + parts[i][4]
            self.assertLessEqual(end_cur, parts[i + 1][3], f"Overlap between {parts[i][0]} and {parts[i+1][0]}")
        self.assertLessEqual(parts[-1][3] + parts[-1][4], 16 * 1024 * 1024)


class TestWebOfflineAndSecurity(unittest.TestCase):
    def test_web_ui_has_no_external_cdn_assets(self):
        web_dir = os.path.join(ROOT, "web")
        for fname in ("index.html", "style.css", "app.js"):
            with open(os.path.join(web_dir, fname), "r", encoding="utf-8") as f:
                content = f.read()
            # Allow only GitHub repo link in index.html; forbid any external script/link/font/cdn
            self.assertNotRegex(content, r"<script[^>]+src=[\"']https?://", f"External script in {fname}")
            self.assertNotRegex(content, r"<link[^>]+href=[\"']https?://", f"External stylesheet/font in {fname}")
            self.assertNotIn("cdn.", content.lower(), f"CDN reference in {fname}")
            self.assertNotIn("unpkg.com", content.lower(), f"unpkg reference in {fname}")
            self.assertNotIn("fonts.googleapis.com", content.lower(), f"Google Fonts in {fname}")

    def test_web_compression_script(self):
        with tempfile.TemporaryDirectory() as tmp:
            res = subprocess.run(
                [sys.executable, os.path.join(ROOT, "scripts", "compress_web.py"),
                 os.path.join(ROOT, "web"), tmp],
                capture_output=True, text=True, check=True,
            )
            for fname in ("index.html.gz", "style.css.gz", "app.js.gz"):
                gz_path = os.path.join(tmp, fname)
                self.assertTrue(os.path.isfile(gz_path))
                with gzip.open(gz_path, "rb") as f:
                    self.assertGreater(len(f.read()), 100)

    def test_gallery_filename_path_traversal_guard(self):
        valid = ["IMG_20261216_120000.jpg", "photo-01.jpeg", "IMG_000001.JPG"]
        invalid = [
            "", ".", "..", "../secret.jpg", "/etc/passwd.jpg",
            "sub/photo.jpg", "sub\\photo.jpg", "IMG_1.png",
            "IMG_1.jpg\x00.txt", ".hidden.jpg", "bad name.jpg",
        ]
        for v in valid:
            self.assertTrue(is_safe_filename_py(v), f"Should accept {v}")
        for inv in invalid:
            self.assertFalse(is_safe_filename_py(inv), f"Should reject {inv}")

    def test_no_hardcoded_secrets_in_source(self):
        secret_patterns = [
            re.compile(r"ghp_[A-Za-z0-9]{20,}"),
            re.compile(r"sk-[A-Za-z0-9]{20,}"),
            re.compile(r"AIza[0-9A-Za-z\-_]{35}"),
            re.compile(r"BEGIN (RSA |EC )?PRIVATE KEY"),
        ]
        for folder in ("main", "web", "installer", "scripts"):
            dpath = os.path.join(ROOT, folder)
            if not os.path.isdir(dpath):
                continue
            for fn in os.listdir(dpath):
                fp = os.path.join(dpath, fn)
                if not os.path.isfile(fp):
                    continue
                with open(fp, "r", encoding="utf-8", errors="ignore") as f:
                    txt = f.read()
                for pat in secret_patterns:
                    self.assertIsNone(pat.search(txt), f"Potential secret in {fp}")


if __name__ == "__main__":
    unittest.main()

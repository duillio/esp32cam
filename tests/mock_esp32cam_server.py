#!/usr/bin/env python3
"""
Local mock server for testing the real ESP32CAM embedded Web UI (web/) in a browser
without physical hardware attached. Serves the exact web/ files and simulates all
REST API endpoints + MJPEG /stream + JPEG /capture.
"""
import http.server
import json
import os
import struct
import time
import urllib.parse
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
WEB_DIR = os.path.join(ROOT, "web")
DEMO_PASS = "ESP32CAM-DEMO"
SESSION_TOK = "a" * 64
CSRF_TOK = "b" * 32

# Minimal valid 1x1 JPEG (or colored SVG/JPEG) for capture/stream mock
# Valid 16x16 dark-blue/cyan test JPEG bytes (SOI..EOI)
SAMPLE_JPEG = bytes.fromhex(
    "ffd8ffe000104a46494600010101004800480000ffdb00430003020203020203"
    "03030304030304050805050404050a070706080c0a0c0c0b0a0b0b0d0e12100d"
    "0e110e0b0b1016101113141515150c0f171816141812141514ffc0000b080010"
    "001001011100ffc40014000100000000000000000000000000000009ffc40014"
    "100100000000000000000000000000000000ffda0008010100003f00d2cf20ff"
    "d9"
)

STATE = {
    "camera": {
        "framesize": "VGA",
        "photo_framesize": "QSXGA",
        "quality": 12,
        "brightness": 0,
        "contrast": 0,
        "saturation": 0,
        "sharpness": 0,
        "special_effect": 0,
        "wb_mode": 0,
        "awb": True,
        "awb_gain": True,
        "aec": True,
        "aec2": True,
        "ae_level": 0,
        "aec_value": 300,
        "agc": True,
        "agc_gain": 0,
        "bpc": True,
        "wpc": True,
        "lenc": True,
        "hmirror": False,
        "vflip": False,
        "xclk_mhz": 20,
    },
    "photos": [
        {"name": "IMG_20261216_120000.jpg", "size": 248320, "mtime": 1797433200, "url": "/api/gallery/download?file=IMG_20261216_120000.jpg"},
        {"name": "IMG_20261216_120512.jpg", "size": 512040, "mtime": 1797433512, "url": "/api/gallery/download?file=IMG_20261216_120512.jpg"},
    ],
    "led": {"enabled": True, "status": "operational", "r": 0, "g": 220, "b": 60, "brightness": 25},
    "frames": 1420,
}


class MockHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def _is_authed(self):
        cookie = self.headers.get("Cookie", "")
        return f"esp32cam_session={SESSION_TOK}" in cookie

    def _send_json(self, code, obj, extra_headers=None):
        raw = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(raw)

    def _send_file(self, rel, ctype):
        with open(os.path.join(WEB_DIR, rel), "rb") as f:
            raw = f.read()
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        p = parsed.path
        if p in ("/", "/index.html"):
            return self._send_file("index.html", "text/html; charset=utf-8")
        if p == "/style.css":
            return self._send_file("style.css", "text/css; charset=utf-8")
        if p == "/app.js":
            return self._send_file("app.js", "application/javascript; charset=utf-8")

        if p == "/api/status":
            authed = self._is_authed()
            obj = {
                "app": "ESP32CAM",
                "version": "1.0.0",
                "authenticated": authed,
                "ap_active": False,
                "sta_connected": True,
                "hostname": "esp32cam",
                "is_default_password": False,
            }
            if authed:
                obj.update({"csrf_token": CSRF_TOK, "camera_ready": True, "sensor": "OV5640 (5MP)", "fps": 18.4})
            return self._send_json(200, obj)

        if not self._is_authed():
            return self._send_json(401, {"error": "Authentication required"})

        if p == "/api/system":
            STATE["frames"] += 15
            return self._send_json(200, {
                "app": "ESP32CAM", "board": "ESP32-S3-WROOM N16R8", "fw_version": "1.0.0",
                "idf_version": "v6.0.3", "ota_partition": "ota_0",
                "cpu": {"model": "ESP32-S3", "cores": 2, "revision": 2, "freq_mhz": 240, "temp_supported": True, "temp_c": 41.5, "uptime_sec": 3742},
                "memory": {"flash_total": 16777216, "heap_total": 327680, "heap_free": 198400, "heap_min_free": 172000, "psram_total": 8388608, "psram_free": 6815744, "psram_min_free": 6291456},
                "camera": {"initialized": True, "is_ov5640": True, "sensor": "OV5640 (5MP)", "pid": 0x5640, "fps_current": 18.4, "fps_avg": 17.9, "frames_captured": STATE["frames"], "capture_errors": 0, "recoveries": 0, "stream_clients": 1, "last_frame_ms": 54},
                "network": {"sta_connected": True, "ap_active": False, "ssid": "Lab-WiFi-2.4G", "ip": "192.168.1.55", "ap_ip": "192.168.4.1", "mac": "AA:BB:CC:DD:EE:FF", "hostname": "esp32cam", "rssi": -54, "reconnects": 0, "use_static_ip": False, "static_ip": "", "gateway": "192.168.1.1", "netmask": "255.255.255.0", "dns": "8.8.8.8", "ntp_server": "pool.ntp.org", "timezone": "BRT3"},
                "storage": {"mounted": True, "card_name": "SD32G", "total_bytes": 31914983424, "used_bytes": 1073741824, "free_bytes": 30841241600},
                "led": STATE["led"],
            })

        if p == "/api/camera":
            return self._send_json(200, STATE["camera"])

        if p == "/api/camera/capabilities":
            return self._send_json(200, {
                "initialized": True, "is_ov5640": True, "sensor": "OV5640 (5MP)", "pid": 0x5640, "psram": True, "max_stream_clients": 2,
                "stream_resolutions": [
                    {"id": "QVGA", "label": "QVGA (320x240)", "width": 320, "height": 240},
                    {"id": "VGA", "label": "VGA (640x480)", "width": 640, "height": 480},
                    {"id": "SVGA", "label": "SVGA (800x600)", "width": 800, "height": 600},
                    {"id": "XGA", "label": "XGA (1024x768)", "width": 1024, "height": 768},
                    {"id": "HD", "label": "HD (1280x720)", "width": 1280, "height": 720},
                    {"id": "SXGA", "label": "SXGA (1280x1024)", "width": 1280, "height": 1024},
                    {"id": "UXGA", "label": "UXGA (1600x1200)", "width": 1600, "height": 1200},
                ],
                "photo_resolutions": [
                    {"id": "VGA", "label": "VGA (640x480)", "width": 640, "height": 480},
                    {"id": "HD", "label": "HD (1280x720)", "width": 1280, "height": 720},
                    {"id": "UXGA", "label": "UXGA (1600x1200)", "width": 1600, "height": 1200},
                    {"id": "FHD", "label": "Full HD (1920x1080)", "width": 1920, "height": 1080},
                    {"id": "QXGA", "label": "QXGA (2048x1536)", "width": 2048, "height": 1536},
                    {"id": "QSXGA", "label": "QSXGA / 5MP (2592x1944)", "width": 2592, "height": 1944},
                ],
                "controls": {k: True for k in ("brightness", "contrast", "saturation", "sharpness", "aec", "aec2", "ae_level", "aec_value", "agc", "agc_gain", "awb", "wb_mode", "hmirror", "vflip", "lenc", "special_effect", "bpc", "wpc")},
            })

        if p == "/api/gallery":
            return self._send_json(200, {
                "mounted": True, "total_bytes": 31914983424, "used_bytes": 1073741824, "free_bytes": 30841241600,
                "photos": STATE["photos"],
            })

        if p in ("/capture", "/api/gallery/download"):
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(len(SAMPLE_JPEG)))
            self.end_headers()
            self.wfile.write(SAMPLE_JPEG)
            return

        if p == "/stream":
            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace;boundary=esp32camframe")
            self.end_headers()
            try:
                for _ in range(5):
                    self.wfile.write(b"\r\n--esp32camframe\r\nContent-Type: image/jpeg\r\nContent-Length: " + str(len(SAMPLE_JPEG)).encode() + b"\r\n\r\n" + SAMPLE_JPEG)
                    self.wfile.flush()
                    time.sleep(0.2)
            except Exception:
                pass
            return

        if p == "/api/wifi/scan":
            return self._send_json(200, {"networks": [
                {"ssid": "Lab-WiFi-2.4G", "rssi": -52, "channel": 6, "encrypted": True},
                {"ssid": "Studio-IoT", "rssi": -68, "channel": 11, "encrypted": True},
            ]})

        if p == "/api/logs":
            return self._send_json(200, {
                "level": "ALL",
                "logs": "I (412) esp32cam: ESP32CAM Firmware v1.0.0 (ESP32-S3-WROOM N16R8)\nI (520) cam_mgr: OV5640 sensor validated! PID=0x5640 VER=0xB0\nI (610) sd_mgr: microSD mounted: SD32G | Total: 30436 MB\nI (1280) wifi_mgr: Wi-Fi connected! IP=192.168.1.55 | mDNS=http://esp32cam.local\n",
            })

        self._send_json(404, {"error": "Not found"})

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)
        p = parsed.path
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length) if length > 0 else b"{}"
        data = json.loads(body.decode("utf-8")) if body.startswith(b"{") else {}

        if p == "/api/auth/login":
            if data.get("password") == DEMO_PASS:
                return self._send_json(200, {"ok": True, "csrf_token": CSRF_TOK, "is_default_password": False},
                                       {"Set-Cookie": f"esp32cam_session={SESSION_TOK}; Path=/; HttpOnly; SameSite=Strict"})
            return self._send_json(401, {"error": "Invalid credentials"})

        if not self._is_authed():
            return self._send_json(401, {"error": "Authentication required"})

        if p == "/api/gallery/capture":
            fname = f"IMG_{int(time.time())}.jpg"
            STATE["photos"].insert(0, {"name": fname, "size": 310240, "mtime": int(time.time()), "url": f"/api/gallery/download?file={fname}"})
            return self._send_json(201, {"ok": True, "mounted": True, "name": fname, "size": 310240})

        if p == "/api/led":
            STATE["led"].update({k: data[k] for k in ("enabled", "r", "g", "b", "brightness") if k in data})
            return self._send_json(200, {"ok": True, **STATE["led"]})

        self._send_json(200, {"ok": True, "message": "OK"})

    def do_PATCH(self):
        if not self._is_authed():
            return self._send_json(401, {"error": "Authentication required"})
        length = int(self.headers.get("Content-Length", "0"))
        data = json.loads(self.rfile.read(length).decode("utf-8")) if length > 0 else {}
        if data.get("preset") == "performance":
            STATE["camera"].update({"framesize": "VGA", "quality": 18})
        elif data.get("preset") == "balanced":
            STATE["camera"].update({"framesize": "SVGA", "quality": 12})
        elif data.get("preset") == "high_quality":
            STATE["camera"].update({"framesize": "HD", "quality": 8})
        else:
            for k, v in data.items():
                if k in STATE["camera"]:
                    STATE["camera"][k] = v
        return self._send_json(200, STATE["camera"])

    def do_DELETE(self):
        if not self._is_authed():
            return self._send_json(401, {"error": "Authentication required"})
        parsed = urllib.parse.urlparse(self.path)
        qs = urllib.parse.parse_qs(parsed.query)
        fname = qs.get("file", [""])[0]
        STATE["photos"] = [x for x in STATE["photos"] if x["name"] != fname]
        return self._send_json(200, {"ok": True, "deleted": fname})


if __name__ == "__main__":
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 8765), MockHandler)
    print("Mock ESP32CAM server running on http://127.0.0.1:8765 (password: ESP32CAM-DEMO)", flush=True)
    srv.serve_forever()

"""Uploads the build's ELF to Vittil, so the crashes of this build are decoded.

Run by the build after the link (CMakeLists.txt, and Makefile.projbuild in a
GNU make build), with the ELF, the build's settings and a stamp file:

    python elf_upload.py <app.elf> <config/sdkconfig.json or sdkconfig> <stamp>

The project key and the server come from the settings; the key is never
printed. On success it prints one line and writes the stamp. Anything else (no
network, the server down, a refused key) prints nothing and removes the stamp,
so the next build tries again; it never fails the build.
"""

import gzip
import hashlib
import json
import os
import ssl
import sys

if sys.version_info[0] < 3:  # the build of an old ESP-IDF may run on Python 2
    print("vittil: the ELF upload needs Python 3; the ELF was not uploaded")
    sys.exit(0)
import urllib.request

TIMEOUT_S = 10


def settings(path):
    """The build's settings without the CONFIG_ prefix: a CMake build's
    sdkconfig.json, or sdkconfig itself where the build has no JSON (GNU make)."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if path.endswith(".json"):
        return json.loads(text)
    config = {}
    for line in text.splitlines():
        name, eq, value = line.partition("=")
        if eq and name.startswith("CONFIG_"):
            config[name[len("CONFIG_"):]] = value.strip().strip('"')
    return config


def upload(elf_path, config_path, stamp_path):
    config = settings(config_path)
    key = config.get("VITTIL_PROJECT_KEY") or ""
    server = (config.get("VITTIL_SERVER_URL") or "").rstrip("/")
    # a Vittil key; anything else (empty, an environment default the config tool left unread) is no key
    if not key.startswith(("vtl_", "ecr_")) or not server.startswith(("https://", "http://")):
        return False
    with open(elf_path, "rb") as f:
        elf = f.read()
    # the device reports the start of the ELF's SHA-256 (esp_app_desc), this many characters
    build_id = hashlib.sha256(elf).hexdigest()[:int(config.get("APP_RETRIEVE_LEN_ELF_SHA") or 9)]
    req = urllib.request.Request(
        server + "/api/firmware/" + build_id + "/elf",
        data=gzip.compress(elf, 6),
        method="PUT",
        headers={
            "Authorization": "Bearer " + key,
            "Content-Type": "application/octet-stream",
            "Content-Encoding": "gzip",
        },
    )
    context = None
    if server.startswith("https://"):
        try:
            import certifi  # some Pythons (macOS) have no CA certificates of their own
            context = ssl.create_default_context(cafile=certifi.where())
        except ImportError:
            context = ssl.create_default_context()
    with urllib.request.urlopen(req, timeout=TIMEOUT_S, context=context) as resp:
        answer = json.loads(resp.read())
    # the server names the build it stored; any other 2xx (a proxy's page) is not an upload
    if not isinstance(answer, dict) or answer.get("build_id") != build_id:
        return False
    with open(stamp_path, "w", encoding="utf-8") as f:
        f.write(build_id + "\n")
    print("vittil: ELF " + build_id + " uploaded")
    return True


def main(argv):
    try:
        done = upload(argv[1], argv[2], argv[3])
    except Exception:
        done = False
    if not done:
        # a missing stamp makes the build run this step again; an old one would not
        try:
            os.remove(argv[3])
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

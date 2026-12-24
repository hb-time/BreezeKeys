#!/usr/bin/env python3
"""Print the firmware version compiled into esp/platformio.ini (CI helper)."""
import re
import sys
from pathlib import Path

ini = Path(__file__).resolve().parents[2] / "esp" / "platformio.ini"
m = re.search(r'CONFIG_WH_FW_VERSION=\\"([^"\\]+)\\"', ini.read_text(encoding="utf-8"))
if not m:
    sys.exit("error: CONFIG_WH_FW_VERSION not found in esp/platformio.ini")
print(m.group(1))

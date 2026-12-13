"""The Python packages of the Home Assistant components the tests load (bluetooth, usb), in the
versions the installed Home Assistant pins, for pip:

    pip install pytest-homeassistant-custom-component
    pip install $(python tests/ha/ha_requirements.py) -c "$(python tests/ha/ha_requirements.py --constraints)"
"""
import json
import sys
from pathlib import Path

import homeassistant

HA = Path(homeassistant.__file__).parent
if sys.argv[1:] == ["--constraints"]:
    print(HA / "package_constraints.txt")
else:
    reqs = []
    for c in ("usb", "bluetooth", "bluetooth_adapters"):
        reqs += json.loads((HA / "components" / c / "manifest.json").read_text()).get("requirements", [])
    print(" ".join(sorted(set(reqs))))

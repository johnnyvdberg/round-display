"""Home Assistant tests for custom_components/round_knob (pytest-homeassistant-custom-component)."""
import sys
from pathlib import Path

from unittest.mock import patch

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))


@pytest.fixture(autouse=True)
def auto_enable_custom_integrations(enable_custom_integrations):
    yield


@pytest.fixture(autouse=True)
def no_bluetooth_stack():
    """The knob's Bluetooth is simulated: Home Assistant's own Bluetooth (a dependency, which
    opens sockets the tests may not) isn't set up."""
    with patch("homeassistant.loader.Integration.dependencies", []):
        yield

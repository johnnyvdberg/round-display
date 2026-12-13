"""Discovery, setup and options."""
from unittest.mock import patch

from homeassistant import config_entries
from homeassistant.data_entry_flow import FlowResultType
from homeassistant.components.bluetooth import BluetoothServiceInfoBleak
from bleak.backends.device import BLEDevice
from bleak.backends.scanner import AdvertisementData

from custom_components.round_knob.const import DOMAIN, SERVICE_UUID

ADDRESS = "AA:BB:CC:DD:EE:01"


def info(address=ADDRESS):
    dev = BLEDevice(address, "Knob", {"source": "11:22:33:44:55:66"})
    adv = AdvertisementData(local_name="Knob", manufacturer_data={}, service_data={}, service_uuids=[SERVICE_UUID],
                            tx_power=None, rssi=-60, platform_data=())
    return BluetoothServiceInfoBleak(name="Knob", address=address, rssi=-60, manufacturer_data={}, service_data={},
                                     service_uuids=[SERVICE_UUID], source="11:22:33:44:55:66", device=dev,
                                     advertisement=adv, connectable=True, time=0, tx_power=None)


async def test_bluetooth_discovery(hass):
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH},
                                                      data=info())
        assert r["type"] is FlowResultType.FORM and r["step_id"] == "confirm"
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {})
        assert r["step_id"] == "devices"
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {"targets": ["light.a"]})
        assert r["type"] is FlowResultType.CREATE_ENTRY
        assert r["result"].unique_id == ADDRESS
        assert r["options"]["targets"] == ["light.a"] and len(r["options"]["presets"]) == 3
        # the same knob again: already set up
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH},
                                                      data=info())
        assert r["type"] is FlowResultType.ABORT and r["reason"] == "already_configured"


async def test_user_step(hass):
    with patch("custom_components.round_knob.config_flow.async_discovered_service_info", return_value=[info()]), \
         patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
        assert r["step_id"] == "user"
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {"address": ADDRESS})
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {})
        assert r["type"] is FlowResultType.CREATE_ENTRY
    with patch("custom_components.round_knob.config_flow.async_discovered_service_info", return_value=[]):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
        assert r["type"] is FlowResultType.ABORT and r["reason"] == "no_devices_found"


async def test_options(hass):
    from pytest_homeassistant_custom_component.common import MockConfigEntry
    entry = MockConfigEntry(domain=DOMAIN, unique_id=ADDRESS, data={"address": ADDRESS}, title="Knob",
                            options={"targets": ["light.a"], "chargers": [{"entity": "sensor.old", "name": "Old", "spots": 2}]})
    entry.add_to_hass(hass)
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.options.async_init(entry.entry_id)
        assert r["type"] is FlowResultType.MENU
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "car"})
        assert r["step_id"] == "car"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "car_battery": "sensor.car_battery", "car_wish": "input_boolean.laadwens",
            "charger_1": "sensor.laadpaal_abtstraat_vrij", "charger_1_name": "Abtstraat", "charger_1_spots": 2,
            "charger_2_spots": 2})
        assert r["type"] is FlowResultType.MENU
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "energy"})
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"energy_grid": "sensor.grid",
                                                                             "grid_invert": True})
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "save"})
        assert r["type"] is FlowResultType.CREATE_ENTRY
    o = entry.options
    assert o["targets"] == ["light.a"]
    assert o["chargers"] == [{"entity": "sensor.laadpaal_abtstraat_vrij", "name": "Abtstraat", "spots": 2}]
    assert o["car_battery"] == "sensor.car_battery" and o["car_limit"] == ""
    assert o["energy_grid"] == "sensor.grid" and o["grid_invert"] is True
    assert "charger_1" not in o


async def test_user_step_knob_gone(hass):
    with patch("custom_components.round_knob.config_flow.async_discovered_service_info", return_value=[info()]):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
    with patch("custom_components.round_knob.config_flow.async_discovered_service_info", return_value=[]):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {"address": ADDRESS})
    assert r["type"] is FlowResultType.ABORT and r["reason"] == "no_devices_found"


async def test_options_clear_devices(hass):
    from pytest_homeassistant_custom_component.common import MockConfigEntry
    entry = MockConfigEntry(domain=DOMAIN, unique_id=ADDRESS, data={"address": ADDRESS}, title="Knob",
                            options={"targets": ["light.a"]})
    entry.add_to_hass(hass)
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.options.async_init(entry.entry_id)
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "devices"})
        r = await hass.config_entries.options.async_configure(r["flow_id"], {})    # emptied: left out
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "save"})
    assert entry.options["targets"] == []

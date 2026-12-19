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
        r = await hass.config_entries.options.async_configure(r["flow_id"], {})     # no car device
        assert r["step_id"] == "car_entities"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "car_battery": "sensor.car_battery", "car_wish": "input_boolean.laadwens", "openings": {}, "tyres": {},
            "chargers": {"charger_1": "sensor.laadpaal_abtstraat_vrij", "charger_1_name": "Abtstraat",
                         "charger_1_spots": 2, "charger_2_spots": 2}})
        assert r["type"] is FlowResultType.MENU
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "energy"})
        assert r["step_id"] == "energy"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "power": {"energy_grid": ["sensor.grid"], "energy_flip": ["sensor.grid"]}, "today": {}})
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": "save"})
        assert r["type"] is FlowResultType.CREATE_ENTRY
    o = entry.options
    assert o["targets"] == ["light.a"]
    assert o["chargers"] == [{"entity": "sensor.laadpaal_abtstraat_vrij", "name": "Abtstraat", "spots": 2}]
    assert o["car_battery"] == "sensor.car_battery" and o["car_limit"] == ""
    assert o["energy_grid"] == ["sensor.grid"] and o["energy_flip"] == ["sensor.grid"] and "grid_invert" not in o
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


# ------------------------------------------------------------------------- the helpers ----
def _fields(schema):
    """A form's fields, its sections' too."""
    for k, v in schema.schema.items():
        inner = getattr(v, "schema", None)
        if isinstance(getattr(inner, "schema", None), dict):
            yield from _fields(inner)
        yield k, v


def _suggested(r, key):
    for k, _ in _fields(r["data_schema"]):
        if str(k) == key:
            return (k.description or {}).get("suggested_value")
    raise KeyError(key)


def _house(hass):
    """Areas, devices and Hue scenes: a living room, a bedroom, a study; a car."""
    from homeassistant.helpers import area_registry as ar, device_registry as dr, entity_registry as er
    from pytest_homeassistant_custom_component.common import MockConfigEntry
    areas, devs, ents = ar.async_get(hass), dr.async_get(hass), er.async_get(hass)
    other = MockConfigEntry(domain="hue")
    other.add_to_hass(hass)
    living = areas.async_create("Living Room", aliases={"Woonkamer"})
    bedroom = areas.async_create("Bedroom")
    study = areas.async_create("Study")

    def add(domain, uid, area=None, device=None, name=None, **kw):
        e = ents.async_get_or_create(domain, "hue", uid, config_entry=other, device_id=device,
                                     original_name=name or uid, **kw)
        if area:
            ents.async_update_entity(e.entity_id, area_id=area.id)
        return e.entity_id

    lamp = add("light", "lamp", living)
    left = add("cover", "living_curtain", living)
    bed = add("cover", "bedroom_curtain", bedroom)
    desk = add("cover", "study_curtain", study)
    add("sensor", "lamp_power", living)                 # not something the knob controls
    hidden = add("light", "hidden_lamp", living)
    ents.async_update_entity(hidden, hidden_by=er.RegistryEntryHider.USER)
    relax = add("scene", "relax")                       # a Hue scene: no area, its Hue room's name
    hass.states.async_set(relax, "2025-01-01", {"group_name": "woonkamer", "group_type": "room"})
    hass.states.async_set("scene.bedroom_night", "x", {"group_name": "Bedroom"})
    car = devs.async_get_or_create(config_entry_id=other.entry_id, identifiers={("hue", "car")}, name="Model Y")
    for uid, dc, tk, unit, dom in [("battery_level", "battery", "battery_level", "%", "sensor"),
                                   ("charge_limit", "battery", "charge_limit_soc", "%", "number"),
                                   ("battery_range", "distance", "battery_range", "km", "sensor"),
                                   ("charge_cable", "connectivity", "conn_charge_cable", None, "binary_sensor"),
                                   ("trunk", None, "rt", None, "cover"), ("frunk", None, "ft", None, "cover"),
                                   ("tire_pressure_front_left", "pressure", "tpms_fl", "bar", "sensor"),
                                   ("lock", None, "locked", None, "lock")]:
        add(dom, f"model_y_{uid}", device=car.id, name=uid.replace("_", " ").capitalize(),
            original_device_class=dc, translation_key=tk, unit_of_measurement=unit)
    hass.states.async_set("input_boolean.laadwens", "off", {"friendly_name": "Laadwens"})
    return {"living": living, "bedroom": bedroom, "study": study, "lamp": lamp, "left": left, "bed": bed,
            "desk": desk, "relax": relax, "car": car.id}


async def _options(hass, options):
    from pytest_homeassistant_custom_component.common import MockConfigEntry
    entry = MockConfigEntry(domain=DOMAIN, unique_id=ADDRESS, data={"address": ADDRESS}, title="Knob", options=options)
    entry.add_to_hass(hass)
    r = await hass.config_entries.options.async_init(entry.entry_id)
    return entry, r


async def _go(hass, r, step, data=None):
    r = await hass.config_entries.options.async_configure(r["flow_id"], {"next_step_id": step})
    return r


# --------------------------------------------------------------------------- the rooms ----
async def test_room_with_hue_scenes(hass):
    h = _house(hass)
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        entry, r = await _options(hass, {"targets": [h["bed"]]})
        r = await _go(hass, r, "room")
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"area": h["living"].id})
        assert r["step_id"] == "room_devices"
        found = _suggested(r, "targets")
        assert found == [h["lamp"], h["left"], h["relax"]], found     # lights, curtains, then the Hue scene
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"targets": found})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["targets"] == [h["bed"], h["lamp"], h["left"], h["relax"]]
    assert o["rooms"] == {h["relax"]: "Living Room"}, "the Hue scene (room Woonkamer, the area's alias) joins"


async def test_first_setup_by_area(hass):
    h = _house(hass)
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH},
                                                      data=info())
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {})
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {"areas": [h["living"].id, h["bedroom"].id]})
    o = r["options"]
    assert o["targets"] == [h["lamp"], h["left"], h["relax"], h["bed"], "scene.bedroom_night"]
    assert o["car_device"] == h["car"] and o["car_limit"].startswith("number."), "a plain car is filled in"
    assert o["car_wish"] == "input_boolean.laadwens"


# ------------------------------------------------------------------------ curtain groups ----
async def test_curtain_group_across_areas(hass):
    """Three curtains in three areas: one group, in the living room; then each its own in-between."""
    h = _house(hass)
    for c in ("left", "bed", "desk"):
        hass.states.async_set(h[c], "open", {"friendly_name": c.capitalize()})
    presets = [{"name": "Open", "position": 100}, {"name": "Default", "position": 60}, {"name": "Closed", "position": 0}]
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        entry, r = await _options(hass, {"targets": [h["lamp"], h["left"], h["bed"]], "presets": presets})
        r = await _go(hass, r, "curtains")
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"group": "Living Room"})
        assert r["step_id"] == "curtain_group" and _suggested(r, "covers") == [h["left"]]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "name": "Living Room", "covers": [h["left"], h["bed"], h["desk"]]})
        assert r["type"] is FlowResultType.MENU, "the group alone: positions are the presets' own step"
        assert "Living Room (4)" in r["description_placeholders"]["rooms"]
        r = await _go(hass, r, "presets")
        assert _suggested(r, "preset_2") == "Default" and _suggested(r, "preset_2_position") == 60
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "preset_1": "Open", "preset_1_position": 100, "preset_2": "Default", "preset_2_position": 60,
            "preset_3": "Closed", "preset_3_position": 0, "preset_4": "Half", "preset_4_position": 50})
        assert r["step_id"] == "curtain_positions"
        assert _suggested(r, "Default · Bed") is None, "empty: the preset's own"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "Default · Left": 45, "Default · Bed": 70, "Half · Desk": 50})
        assert r["type"] is FlowResultType.MENU
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["targets"] == [h["lamp"], h["left"], h["bed"], h["desk"]]
    assert o["rooms"] == {h["bed"]: "Living Room", h["desk"]: "Living Room"}
    assert o["presets"][0]["position"] == 100 and o["presets"][2]["position"] == 0
    assert o["presets"][1]["position"] == {"default": 60, h["left"]: 45, h["bed"]: 70}
    assert o["presets"][3] == {"name": "Half", "position": 50}, "the same as the preset: no entry of its own"

    # renamed and one taken away: its own position goes with it
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        r = await hass.config_entries.options.async_init(entry.entry_id)
        r = await _go(hass, r, "curtains")
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"group": "Living Room"})
        assert _suggested(r, "covers") == [h["left"], h["bed"], h["desk"]]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "name": "Curtains", "covers": [h["left"], h["desk"]]})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["targets"] == [h["lamp"], h["left"], h["desk"]]
    assert o["rooms"] == {h["left"]: "Curtains", h["desk"]: "Curtains"}
    assert o["presets"][1]["position"] == {"default": 60, h["left"]: 45}


async def test_new_curtain_group_and_presets(hass):
    """No group yet: straight to picking curtains; a preset taken out, one that leaves them be."""
    h = _house(hass)
    presets = [{"name": "Open", "position": 100}, {"name": "Default", "position": {"default": 60, h["bed"]: 30}},
               {"name": "Closed", "position": 0}]
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        entry, r = await _options(hass, {"targets": [h["lamp"]], "presets": presets})
        r = await _go(hass, r, "curtains")
        assert r["step_id"] == "curtain_group"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"covers": [h["bed"], h["desk"]]})
        assert r["type"] is FlowResultType.MENU
        assert "Bedroom (2)" in r["description_placeholders"]["rooms"], "unnamed: the first curtain's area"
        r = await _go(hass, r, "presets")
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "preset_1": "Open", "preset_1_position": 100, "preset_2": "Evening", "preset_2_position": 40,
            "preset_3": "", "preset_3_position": 0, "preset_4": "Leave"})
        assert _suggested(r, "Evening · " + h["bed"]) == 30, "a curtain's own position kept, renamed or not"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"Evening · " + h["bed"]: 30})
        r = await _go(hass, r, "save")
    assert entry.options["presets"] == [{"name": "Open", "position": 100},
                                        {"name": "Evening", "position": {"default": 40, h["bed"]: 30}},
                                        {"name": "Leave", "position": "-"}]


# ------------------------------------------------------------------------- car, energy ----
async def test_car_suggested(hass):
    h = _house(hass)
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        entry, r = await _options(hass, {"targets": []})
        r = await _go(hass, r, "car")
        assert _suggested(r, "car_device") == h["car"]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"car_device": h["car"]})
        assert r["step_id"] == "car_entities"
        assert _suggested(r, "car_battery").endswith("model_y_battery_level")
        assert _suggested(r, "car_limit").startswith("number.")
        assert _suggested(r, "car_plugged").endswith("model_y_charge_cable")
        assert _suggested(r, "car_frunk").endswith("model_y_frunk")
        assert _suggested(r, "car_tyre_fl").endswith("front_left")
        assert _suggested(r, "car_wish") == "input_boolean.laadwens"


async def test_energy_from_dashboard(hass):
    prefs = {"energy_sources": [
        {"type": "grid", "flow_from": [{"stat_energy_from": "sensor.in"}], "flow_to": [],
         "power": [{"stat_rate": "sensor.net", "power_config": {"stat_rate_inverted": "sensor.net"}}]},
        {"type": "solar", "stat_energy_from": "sensor.pv", "stat_rate": "sensor.pv_w"}]}
    with patch("custom_components.round_knob.async_setup_entry", return_value=True), \
         patch("custom_components.round_knob.config_flow.async_prefs", return_value=prefs):
        entry, r = await _options(hass, {"targets": []})
        r = await _go(hass, r, "energy")
        assert _suggested(r, "energy_grid") == ["sensor.net"] and _suggested(r, "energy_solar") == ["sensor.pv_w"]
        assert _suggested(r, "energy_flip") == ["sensor.net"] and _suggested(r, "meter_in") == ["sensor.in"]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "power": {"energy_grid": ["sensor.net"], "energy_solar": ["sensor.pv_w"], "energy_flip": ["sensor.net"]},
            "today": {"meter_in": ["sensor.in"]}})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["energy_grid"] == ["sensor.net"] and o["meter_in"] == ["sensor.in"] and o["meter_solar"] == []


async def test_energy_from_before(hass):
    """Set up before: an invert switch, today's totals as a sensor or from the dashboard."""
    prefs = {"energy_sources": [{"type": "gas", "stat_energy_from": "sensor.gas"}]}
    with patch("custom_components.round_knob.async_setup_entry", return_value=True), \
         patch("custom_components.round_knob.config_flow.async_prefs", return_value=prefs):
        entry, r = await _options(hass, {"targets": [], "energy_grid": "sensor.net", "grid_invert": True,
                                         "energy_day_in": "sensor.in_today", "energy_gas_avg": "sensor.gas_month",
                                         "energy_dashboard": True})
        r = await _go(hass, r, "energy")
        assert _suggested(r, "energy_grid") == ["sensor.net"] and _suggested(r, "energy_flip") == ["sensor.net"]
        assert _suggested(r, "meter_in") == ["sensor.in_today"] and _suggested(r, "meter_gas") == ["sensor.gas"]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "power": {"energy_grid": ["sensor.net"], "energy_flip": ["sensor.net"]},
            "today": {"meter_in": ["sensor.in_today"], "meter_gas": ["sensor.gas"]}})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["meter_gas"] == ["sensor.gas"] and o["energy_flip"] == ["sensor.net"]
    for old in ("grid_invert", "energy_day_in", "energy_gas_avg", "energy_dashboard"):
        assert old not in o, old


def _solaredge(hass):
    """An inverter with its meter and battery, as SolarEdge Modbus Multi registers them."""
    from homeassistant.helpers import device_registry as dr, entity_registry as er
    from pytest_homeassistant_custom_component.common import MockConfigEntry
    se = MockConfigEntry(domain="solaredge_modbus_multi")
    se.add_to_hass(hass)
    devs, ents = dr.async_get(hass), er.async_get(hass)
    out = {}
    for dev, hw, rows in [("Solaredge I1", None, [("ac_power", "AC Power"), ("dc_power", "DC Power"),
                                                   ("ac_energy_kwh", "AC Energy")]),
                          ("Solaredge I1 M1", "Export+Import", [("M1_ac_power", "AC Power"),
                                                                ("M1_imported_kwh", "AC Energy Imported"),
                                                                ("M1_exported_kwh", "AC Energy Exported")]),
                          ("Solaredge I1 B1", None, [("B1_dc_power", "DC Power")])]:
        d = devs.async_get_or_create(config_entry_id=se.entry_id, identifiers={("solaredge_modbus_multi", dev)},
                                     name=dev, hw_version=hw)
        for uid, name in rows:
            e = ents.async_get_or_create("sensor", "solaredge_modbus_multi", f"SE5K_7E1_{uid}", config_entry=se,
                                         device_id=d.id, has_entity_name=True, original_name=name,
                                         suggested_object_id=f"{dev} {name}".lower().replace(" ", "_"))
            out[uid] = e.entity_id
    return out


async def test_energy_from_solaredge(hass):
    se = _solaredge(hass)
    assert se["M1_ac_power"] == "sensor.solaredge_i1_m1_ac_power"
    prefs = {"energy_sources": [{"type": "grid", "flow_from": [{"stat_energy_from": "sensor.p1_in"}], "flow_to": [],
                                 "stat_rate": "sensor.p1"}, {"type": "gas", "stat_energy_from": "sensor.gas"}]}
    with patch("custom_components.round_knob.async_setup_entry", return_value=True), \
         patch("custom_components.round_knob.config_flow.async_prefs", return_value=prefs):
        entry, r = await _options(hass, {"targets": [], "energy_grid": "sensor.p1"})
        r = await _go(hass, r, "energy")
        assert _suggested(r, "energy_grid") == ["sensor.p1"], "set already: kept until filled in"
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"fill": "found", "power": {}, "today": {}})
        assert r["step_id"] == "energy"
        assert _suggested(r, "energy_grid") == [se["M1_ac_power"]]
        assert _suggested(r, "energy_solar") == [se["dc_power"], se["B1_dc_power"]]
        assert _suggested(r, "energy_battery") == [se["B1_dc_power"]]
        assert set(_suggested(r, "energy_flip")) == {se["M1_ac_power"], se["B1_dc_power"]}
        assert _suggested(r, "meter_in") == [se["M1_imported_kwh"]] and _suggested(r, "meter_gas") == ["sensor.gas"]
        r = await hass.config_entries.options.async_configure(r["flow_id"], {
            "power": {k: _suggested(r, k) for k in ("energy_grid", "energy_solar", "energy_battery", "energy_flip")},
            "today": {k: _suggested(r, k) for k in ("meter_in", "meter_out", "meter_solar", "meter_gas")}})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["energy_grid"] == [se["M1_ac_power"]] and o["meter_solar"] == [se["ac_energy_kwh"]]


async def test_first_guess_solaredge(hass):
    from custom_components.round_knob.config_flow import _first_guesses
    se = _solaredge(hass)
    with patch("custom_components.round_knob.config_flow.async_prefs", return_value=None):
        g = await _first_guesses(hass)
    assert g["energy_grid"] == [se["M1_ac_power"]] and g["energy_battery"] == [se["B1_dc_power"]]


async def test_scene_order(hass):
    h = _house(hass)
    scenes = ["scene.a", "scene.b", "scene.c"]
    for e in scenes:
        hass.states.async_set(e, "x", {"friendly_name": e[-1].upper(), "group_name": "Woonkamer"})
    targets = [h["lamp"], scenes[0], h["left"], scenes[1], scenes[2], h["bed"]]
    rooms = {e: "Living Room" for e in scenes}
    with patch("custom_components.round_knob.async_setup_entry", return_value=True):
        entry, r = await _options(hass, {"targets": targets, "rooms": rooms})
        r = await _go(hass, r, "scenes")
        assert r["step_id"] == "scenes"
        key = next(k for k in r["data_schema"].schema if str(k) == "Living Room")
        assert key.default() == scenes
        r = await hass.config_entries.options.async_configure(r["flow_id"], {"Living Room": ["scene.c", "scene.a"]})
        r = await _go(hass, r, "save")
    o = entry.options
    assert o["targets"] == [h["lamp"], "scene.c", h["left"], "scene.a", h["bed"]], "new order, same places; b gone"
    assert o["rooms"] == {"scene.a": "Living Room", "scene.c": "Living Room"}

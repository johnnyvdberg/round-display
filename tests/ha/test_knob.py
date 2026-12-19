"""A setup with a fake knob: what it is sent, what its messages do, and the cards and entities."""
import asyncio
from unittest.mock import MagicMock, patch

import pytest
from bleak.backends.device import BLEDevice
from pytest_homeassistant_custom_component.common import MockConfigEntry, async_capture_events, async_mock_service

from homeassistant.helpers import issue_registry as ir

from custom_components.round_knob.const import COMMAND_UUID, DOMAIN, STATE_UUID
from custom_components.round_knob.diagnostics import async_get_config_entry_diagnostics

ADDRESS = "AA:BB:CC:DD:EE:01"
PROXY = "11:22:33:44:55:66"


class FakeClient:
    def __init__(self, on_disconnect):
        self.on_disconnect = on_disconnect
        self.notify = None
        self.writes = []
        self.is_connected = True
        self.fail = False
        self.early = EARLY[:]                # said as the subscription lands, before start_notify returns

    async def start_notify(self, uuid, cb):
        assert uuid == COMMAND_UUID
        self.notify = cb
        for text in self.early:
            self.say(text)
        await asyncio.sleep(0.05)

    async def write_gatt_char(self, uuid, data, response=True):
        assert uuid == STATE_UUID and response is False
        if self.fail:
            raise TimeoutError("busy proxy")
        self.writes.append(bytes(data).decode())

    async def disconnect(self):
        if self.is_connected:
            self.is_connected = False
            self.on_disconnect(self)

    def say(self, text):
        self.notify(None, bytearray(text.encode()))

    def lines(self):
        out = [l for w in self.writes for l in w.split("\n")]
        self.writes.clear()
        return out


EARLY = []


@pytest.fixture
def ble():
    clients = []

    async def connect(cls, device, name, disconnected_callback=None, **kw):
        c = FakeClient(disconnected_callback)
        clients.append(c)
        return c

    bt = MagicMock()
    bt.async_ble_device_from_address.return_value = BLEDevice(ADDRESS, "Knob", {"source": PROXY})
    bt.async_last_service_info.return_value = MagicMock(source=PROXY)
    bt.async_scanner_by_source.return_value = MagicMock(name="scanner")
    bt.async_scanner_by_source.return_value.name = "Hallway proxy"
    with patch("custom_components.round_knob.knob.establish_connection", side_effect=connect), \
         patch("custom_components.round_knob.knob.bluetooth", bt), \
         patch("custom_components.round_knob.bluetooth", bt), \
         patch("custom_components.round_knob.knob.BACKOFF", (0.01,)), \
         patch("custom_components.round_knob.knob.COALESCE", 0.01):
        yield clients


OPTIONS = {
    "targets": ["light.ceiling", "cover.left"],
    "presets": [{"name": "Open", "position": 100}],
    "car_battery": "sensor.car_battery", "car_wish": "input_boolean.laadwens",
    "chargers": [{"entity": "sensor.abtstraat", "name": "Abtstraat", "spots": 2}],
}


async def settle(hass, t=0.05):
    for _ in range(3):
        await asyncio.sleep(t)
        await hass.async_block_till_done()


async def setup(hass, ble):
    hass.states.async_set("light.ceiling", "on", {"brightness": 128, "friendly_name": "Ceiling"})
    hass.states.async_set("cover.left", "open", {"current_position": 60, "friendly_name": "Left"})
    hass.states.async_set("sensor.car_battery", "64", {"unit_of_measurement": "%"})
    hass.states.async_set("input_boolean.laadwens", "off")
    hass.states.async_set("sensor.abtstraat", "1")
    entry = MockConfigEntry(domain=DOMAIN, unique_id=ADDRESS, data={"address": ADDRESS}, title="Knob", options=OPTIONS)
    entry.add_to_hass(hass)
    assert await hass.config_entries.async_setup(entry.entry_id)
    await settle(hass)
    assert ble, "connected"
    return entry, ble[-1]


def ent(hass, domain, key):
    from homeassistant.helpers import entity_registry as er
    return er.async_get(hass).async_get_entity_id(domain, DOMAIN, f"{ADDRESS}_{key}")


async def test_sync_and_changes(hass, ble):
    entry, c = await setup(hass, ble)
    assert hass.states.get(ent(hass, "binary_sensor", "connected")).state == "on"
    assert hass.states.get(ent(hass, "sensor", "proxy")).state == "Hallway proxy"
    c.say("hello v1.3.0 2")
    c.say("sync")
    await settle(hass)
    lines = c.lines()
    assert lines[:2] == ["V 2", "L 2"] and "S 0 50" in lines and "K battery 64" in lines and "J 0 1 2 Abtstraat" in lines
    assert all(len(w.encode()) <= 240 for w in c.writes)
    # a change: only what it altered, several changes of a moment in one write
    hass.states.async_set("light.ceiling", "on", {"brightness": 255, "friendly_name": "Ceiling"})
    hass.states.async_set("cover.left", "open", {"current_position": 80, "friendly_name": "Left"})
    await settle(hass)
    assert c.writes == ["S 0 100\nS 1 80"]
    c.writes.clear()
    hass.states.async_set("sensor.car_battery", "65", {"unit_of_measurement": "%"})
    await settle(hass)
    assert c.writes == [], "the car waits for the knob to ask"
    c.say("car")
    await settle(hass)
    assert c.lines() == ["K battery 65", "K wish 0", "J 0 1 2 Abtstraat"]
    dev = next(iter(__import__("homeassistant.helpers.device_registry", fromlist=["x"]).async_get(hass).devices.values()))
    assert dev.sw_version == "v1.3.0"


async def test_sleep_holds_changes(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("sync")
    await settle(hass)
    c.lines()
    c.say("sleep")
    await settle(hass)
    assert hass.states.get(ent(hass, "binary_sensor", "screen")).state == "off"
    for b in (10, 60, 200):
        hass.states.async_set("light.ceiling", "on", {"brightness": b, "friendly_name": "Ceiling"})
        await settle(hass)
    assert c.writes == []
    c.say("wake")
    await settle(hass)
    assert c.lines() == ["S 0 78"]


async def test_set_wish_and_events(hass, ble):
    entry, c = await setup(hass, ble)
    calls = async_mock_service(hass, "light", "turn_on")
    on = async_mock_service(hass, "homeassistant", "turn_on")
    c.say("set 0 42")
    await settle(hass)
    assert calls[0].data["brightness_pct"] == 42 and calls[0].data["entity_id"] == ["light.ceiling"]
    assert hass.states.get(ent(hass, "event", "knob")).attributes["event_type"] == "turned"
    c.say("wish 1")
    await settle(hass)
    assert on[0].data["entity_id"] == ["input_boolean.laadwens"]
    assert hass.states.get(ent(hass, "event", "knob")).attributes["event_type"] == "wish_on"
    c.say("bat 57 1 1")
    await settle(hass)
    assert hass.states.get(ent(hass, "sensor", "battery")).state == "57"
    assert hass.states.get(ent(hass, "binary_sensor", "charging")).state == "on"


async def test_message_find_update(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("hello v1.0.0 2")
    await hass.services.async_call("notify", "send_message", {"entity_id": ent(hass, "notify", "message"),
                                                              "message": "Washer\ndone"}, blocking=True)
    await hass.services.async_call("button", "press", {"entity_id": ent(hass, "button", "find")}, blocking=True)
    await settle(hass)
    assert c.lines() == ["M Washer done", "F"]
    upd = hass.data["entity_components"]["update"].get_entity(ent(hass, "update", "firmware"))
    upd._latest = "v1.2.0"
    upd.async_write_ha_state()
    assert hass.states.get(upd.entity_id).state == "on"
    await hass.services.async_call("update", "install", {"entity_id": upd.entity_id}, blocking=True)
    await settle(hass)
    assert c.lines() == ["U"]
    await hass.services.async_call("button", "press", {"entity_id": ent(hass, "button", "resync")}, blocking=True)
    await settle(hass)
    assert c.lines()[:2] == ["V 2", "L 2"]


async def test_protocol_mismatch_card(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("hello v9.0.0 3")
    await settle(hass)
    assert ir.async_get(hass).async_get_issue(DOMAIN, f"protocol_{entry.entry_id}")
    c.say("hello v1.0.0 2")
    await settle(hass)
    assert not ir.async_get(hass).async_get_issue(DOMAIN, f"protocol_{entry.entry_id}")


async def test_refused_and_reconnect(hass, ble):
    entry, c = await setup(hass, ble)
    await c.disconnect()                     # hung up before a word: refused
    await settle(hass)
    issue = f"refused_{entry.entry_id}_112233445566"
    assert ir.async_get(hass).async_get_issue(DOMAIN, issue)
    assert len(ble) >= 2, "tries again"
    c2 = ble[-1]
    c2.say("hello v1.0.0 2")
    await settle(hass)
    assert not ir.async_get(hass).async_get_issue(DOMAIN, issue), "it talks through the proxy now"
    diag = await async_get_config_entry_diagnostics(hass, entry)
    assert [h["what"] for h in diag["connection_history"]][:3] == ["connected", "refused", "connected"]


async def test_old_setup_card(hass, ble):
    import voluptuous as vol
    hass.services.async_register("esphome", "hall_proxy_knob_send", lambda call: None,
                                 schema=vol.Schema({vol.Required("msg"): str}))
    entry, c = await setup(hass, ble)
    hass.bus.async_fire("homeassistant_started")
    await settle(hass)
    issue = ir.async_get(hass).async_get_issue(DOMAIN, f"old_setup_{entry.entry_id}")
    assert issue and "esphome.hall_proxy_knob_send" in issue.translation_placeholders["actions"]


async def test_unload(hass, ble):
    entry, c = await setup(hass, ble)
    assert await hass.config_entries.async_unload(entry.entry_id)
    await hass.async_block_till_done()
    assert not c.is_connected


async def test_sync_before_subscribed(hass, ble):
    EARLY[:] = ["hello v1.0.0 2", "sync"]
    try:
        entry, c = await setup(hass, ble)
    finally:
        EARLY.clear()
    lines = c.lines()
    assert lines[:2] == ["V 2", "L 2"], "a sync asked while subscribing is answered"


async def test_write_failure_reconnects(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("hello v1.0.0 2")
    c.say("sync")
    await settle(hass)
    c.say("sleep")
    await settle(hass)
    c.fail = True
    knob = entry.runtime_data
    knob.message("hi")
    await settle(hass)
    assert not c.is_connected, "hung up after a failed write"
    assert len(ble) >= 2 and ble[-1].is_connected, "and connected again"
    diag = await async_get_config_entry_diagnostics(hass, entry)
    assert "write failed" in [h["what"] for h in diag["connection_history"]]


async def test_options_on_the_fly(hass, ble):
    """New options: no reload, no reconnect; the knob gets a fresh sync, new devices are followed."""
    entry, c = await setup(hass, ble)
    c.say("sync")
    await settle(hass)
    c.lines()
    hass.states.async_set("light.desk", "on", {"brightness": 255, "friendly_name": "Desk"})
    hass.config_entries.async_update_entry(entry, options={**OPTIONS, "targets": ["light.ceiling", "light.desk"],
                                                           "rooms": {"light.desk": "Study"}})
    await settle(hass)
    lines = c.lines()
    assert lines[:2] == ["V 2", "L 2"] and "R 1 light Study" in lines
    assert len(ble) == 1 and c.is_connected, "the same connection"
    hass.states.async_set("light.desk", "on", {"brightness": 128, "friendly_name": "Desk"})
    await settle(hass)
    assert c.lines() == ["S 1 50"], "the new device is followed"


async def test_area_renamed_resyncs(hass, ble):
    from homeassistant.helpers import area_registry as ar, entity_registry as er
    reg = er.async_get(hass)
    e = reg.async_get_or_create("light", "test", "ceiling", suggested_object_id="ceiling")
    area = ar.async_get(hass).async_create("Hall")
    reg.async_update_entity(e.entity_id, area_id=area.id)
    entry, c = await setup(hass, ble)
    c.say("sync")
    await settle(hass)
    assert "R 0 light Hall" in c.lines()
    with patch("custom_components.round_knob.knob.REGISTRY_SETTLE", 0.01):
        ar.async_get(hass).async_update(area.id, name="Kitchen")
        await settle(hass, 0.1)
    assert "R 0 light Kitchen" in c.lines()


async def test_dashboard_today(hass, ble):
    async def today(hass_, meters):
        assert meters == {"day_in": ["sensor.in"]}
        return {"day_in": ("3.5", "kWh")}
    prefs = {"energy_sources": [{"type": "grid", "flow_from": [{"stat_energy_from": "sensor.in"}], "flow_to": []}]}
    with patch("custom_components.round_knob.knob.async_prefs", return_value=prefs), \
         patch("custom_components.round_knob.knob.async_today", side_effect=today):
        entry, c = await setup(hass, ble)
        hass.states.async_set("sensor.grid", "500", {"unit_of_measurement": "W"})
        hass.config_entries.async_update_entry(entry, options={**OPTIONS, "energy_dashboard": True,
                                                               "energy_grid": "sensor.grid"})
        await settle(hass)
        c.lines()
        c.say("energy")
        await settle(hass)
        assert c.lines() == ["E grid 500", "E day_in 3.5"], "set up before the meters: today's totals all the same"


async def test_advertisement_ends_the_wait(hass, ble):
    """Back from a restart: the knob's first advertisement brings the next attempt forward."""
    with patch("custom_components.round_knob.knob.BACKOFF", (5,)):
        entry, c = await setup(hass, ble)
        c.say("hello v1.0.0 2")              # it talked: a disconnect, not a refusal
        await settle(hass)
        await c.disconnect()
        await settle(hass, 0.5)              # 1.5 s: past a fifth of the 5 s, nothing heard yet
        assert len(ble) == 1, "no advertisement: still waiting"
        entry.runtime_data._advertised(MagicMock(rssi=-60, source=PROXY), None)
        await settle(hass)
        assert len(ble) == 2 and ble[-1].is_connected, "advertising again: connected at once"


async def test_refusal_keeps_the_backoff(hass, ble):
    """Refused: an advertisement doesn't bring the next try forward (it would only hang up again)."""
    with patch("custom_components.round_knob.knob.BACKOFF", (3,)):
        entry, c = await setup(hass, ble)
        await c.disconnect()                 # before a word: refused
        await settle(hass, 0.3)              # 0.9 s: past a fifth of the 3 s
        entry.runtime_data._advertised(MagicMock(rssi=-60, source=PROXY), None)
        await settle(hass)
        assert len(ble) == 1, "still waiting out the backoff"


async def test_restart_noticed_by_advertising(hass, ble):
    """The knob restarted: it advertises while the link still looks up. Hang up and reconnect."""
    with patch("custom_components.round_knob.knob.GONE_AFTER", 0.1):
        entry, c = await setup(hass, ble)
        c.say("hello v1.0.0 2")
        await settle(hass)
        entry.runtime_data._advertised(MagicMock(rssi=-60, source=PROXY), None)
        await settle(hass)
        assert not c.is_connected, "the dead link hung up"
        assert len(ble) == 2 and ble[-1].is_connected, "connected again at once"
        diag = await async_get_config_entry_diagnostics(hass, entry)
        assert "gone" in [h["what"] for h in diag["connection_history"]]


async def test_advertising_right_after_connecting_is_ignored(hass, ble):
    """An advertisement still on its way as the connection lands is no sign of a restart."""
    entry, c = await setup(hass, ble)
    entry.runtime_data._advertised(MagicMock(rssi=-60, source=PROXY), None)
    await settle(hass)
    assert c.is_connected and len(ble) == 1


async def test_charger_change_pushed(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("hello v1.0.0 2")
    c.say("sync")
    await settle(hass)
    c.lines()
    hass.states.async_set("sensor.abtstraat", "0")
    await settle(hass)
    assert c.lines() == ["J 0 0 2 Abtstraat"], "a charger's change goes out by itself"


async def test_restarted_event(hass, ble):
    entry, c = await setup(hass, ble)
    c.say("hello v1.0.0 2 aaaa0001 power")
    await settle(hass)
    c.say("hello v1.0.0 2 aaaa0002 crash")
    await settle(hass)
    st = hass.states.get(ent(hass, "event", "knob"))
    assert st.attributes["event_type"] == "restarted" and st.attributes["reason"] == "crash"
    assert st.attributes["planned"] is False
    diag = await async_get_config_entry_diagnostics(hass, entry)
    assert diag["knob"]["last_reset"] == "crash"
    assert {"at": diag["connection_history"][-1]["at"], "what": "restarted", "detail": "crash"} in diag["connection_history"]

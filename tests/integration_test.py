"""The integration's protocol (custom_components/round_knob/protocol.py) against the blueprint.

    python3 tests/integration_test.py        (needs PyYAML and Jinja2, like blueprint_test.py)

The knob mustn't tell the two apart: for the same states, the integration sends the same lines as
the blueprint. Then what only the integration does: sending only what changed, holding changes
while the knob's screen is off, and what the knob's own messages do.
"""
import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import blueprint_test as bt  # noqa: E402

spec = importlib.util.spec_from_file_location("protocol", ROOT / "custom_components/round_knob/protocol.py")
P = importlib.util.module_from_spec(spec)
sys.modules["protocol"] = P
spec.loader.exec_module(P)

spec = importlib.util.spec_from_file_location("suggest", ROOT / "custom_components/round_knob/suggest.py")
S = importlib.util.module_from_spec(spec)
sys.modules["suggest"] = S
spec.loader.exec_module(S)

check = bt.check


class World:
    def state(self, e):
        s = bt.DB.get(e)
        return (s.state, s.attributes) if s else None

    def area(self, e):
        return bt.AREA.get(e)

    def home(self):
        z = bt.DB.get("zone.home")
        if not z:
            return None
        lat, lon = z.attributes.get("latitude"), z.attributes.get("longitude")
        return (lat, lon) if isinstance(lat, (int, float)) and isinstance(lon, (int, float)) else None

    def day_of_month(self):
        return bt.T0.day


def config():
    o = {"targets": bt.TARGETS, "presets": bt.BASE["presets"], "car_state": "sensor.car_state",
         "chargers": bt.CHARGERS}
    o.update({f"energy_{k}": v for k, v in bt.ENERGY.items()})
    o.update({f"car_{k}": v for k, v in bt.CAR.items()})
    return P.Config.from_options(o)


CLOCK = [1000.0]


def session():
    return P.Session(config(), World(), lambda: CLOCK[0])


def blueprint(payload):
    return bt.lines_of(bt.run({"id": "command", "event": {"data": {"payload": payload}}}))


def first_pass(payload):
    """The blueprint's sync without its second pass (nothing changed meanwhile: it sends nothing)."""
    return blueprint(payload)


def test_parity():
    bt.reset()
    s = session()
    for verb in ["sync", "energy", "car"]:
        mine = s.handle(verb).lines
        theirs = first_pass(verb)
        check(mine == theirs, f"{verb}: the blueprint's lines" + ("" if mine == theirs else
              f"\n  mine:   {mine}\n  theirs: {theirs}"))
    # odd states: unavailable, missing attributes, a number, kW and mi
    bt.put("light.living_room_ceiling", "unavailable", {"friendly_name": "Ceiling"})
    bt.put("climate.thermostat", "off", {"friendly_name": "Thermostat"})
    bt.put("sensor.grid", "1.25", {"unit_of_measurement": "kW"})
    bt.put("sensor.car_range", "unknown", {})
    bt.put("sensor.laadpaal_jan_vrij", "0", {"friendly_name": "Jan"})
    bt.put("binary_sensor.car_locked", "off", {"device_class": "lock"})   # TeslaMate, locked: off
    for verb in ["sync", "energy", "car"]:
        mine, theirs = s.handle(verb).lines, first_pass(verb)
        check(mine == theirs, f"{verb} with odd states: the blueprint's lines" + ("" if mine == theirs else
              f"\n  mine:   {mine}\n  theirs: {theirs}"))


def test_lock_states():
    v = P.car_value
    check(v("locked", "off", "", "lock") == "1", "a lock-class binary sensor off (Home Assistant: Locked): locked")
    check(v("locked", "on", "", "lock") == "0", "a lock-class binary sensor on (Unlocked): unlocked")
    check(v("locked", "on", "") == "1" and v("locked", "off", "") == "0", "a plain binary sensor: on is locked")
    check(v("locked", "locked", "") == "1" and v("locked", "unlocked", "") == "0", "a lock entity")
    check(v("locked", "unavailable", "", "lock") == "-", "unavailable: no lock shown")


def test_packing():
    lines = ["x" * 100, "y" * 100, "z" * 100, "é" * 80]
    w = P.pack(lines)
    check(all(len(x.encode()) <= 240 for x in w), "writes fit 240 bytes")
    check(w[0] == "x" * 100 + "\n" + "y" * 100 and w[1] == "z" * 100 and w[2] == "é" * 80,
          "greedy, by bytes not characters")
    check(P.pack([]) == [], "nothing: no write")
    bt.reset()
    s = session()
    lines = s.handle("sync").lines
    theirs = bt.run({"id": "command", "event": {"data": {"payload": "sync"}}})
    mine = P.pack(lines)
    check(bt.lines_of(mine) == bt.lines_of(theirs) and len(mine) <= len(theirs),
          "a sync: the same lines in as few writes as the blueprint's (it counts bytes high)")


def test_only_changes():
    bt.reset()
    s = session()
    s.connected()
    s.handle("sync")
    e = "light.living_room_ceiling"
    bt.put(e, "on", {"friendly_name": "Living Room Ceiling", "brightness": 100})
    check(s.state_changed(e) == ["S 0 39"], "dimmed: S only")
    check(s.state_changed(e) == [], "the same again: nothing")
    bt.put(e, "on", {"friendly_name": "Living Room Ceiling", "brightness": 100, "color_temp": 300})
    check(s.state_changed(e) == [], "a colour change: nothing")
    bt.put(e, "off", {})
    check(s.state_changed(e) == ["S 0 0", "X 0 off"], "off: S and X")
    check(s.state_changed("sensor.grid") == [], "energy waits for the knob to ask")
    s.connected()
    check(s.state_changed(e) == ["S 0 0", "X 0 off"], "a new connection forgets what was sent")


def test_sleep_holds():
    bt.reset()
    s = session()
    s.connected()
    s.handle("sync")
    r = s.handle("sleep")
    check(not s.screen_on and ("slept", {}) in r.events, "sleep: the screen is off")
    for b in (100, 120, 140):
        bt.put("light.living_room_ceiling", "on", {"brightness": b})
        check(s.state_changed("light.living_room_ceiling") == [], f"asleep: brightness {b} held")
    bt.put("cover.window_left", "open", {"current_position": 80})
    check(s.state_changed("cover.window_left") == [], "asleep: the cover held")
    r = s.handle("wake")
    check(r.lines == ["S 0 55", "S 2 80"], f"wake: the last of each, at once ({r.lines})")
    check(s.handle("wake").lines == [], "nothing held: nothing sent")
    s.handle("sleep")
    bt.put("cover.window_left", "open", {"current_position": 10})
    check(s.state_changed("cover.window_left", urgent=True) == ["S 2 10"], "urgent: sent while asleep")
    check(P.pack(s.message("Washing\nmachine   done")) == ["M Washing machine done"], "a message: one line")
    check(s.message("x" * 300)[0] == "M " + "x" * P.MESSAGE_MAX, "a long message is cut")
    check(s.message("é" * 50)[0].encode()[2:].decode() == "é" * 40, "cut between characters")
    check(s.find() == ["F"] and s.update() == ["U"], "find and update")


def test_chargers_pushed():
    """A charger's free spots go out when they change, as a device's state; the car waits to be asked."""
    bt.reset()
    s = session()
    s.connected()
    s.handle("sync")
    e = "sensor.laadpaal_abtstraat_vrij"
    bt.put(e, "0", {})
    check(s.state_changed(e) == ["J 0 0 2 Abtstraat"], "a spot taken: its J line, at once")
    check(s.state_changed(e) == [], "the same again: nothing")
    check(s.state_changed("sensor.car_battery") == [], "the car waits for the knob to ask")
    bt.put(e, "unavailable", {})
    check(s.state_changed(e) == ["J 0 - 2 Abtstraat"], "unknown: '-'")
    # an answer to "car" counts as sent: a change back to what the sync said still goes out
    bt.put(e, "2", {})
    s.handle("car")
    bt.put(e, "1", {})
    check(s.state_changed(e) == ["J 0 1 2 Abtstraat"], "after a car answer: the change goes out")
    # screen off: held, and the last value sent on waking
    s.handle("sleep")
    bt.put(e, "0", {})
    check(s.state_changed(e) == [], "asleep: held")
    bt.put(e, "2", {})
    check(s.handle("wake").lines == ["J 0 2 2 Abtstraat"], "wake: the charger's last value")


def test_restart_token():
    """hello's boot token: the same one is a reconnect, a new one a restart, with its reason."""
    bt.reset()
    s = session()
    check(s.handle("hello v1.5.0 2 1a2b3c4d power").events == [], "the first hello: nothing to compare")
    check(s.reset == "power", "why it started")
    s.connected()
    check(s.handle("hello v1.5.0 2 1a2b3c4d power").events == [], "the same token: a reconnect")
    r = s.handle("hello v1.5.0 2 99887766 crash")
    check(r.events == [("restarted", {"reason": "crash", "planned": False})], "a new token: restarted, unplanned")
    r = s.handle("hello v1.6.0 2 55555555 restart")
    check(r.events == [("restarted", {"reason": "restart", "planned": True})], "an update: planned")
    check(s.handle("hello v1.4.0 2").events == [] and s.version == "v1.4.0", "an older knob: no token, no event")


def test_knob_says():
    bt.reset()
    s = session()
    r = s.handle("hello v1.4.0 2")
    check(s.version == "v1.4.0" and s.protocol == 2 and r.changed, "hello: version and protocol")
    r = s.handle("bat 77 1 1")
    check((s.battery, s.external, s.charging) == (77, True, True), "bat: the knob's battery")
    check(s.handle("bat x 1 1").changed is False, "a bad bat line changes nothing")
    r = s.handle("set 0,1 42")
    c = r.calls[0]
    check((c.domain, c.service, c.entities, c.data) == ("light", "turn_on", bt.TARGETS[:2], {"brightness_pct": 42, "transition": 0.8}),
          "set: the lights dimmed together")
    check(r.events == [("turned", {"entities": bt.TARGETS[:2], "value": 42.0})], "set: an event")
    for payload, want in [("set 0 0", ("light", "turn_off", {"transition": 0.8})),
                          ("set 2 60", ("cover", "set_cover_position", {"position": 60})),
                          ("set 2 100", ("cover", "open_cover", {})),
                          ("set 2 0", ("cover", "close_cover", {})),
                          ("set 2 99.6", ("cover", "open_cover", {})),
                          ("set 3 21.5", ("climate", "set_temperature", {"temperature": 21.5})),
                          ("set 4 1", ("scene", "turn_on", {}))]:
        c = s.handle(payload).calls[0]
        check((c.domain, c.service, c.data) == want, f'"{payload}" -> {want[0]}.{want[1]}')
    check(s.handle("set 9,x 1").calls == [], "set to nothing: no call")
    r = s.handle("wish 1")
    check(r.calls[0].service == "turn_on" and r.calls[0].entities == ["input_boolean.laadwens"]
          and ("wish_on", {}) in r.events and r.then_car and r.lines == [],
          "wish 1: switched on, the car's lines once it is (not the old state now)")
    check("K wish 0" in s.car_lines(), "the car's lines on their own")
    check(s.handle("nonsense 1 2").lines == [], "an unknown message: nothing")
    check(s.last_seen == CLOCK[0], "last seen")


def test_config():
    c = P.Config.from_options({"targets": ["light.a", "sensor.b", "scene.c"], "chargers": [{"entity": ""}, {"entity": "sensor.j"}]})
    check(c.targets == ["light.a", "scene.c"], "only the domains the knob knows")
    check(c.chargers == [{"entity": "sensor.j"}] and c.has_car, "empty chargers dropped")
    check(not c.has_energy, "no grid or gas: no energy")
    check(P.Config().watched() == set(), "nothing configured: nothing watched")


class FakeWorld:
    """A small world of its own: states, areas, and the dashboard's daily values."""
    def __init__(self, states, areas=None, today=None):
        self.states, self.areas, self.today = states, areas or {}, today or {}

    def state(self, e):
        return self.states.get(e)

    def area(self, e):
        return self.areas.get(e)

    def home(self):
        return None

    def day_of_month(self):
        return 10

    def dashboard(self, key):
        return self.today.get(key)


def test_rooms_override():
    w = FakeWorld({"scene.hue_relax": ("scening", {"friendly_name": "Relax", "group_name": "Woonkamer"}),
                   "cover.far": ("open", {"friendly_name": "Far", "current_position": 100})},
                  {"cover.far": "Hall"})
    c = P.Config.from_options({"targets": ["scene.hue_relax", "cover.far"],
                               "rooms": {"scene.hue_relax": "Living Room", "cover.far": "Living Room"}})
    lines = P.Renderer(c, w).sync()
    check("R 0 scene Living Room" in lines and "R 1 cover Living Room" in lines, "rooms: the override over area and Hue room")
    w.states["scene.hue_relax"] = ("scening", {"friendly_name": "Woonkamer Relax", "group_name": "Woonkamer"})
    lines = P.Renderer(c, w).sync()
    check("D 0 0 1 1 - Relax" in lines, f"rooms: a moved Hue scene without its Hue room's name {lines[:5]}")
    c = P.Config.from_options({"targets": ["scene.hue_relax", "cover.far"]})
    lines = P.Renderer(c, w).sync()
    check("R 0 scene Woonkamer" in lines and "R 1 cover Hall" in lines, "rooms: without one, the area, else the Hue room")


def test_dashboard_energy():
    states = {"sensor.grid": ("1.2", {"unit_of_measurement": "kW"}), "sensor.solar": ("800", {"unit_of_measurement": "W"}),
              "sensor.bat": ("-300", {"unit_of_measurement": "W"})}
    today = {"day_in": ("4.25", "kWh"), "day_out": ("1.0", "kWh"), "day_solar": ("6.0", "kWh"), "day_home": ("9.25", "kWh"),
             "gas_day": ("1234.4", "L"), "gas_avg": ("20000", "L")}
    o = {"energy_grid": "sensor.grid", "energy_solar": "sensor.solar", "energy_battery": "sensor.bat",
         "energy_dashboard": True}
    lines = P.Renderer(P.Config.from_options(o), FakeWorld(states, today=today)).energy()
    check(lines == ["E grid 1200", "E solar 800", "E battery -300", "E home 1700", "E day_in 4.2", "E day_out 1.0",
                    "E day_solar 6.0", "E day_home 9.2", "E gas_day 1234", "E gas_avg 2000"], f"dashboard: the rest filled in {lines}")
    o2 = dict(o, energy_dashboard=False)
    lines = P.Renderer(P.Config.from_options(o2), FakeWorld(states)).energy()
    check(lines == ["E grid 1200", "E solar 800", "E battery -300", "E home 1700"], f"no meters: power only {lines}")
    lines = P.Renderer(P.Config.from_options({"energy_grid": "sensor.grid"}), FakeWorld(states)).energy()
    check(lines == ["E grid 1200"], "the grid alone: the house is the grid, not sent twice")
    lines = P.Renderer(P.Config.from_options({"energy_dashboard": True}), FakeWorld({}, today={})).energy()
    check(lines == [], "dashboard without meters: no energy page")
    lines = P.Renderer(P.Config.from_options({"energy_dashboard": True}),
                       FakeWorld({}, today={"day_in": ("2", "kWh"), "gas_day": ("10", "L")})).energy()
    check(lines == ["E day_in 2.0", "E gas_day 10"], f"dashboard alone: gas page {lines}")


def test_resync():
    w = FakeWorld({"light.a": ("on", {"brightness": 255, "friendly_name": "A"})}, {"light.a": "Hall"})
    s = P.Session(P.Config.from_options({"targets": ["light.a"]}), w, lambda: 0)
    s.sync()
    check(s.resync() == [], "resync: nothing changed, nothing sent")
    w.areas["light.a"] = "Kitchen"
    check("R 0 light Kitchen" in s.resync(), "resync: an area renamed goes out")
    lines = s.reconfigure(P.Config.from_options({"targets": ["light.a"], "rooms": {"light.a": "Den"}}))
    check("R 0 light Den" in lines and lines[0] == "V 2", "reconfigure: a fresh sync with the new options")


def E(eid, name="", dc="", tk="", unit=""):
    return S.Ent(eid, name, dc, tk, unit)


TESLA = [E("sensor.model_y_battery_level", "Battery level", "battery", "battery_level", "%"),
         E("number.model_y_charge_limit", "Charge limit", "battery", "charge_state_charge_limit_soc", "%"),
         E("sensor.model_y_battery_range", "Battery range", "distance", "charge_state_battery_range", "km"),
         E("sensor.model_y_charger_power", "Charger power", "power", "charge_state_charger_power", "kW"),
         E("sensor.model_y_charging", "Charging", "enum", "charge_state_charging_state"),
         E("binary_sensor.model_y_charge_cable", "Charge cable", "connectivity", "charge_state_conn_charge_cable"),
         E("sensor.model_y_inside_temperature", "Inside temperature", "temperature", "climate_state_inside_temp", "°C"),
         E("sensor.model_y_outside_temperature", "Outside temperature", "temperature", "climate_state_outside_temp", "°C"),
         E("climate.model_y_climate", "Climate", "", "driver_temp"),
         E("lock.model_y_lock", "Lock", "", "vehicle_state_locked"),
         E("lock.model_y_charge_cable_lock", "Charge cable lock", "", "charge_state_charge_port_latch"),
         E("cover.model_y_trunk", "Trunk", "", "vehicle_state_rt"),
         E("cover.model_y_frunk", "Frunk", "", "vehicle_state_ft"),
         E("cover.model_y_charge_port_door", "Charge port door", "door", "charge_state_charge_port_door_open"),
         E("cover.model_y_windows", "Windows", "window", "windows"),
         E("switch.model_y_sentry_mode", "Sentry mode", "", "vehicle_state_sentry_mode"),
         E("sensor.model_y_tire_pressure_front_left", "Tire pressure front left", "pressure", "vehicle_state_tpms_pressure_fl", "bar"),
         E("sensor.model_y_tire_pressure_front_right", "Tire pressure front right", "pressure", "vehicle_state_tpms_pressure_fr", "bar"),
         E("sensor.model_y_tire_pressure_rear_left", "Tire pressure rear left", "pressure", "vehicle_state_tpms_pressure_rl", "bar"),
         E("sensor.model_y_tire_pressure_rear_right", "Tire pressure rear right", "pressure", "vehicle_state_tpms_pressure_rr", "bar"),
         E("sensor.model_y_shift_state", "Shift state", "enum", "drive_state_shift_state"),
         E("sensor.model_y_odometer", "Odometer", "distance", "vehicle_state_odometer", "km"),
         E("binary_sensor.model_y_front_driver_door", "Front driver door", "door", "vehicle_state_df"),
         E("binary_sensor.model_y_front_passenger_door", "Front passenger door", "door", "vehicle_state_pf"),
         E("binary_sensor.model_y_rear_driver_door", "Rear driver door", "door", "vehicle_state_dr"),
         E("binary_sensor.model_y_rear_passenger_door", "Rear passenger door", "door", "vehicle_state_pr"),
         E("binary_sensor.model_y_front_driver_window", "Front driver window", "window", "vehicle_state_fd_window")]

# TeslaMate over MQTT, as its documentation sets it up in Home Assistant
TESLAMATE = [E("sensor.tesla_battery_level", "Battery level", "battery", "", "%"),
             E("binary_sensor.tesla_locked", "Locked", "lock"),
             E("binary_sensor.tesla_doors_open", "Doors open", "door"),
             E("binary_sensor.tesla_driver_front_door_open", "Driver front door open", "door"),
             E("binary_sensor.tesla_passenger_front_door_open", "Passenger front door open", "door"),
             E("binary_sensor.tesla_driver_rear_door_open", "Driver rear door open", "door"),
             E("binary_sensor.tesla_passenger_rear_door_open", "Passenger rear door open", "door"),
             E("binary_sensor.tesla_trunk_open", "Trunk open", "opening"),
             E("binary_sensor.tesla_windows_open", "Windows open", "window")]


def test_suggest_car():
    g = S.suggest_car(TESLA)
    want = {"battery": "sensor.model_y_battery_level", "limit": "number.model_y_charge_limit",
            "range": "sensor.model_y_battery_range", "power": "sensor.model_y_charger_power",
            "charging": "sensor.model_y_charging", "plugged": "binary_sensor.model_y_charge_cable",
            "inside": "sensor.model_y_inside_temperature", "outside": "sensor.model_y_outside_temperature",
            "climate": "climate.model_y_climate", "locked": "lock.model_y_lock",
            "trunk": "cover.model_y_trunk", "frunk": "cover.model_y_frunk", "windows": "cover.model_y_windows",
            "sentry": "switch.model_y_sentry_mode", "tyre_fl": "sensor.model_y_tire_pressure_front_left",
            "tyre_fr": "sensor.model_y_tire_pressure_front_right", "tyre_rl": "sensor.model_y_tire_pressure_rear_left",
            "tyre_rr": "sensor.model_y_tire_pressure_rear_right", "state": "sensor.model_y_shift_state",
            "door_fl": "binary_sensor.model_y_front_driver_door",
            "door_fr": "binary_sensor.model_y_front_passenger_door",
            "door_rl": "binary_sensor.model_y_rear_driver_door", "door_rr": "binary_sensor.model_y_rear_passenger_door"}
    for k, v in want.items():
        check(g.get(k) == v, f"car: {k} is {v} (got {g.get(k)})")
    check("doors" not in g, "car: one door isn't all the doors")
    g = S.suggest_car(TESLAMATE)
    want = {"locked": "binary_sensor.tesla_locked", "doors": "binary_sensor.tesla_doors_open",
            "door_fl": "binary_sensor.tesla_driver_front_door_open", "door_fr": "binary_sensor.tesla_passenger_front_door_open",
            "door_rl": "binary_sensor.tesla_driver_rear_door_open", "door_rr": "binary_sensor.tesla_passenger_rear_door_open",
            "trunk": "binary_sensor.tesla_trunk_open", "windows": "binary_sensor.tesla_windows_open"}
    for k, v in want.items():
        check(g.get(k) == v, f"TeslaMate: {k} is {v} (got {g.get(k)})")
    hue = [E("light.hal", "Hal", "", ""), E("sensor.hal_temperature", "Temperature", "temperature", "", "°C"),
           E("sensor.hal_battery", "Battery", "battery", "", "%")]
    check(S.car_likeness(TESLA) > 3 * S.car_likeness(hue), "car: a car looks more like one than a motion sensor")
    check(S.suggest_wish([E("input_boolean.laadwens", "Laadwens"), E("switch.tv")]) == "input_boolean.laadwens",
          "car: the charge wish by its name")


def test_suggest_rooms():
    check(S.scene_in_room({"group_name": "Living room"}, "Living Room"), "scene: Hue room, case and spaces aside")
    check(S.scene_in_room({"group_name": "Woonkamer"}, "Living Room", ["Woonkamer"]), "scene: by an area's alias")
    check(not S.scene_in_room({"group_name": "Hall"}, "Living Room"), "scene: another room's")
    check(S.room_order(["scene.a", "cover.b", "light.c", "climate.d"]) == ["light.c", "cover.b", "climate.d", "scene.a"],
          "room: lights first, scenes last")
    t = ["light.a", "light.b", "cover.c", "light.d"]
    room = {"light.a": "Hall", "light.b": "Kitchen", "cover.c": "Kitchen", "light.d": "Den"}
    check(S.place_room(t, room, "kitchen", ["light.x", "scene.y"]) == ["light.a", "light.x", "scene.y", "light.d"],
          "room: replaced in its place")
    check(S.place_room(t, room, "Attic", ["light.z"]) == t + ["light.z"], "room: a new one at the end")
    check(S.place_room(t, room, "Hall", ["cover.c", "cover.e"], domain="cover")
          == ["light.a", "cover.c", "cover.e", "light.b", "light.d"], "curtains: after the room's last device")
    check(S.place_room(t, room, "Kitchen", ["cover.e"], domain="cover") == ["light.a", "light.b", "cover.e", "light.d"],
          "curtains: in the group's place, the room's lights kept")


def test_suggest_presets():
    pr = [{"name": "Open", "position": 100}, {"name": "Default", "position": {"default": 60, "cover.old": 20}},
          {"name": "Closed", "position": 0}]
    vals = {"cover.a": {"Open": 100, "Default": 45, "Closed": 0},
            "cover.b": {"Open": 100, "Default": 70, "Closed": 0},
            "cover.c": {"Open": None, "Default": 60, "Closed": ""}}
    out = S.cover_positions(pr, vals, drop=["cover.old"])
    check(out[0]["position"] == 100 and out[2]["position"] == 0, "presets: open and closed stay one number")
    check(out[1]["position"] == {"default": 60, "cover.a": 45, "cover.b": 70}, f"presets: each its own {out[1]}")
    check([S.cover_position(out[1], c) for c in ("cover.a", "cover.b", "cover.c")] == [45, 70, 60],
          "presets: where each curtain goes")
    out = S.cover_positions(out, {"cover.a": {"Default": 60}, "cover.b": {"Default": 60}})
    check(out[1]["position"] == 60, "presets: back to one number when no curtain differs")


def test_suggest_energy():
    prefs = {"energy_sources": [
        {"type": "grid", "flow_from": [{"stat_energy_from": "sensor.t1_in"}, {"stat_energy_from": "sensor.t2_in"}],
         "flow_to": [{"stat_energy_to": "sensor.t1_out"}],
         "power": [{"stat_rate": "sensor.p1", "power_config": {"stat_rate_inverted": "sensor.grid_net"}}]},
        {"type": "solar", "stat_energy_from": "sensor.pv_total", "stat_rate": "sensor.pv_power"},
        {"type": "battery", "stat_energy_from": "sensor.bat_out", "stat_energy_to": "sensor.bat_in",
         "power_config": {"stat_rate_from": "sensor.a", "stat_rate_to": "sensor.b"}},
        {"type": "gas", "stat_energy_from": "sensor.gas"}]}
    d = S.energy_from_dashboard(prefs)
    check(d["energy_grid"] == ["sensor.grid_net"] and d["energy_flip"] == ["sensor.grid_net"],
          "energy: inverted grid power")
    check(d["energy_solar"] == ["sensor.pv_power"], "energy: solar power")
    check("energy_battery" not in d, "energy: a from/to pair can't be one field")
    check(d["meter_in"] == ["sensor.t1_in", "sensor.t2_in"] and d["meter_gas"] == ["sensor.gas"],
          "energy: both tariffs' meters")
    check(S.meters_of(d) == {"day_in": ["sensor.t1_in", "sensor.t2_in"], "day_out": ["sensor.t1_out"],
                             "day_solar": ["sensor.pv_total"], "bat_out": ["sensor.bat_out"], "bat_in": ["sensor.bat_in"],
                             "gas_day": ["sensor.gas"]}, "energy: the meters as the totals want them")
    check(S.energy_from_dashboard(None) == {}, "energy: no dashboard")
    v = S.day_values({"day_in": 4.0, "day_out": 1.0, "day_solar": 6.0, "bat_in": 2.0, "bat_out": 0.5})
    check(v == {"day_in": 4.0, "day_out": 1.0, "day_solar": 6.0, "day_home": 7.5}, f"energy: the house today {v}")


def _se(entity, uid, device, hw=""):
    return S.Ent(f"sensor.{entity}", platform="solaredge_modbus_multi", unique_id=uid, device=device, hw=hw)


SE_INVERTER = [_se("solaredge_i1_ac_power", "SE5K_7E1_ac_power", "i1"),
               _se("solaredge_i1_ac_power_a", "SE5K_7E1_ac_power_a", "i1"),
               _se("solaredge_i1_dc_power", "SE5K_7E1_dc_power", "i1"),
               _se("solaredge_i1_ac_energy", "SE5K_7E1_ac_energy_kwh", "i1"),
               _se("solaredge_i2_ac_power", "SE3K_7E2_ac_power", "i2"),
               _se("solaredge_i2_dc_power", "SE3K_7E2_dc_power", "i2"),
               _se("solaredge_i2_ac_energy", "SE3K_7E2_ac_energy_kwh", "i2")]
SE_METERS = [_se("solaredge_i1_m1_ac_power", "SE5K_7E1_M1_ac_power", "m1", "Export+Import"),
             _se("solaredge_i1_m1_ac_power_inverted", "SE5K_7E1_M1_ac_power_inverted", "m1", "Export+Import"),
             _se("solaredge_i1_m1_ac_energy_imported", "SE5K_7E1_M1_imported_kwh", "m1", "Export+Import"),
             _se("solaredge_i1_m1_ac_energy_exported", "SE5K_7E1_M1_exported_kwh", "m1", "Export+Import"),
             _se("solaredge_i1_m2_ac_power", "SE5K_7E1_M2_ac_power", "m2", "Production"),
             _se("solaredge_i1_m2_ac_energy_imported", "SE5K_7E1_M2_imported_kwh", "m2", "Production")]
SE_BATTERY = [_se("solaredge_i1_b1_dc_power", "SE5K_7E1_B1_dc_power", "b1"),
              _se("solaredge_i1_b1_dc_power_inverted", "SE5K_7E1_B1_dc_power_inverted", "b1"),
              _se("solaredge_i1_b1_state_of_energy", "SE5K_7E1_B1_battery_soe", "b1")]


def test_suggest_solaredge():
    d = S.energy_from_solaredge(SE_INVERTER + SE_METERS)
    check(d["energy_grid"] == ["sensor.solaredge_i1_m1_ac_power"], f"solaredge: the export+import meter {d}")
    check(d["energy_flip"] == ["sensor.solaredge_i1_m1_ac_power"], "solaredge: its meter counts export as positive")
    check(d["energy_solar"] == ["sensor.solaredge_i1_ac_power", "sensor.solaredge_i2_ac_power"],
          "solaredge: both inverters' AC power, added up")
    check(d["meter_in"] == ["sensor.solaredge_i1_m1_ac_energy_imported"]
          and d["meter_out"] == ["sensor.solaredge_i1_m1_ac_energy_exported"], "solaredge: the grid's meters")
    check(d["meter_solar"] == ["sensor.solaredge_i1_ac_energy", "sensor.solaredge_i2_ac_energy"], "solaredge: solar meters")
    d = S.energy_from_solaredge(SE_INVERTER[:4] + SE_METERS[:4] + SE_BATTERY)
    check(d["energy_battery"] == ["sensor.solaredge_i1_b1_dc_power"], f"solaredge: the battery {d}")
    check(d["energy_solar"] == ["sensor.solaredge_i1_dc_power", "sensor.solaredge_i1_b1_dc_power"],
          "solaredge with a battery: solar is the inverter's DC input plus what goes into the battery")
    check(set(d["energy_flip"]) == {"sensor.solaredge_i1_m1_ac_power", "sensor.solaredge_i1_b1_dc_power"},
          "solaredge: the battery counts charging as positive")
    # 3 kW of sun: 1 kW into the battery, 2 kW through the inverter, the house 2.5 kW, 0.5 kW from the grid
    states = {"sensor.solaredge_i1_dc_power": ("2000", {"unit_of_measurement": "W"}),
              "sensor.solaredge_i1_b1_dc_power": ("1000", {"unit_of_measurement": "W"}),
              "sensor.solaredge_i1_m1_ac_power": ("-0.5", {"unit_of_measurement": "kW"})}
    lines = P.Renderer(P.Config.from_options(d), FakeWorld(states)).energy()
    check(lines == ["E grid 500", "E solar 3000", "E battery -1000", "E home 2500"], f"solaredge: the knob's numbers {lines}")
    unknown = [_se("se_m1_ac_power", "X_1_M1_ac_power", "m1"), _se("se_m2_ac_power", "X_1_M2_ac_power", "m2")]
    check(S.energy_from_solaredge(unknown)["energy_grid"] == ["sensor.se_m1_ac_power"],
          "solaredge: meters without a role: the first")
    check(S.energy_from_solaredge([]) == {}, "solaredge: none")
    system = _se("solaredge_system_consumption", "01JX_system_power_consumption", "sys")
    check(S.energy_from_solaredge(SE_INVERTER + SE_METERS + [system])["energy_home"] == [system.entity_id],
          "solaredge: the virtual system's consumption for the house")


def test_gas_flow():
    meter = S.Ent("sensor.p1_gas", device_class="gas", unit="m³")
    ents = [meter, S.Ent("sensor.p1_power", device_class="power", unit="W"),
            S.Ent("sensor.p1_gas_flow", device_class="volume_flow_rate", unit="m³/h")]
    check(S.gas_flow(meter, ents) == "sensor.p1_gas_flow", "gas flow: the meter's device's flow sensor")
    check(S.gas_flow(meter, ents[:2]) == "", "gas flow: none")
    g = S.energy_guess({"dashboard": {"meter_gas": ["sensor.p1_gas"], "energy_gas_rate": ["sensor.p1_gas_flow"]}})
    check(g["energy_gas_rate"] == ["sensor.p1_gas_flow"], "gas flow: guessed with the meter")


def _mt(entity, key, device="v1"):
    return S.Ent(f"sensor.{entity}", platform="marstek", unique_id=f"aabb{device}_{key}", device=device,
                 translation_key=key)


def test_suggest_marstek():
    ents = [_mt("venus_e_battery_power", "battery_power"), _mt("venus_e_total_power", "em_total_power"),
            _mt("venus_e_total_grid_input_energy", "total_grid_input_energy"),
            _mt("venus_e_total_grid_output_energy", "total_grid_output_energy"),
            _mt("venus_e_battery_level", "battery_level"),
            _mt("venus_d_battery_power", "battery_power", "v2"), _mt("venus_d_pv_power", "pv_power", "v2"),
            _mt("venus_d_total_power", "em_total_power", "v2"), _mt("venus_d_total_solar_energy", "total_pv_energy", "v2")]
    d = S.energy_from_marstek(ents)
    check(d["energy_battery"] == ["sensor.venus_d_battery_power", "sensor.venus_e_battery_power"],
          f"marstek: both batteries, added up {d}")
    check(d["energy_grid"] == ["sensor.venus_d_total_power"], "marstek: the CT meter once, both batteries read it")
    check(d["energy_solar"] == ["sensor.venus_d_pv_power"] and d["meter_solar"] == ["sensor.venus_d_total_solar_energy"],
          "marstek: a Venus D's solar")
    check(d["meter_bat_in"] == ["sensor.venus_e_total_grid_input_energy"]
          and d["meter_bat_out"] == ["sensor.venus_e_total_grid_output_energy"], "marstek: in and out of the battery")
    check("energy_flip" not in d, "marstek: counts as the knob does")


def test_energy_guess():
    se = S.energy_from_solaredge(SE_INVERTER[:4] + SE_METERS[:4])
    mt = S.energy_from_marstek([_mt("venus_battery_power", "battery_power"), _mt("venus_total_power", "em_total_power"),
                                _mt("venus_in", "total_grid_input_energy")])
    dash = {"energy_grid": ["sensor.p1"], "meter_in": ["sensor.p1_in"], "meter_gas": ["sensor.gas"],
            "energy_solar": ["sensor.dash_pv"]}
    g = S.energy_guess({"solaredge": se, "marstek": mt, "dashboard": dash})
    check(g["energy_grid"] == ["sensor.solaredge_i1_m1_ac_power"], f"guess: the inverter's meter first {g}")
    check(g["energy_battery"] == ["sensor.venus_battery_power"] and g["energy_solar"] == ["sensor.solaredge_i1_ac_power"],
          "guess: solar from the inverter, the battery from Marstek")
    check(g["energy_flip"] == ["sensor.solaredge_i1_m1_ac_power"], "guess: only the chosen sensors flipped")
    check(g["meter_gas"] == ["sensor.gas"] and g["meter_bat_in"] == ["sensor.venus_in"], "guess: gas from the dashboard")
    g = S.energy_guess({"marstek": mt, "dashboard": dash})
    check(g["energy_grid"] == ["sensor.venus_total_power"] and g["energy_solar"] == ["sensor.dash_pv"],
          f"guess: without the inverter, the CT meter; solar from the dashboard {g}")
    check(S.energy_guess({}) == {}, "guess: nothing")


def test_energy_options():
    states = {"sensor.a": ("1000", {"unit_of_measurement": "W"}), "sensor.b": ("0.5", {"unit_of_measurement": "kW"}),
              "sensor.c": ("unavailable", {}), "sensor.bat": ("200", {"unit_of_measurement": "W"})}
    c = P.Config.from_options({"energy_grid": ["sensor.a"], "energy_solar": ["sensor.b", "sensor.c"],
                               "energy_battery": "sensor.bat", "energy_flip": ["sensor.bat", "sensor.b"],
                               "meter_in": ["sensor.in"], "meter_gas": ["sensor.gas"]})
    check(c.meters == {"day_in": ["sensor.in"], "gas_day": ["sensor.gas"]}, "options: the meters")
    lines = P.Renderer(c, FakeWorld(states, today={"day_in": ("3", "kWh")})).energy()
    check(lines == ["E grid 1000", "E solar 500", "E battery -200", "E home 1300", "E day_in 3.0"],
          f"options: summed, one unavailable left out, flipped only where it may be {lines}")
    c = P.Config.from_options({"energy_grid": "sensor.a", "grid_invert": True})
    check(c.flip == {"sensor.a"}, "options: the older switch flips the field's sensor")
    lines = P.Renderer(P.Config.from_options({"energy_grid": ["sensor.c"]}), FakeWorld(states)).energy()
    check(lines == ["E grid -"], "options: none with a value: -")
    check("sensor.b" in P.Config.from_options({"energy_solar": ["sensor.a", "sensor.b"]}).watched(),
          "options: every summed sensor watched")


if __name__ == "__main__":
    for t in [test_parity, test_lock_states, test_packing, test_only_changes, test_sleep_holds, test_chargers_pushed, test_restart_token, test_knob_says, test_config,
              test_rooms_override, test_dashboard_energy, test_resync, test_suggest_car, test_suggest_rooms,
              test_suggest_presets, test_suggest_energy, test_suggest_solaredge, test_suggest_marstek,
              test_energy_guess, test_energy_options, test_gas_flow]:
        t()
    print(f"{len(bt.FAILED)} failed")
    sys.exit(1 if bt.FAILED else 0)

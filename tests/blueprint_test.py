"""Renders the blueprint's templates against a mock Home Assistant and checks what the knob gets.

    python3 tests/blueprint_test.py        (needs PyYAML and Jinja2)

Home Assistant's own template functions are stood in for by small Python ones; the blueprint's
Jinja runs as written, in a sandbox like Home Assistant's.
"""
import ast
import datetime
import re
import sys
from pathlib import Path

import yaml
from jinja2.sandbox import ImmutableSandboxedEnvironment

ROOT = Path(__file__).resolve().parent.parent
PROTOCOL = int(re.search(r"#define TARGETS_PROTOCOL (\d+)",
                         (ROOT / "knob_starter/main/targets.h").read_text()).group(1))


class Loader(yaml.SafeLoader):
    pass


Loader.add_constructor("!input", lambda l, n: l.construct_scalar(n))
BP = yaml.load((ROOT / "homeassistant/knob_blueprint.yaml").read_text(), Loader=Loader)
ACTS = BP["action"]
SET_VARS = next(a for a in ACTS if "if" in a and "'set'" in a["if"])["then"][0]["variables"]
PASS = next(a for a in ACTS if "repeat" in a)["repeat"]
PASS_VARS = PASS["sequence"][0]["variables"]
FIRST_VARS = next(a for a in ACTS if "variables" in a and "sync" in a["variables"])["variables"]

T0 = datetime.datetime(2026, 12, 8, 10, 0, tzinfo=datetime.timezone.utc)


def ha_float(v, default=...):
    try:
        return float(v)
    except (TypeError, ValueError):
        if default is ...:
            raise
        return default


def ha_int(v, default=0):
    try:
        return int(float(v)) if not isinstance(v, str) or "." in v else int(v)
    except (TypeError, ValueError):
        return default


class State:
    def __init__(self, entity_id, state, attributes, updated=T0):
        self.entity_id, self.state, self.attributes, self.last_updated = entity_id, state, attributes, updated


DB = {}


def put(e, st, attrs, updated=T0):
    DB[e] = State(e, st, attrs, updated)


class States:
    """states('x') and {% for s in states %}"""
    def __call__(self, e):
        return DB[e].state if e in DB else "unknown"

    def __iter__(self):
        return iter(list(DB.values()))


def as_timestamp(v, default=None):
    if isinstance(v, datetime.datetime):
        return v.timestamp()
    try:
        return float(v)
    except (TypeError, ValueError):
        return default


ENV = ImmutableSandboxedEnvironment()
ENV.filters.update(float=ha_float, int=ha_int, regex_findall=lambda v, f: re.findall(f, v))
AREA = {}
ENV.globals.update(
    states=States(),
    state_attr=lambda e, a: DB[e].attributes.get(a) if e in DB else None,
    area_name=lambda e: AREA.get(e),
    now=lambda: T0,
    utcnow=lambda: CLOCK[0],
    as_timestamp=as_timestamp,
)
CLOCK = [T0]


def reset():
    DB.clear()
    AREA.clear()
    put("light.living_room_ceiling", "on", {"friendly_name": "Living Room Ceiling", "brightness": 179})
    put("light.living_room_floor", "off", {"friendly_name": "Living Room Floor lamp"})
    put("cover.window_left", "open", {"friendly_name": "Living Room Window left", "current_position": 60})
    put("climate.thermostat", "heat", {"friendly_name": "Thermostat", "temperature": 22, "current_temperature": 20.8,
                                       "hvac_action": "heating", "min_temp": 7, "max_temp": 30,
                                       "target_temp_step": 0.5})
    put("scene.living_room_relax", "2026-12-08T09:00:00", {"friendly_name": "Living room Relax",
                                                           "group_name": "Living room"})
    put("sensor.grid", "640", {"unit_of_measurement": "W"})
    put("sensor.gas", "2.43", {"unit_of_measurement": "m³"})
    put("sensor.car_battery", "64", {"unit_of_measurement": "%"})
    put("sensor.car_range", "194", {"unit_of_measurement": "mi"})
    put("sensor.car_power", "11000", {"unit_of_measurement": "W"})
    put("sensor.car_charging_state", "Charging", {})
    put("binary_sensor.car_plugged_in", "on", {})
    put("sensor.car_state", "charging", {})
    put("input_boolean.laadwens", "off", {})
    put("sensor.car_inside", "70.7", {"unit_of_measurement": "°F"})
    put("sensor.car_outside", "-3.24", {"unit_of_measurement": "°C"})
    put("climate.car", "heat_cool", {})
    put("binary_sensor.car_locked", "on", {"device_class": "lock"})   # TeslaMate: on is unlocked
    put("binary_sensor.car_doors", "off", {"device_class": "door"})
    put("binary_sensor.car_door_fl", "on", {"device_class": "door"})
    put("binary_sensor.car_door_rr", "off", {"device_class": "door"})
    put("cover.car_trunk", "open", {})
    put("switch.car_sentry", "on", {})
    put("sensor.car_tyre_fl", "42", {"unit_of_measurement": "psi"})
    put("sensor.car_tyre_fr", "290", {"unit_of_measurement": "kPa"})
    put("sensor.car_tyre_rl", "2.46", {"unit_of_measurement": "bar"})
    put("sensor.car_tyre_rr", "unavailable", {"unit_of_measurement": "bar"})
    put("sensor.laadpaal_abtstraat_vrij", "2", {"friendly_name": "Laadpaal Abtstraat vrij"})
    put("sensor.laadpaal_jan_vrij", "unavailable", {})
    put("zone.home", "0", {"friendly_name": "Home", "latitude": 51.849176, "longitude": 4.243591})
    for e in ["light.living_room_ceiling", "light.living_room_floor", "cover.window_left", "climate.thermostat"]:
        AREA[e] = "Living Room"


TARGETS = ["light.living_room_ceiling", "light.living_room_floor", "cover.window_left", "climate.thermostat",
           "scene.living_room_relax"]
ENERGY = {"grid": "sensor.grid", "solar": "", "battery": "", "home": "", "day_in": "", "day_out": "",
          "day_solar": "", "day_home": "", "gas_day": "sensor.gas", "gas_avg": "", "gas_rate": ""}
CAR = {"battery": "sensor.car_battery", "limit": "", "range": "sensor.car_range", "power": "sensor.car_power",
       "charging": "sensor.car_charging_state", "plugged": "binary_sensor.car_plugged_in", "wish": "input_boolean.laadwens",
       "inside": "sensor.car_inside", "outside": "sensor.car_outside", "climate": "climate.car",
       "locked": "binary_sensor.car_locked", "doors": "binary_sensor.car_doors",
       "door_fl": "binary_sensor.car_door_fl", "door_fr": "", "door_rl": "", "door_rr": "binary_sensor.car_door_rr",
       "windows": "",
       "trunk": "cover.car_trunk", "frunk": "", "sentry": "switch.car_sentry",
       "tyre_fl": "sensor.car_tyre_fl", "tyre_fr": "sensor.car_tyre_fr", "tyre_rl": "sensor.car_tyre_rl",
       "tyre_rr": "sensor.car_tyre_rr"}
CHARGERS = [{"entity": "sensor.laadpaal_abtstraat_vrij", "name": "Abtstraat", "spots": 2},
            {"entity": "sensor.laadpaal_jan_vrij", "name": "", "spots": 2}]
BASE = dict(targets=TARGETS, energy_in=ENERGY, car_in=CAR, car_state="sensor.car_state", chargers=CHARGERS, grid_invert=False, battery_invert=False,
            presets=[{"name": "Open", "position": 100}, {"name": "Default", "position": {"default": 60}}])


def render(tpl, ctx):
    out = ENV.from_string(tpl).render(**ctx)
    try:
        return ast.literal_eval(out)
    except (ValueError, SyntaxError):
        return out


def run(trigger, between=None):
    """The writes of one run, every pass; between(ctx) runs after the first pass's writes."""
    ctx = dict(BASE, trigger=trigger)
    payload = trigger.get("event", {}).get("data", {}).get("payload", "")
    ctx["words"] = payload.split(" ") if trigger["id"] == "command" else []
    ctx["verb"] = ctx["words"][0] if ctx["words"] else ""
    for k in ["sync", "started"]:
        ctx[k] = render(FIRST_VARS[k], ctx)
    writes = []
    for index in range(1, render(PASS["count"], ctx) + 1):
        ctx["repeat"] = {"index": index}
        for k in ["late", "lines", "writes"]:
            ctx[k] = render(PASS_VARS[k], ctx)
        writes += ctx["writes"]
        if between and index == 1:
            between(ctx)
    return writes


def lines_of(writes):
    return [l for w in writes for l in w.split("\n")]


FAILED = []


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        FAILED.append(what)


def test_sync():
    reset()
    w = run({"id": "command", "event": {"data": {"payload": "sync"}}})
    lines = lines_of(w)
    check(lines[0] == f"V {PROTOCOL}", "sync starts with the protocol version")
    check(lines[1] == f"L {len(TARGETS)}", "then the list's length")
    check(all(len(x.encode()) <= 240 for x in w), "writes fit 240 bytes")
    check(len(w) <= sum(len(x) + 1 for x in lines) // 240 + 1, f"a sync of {len(lines)} lines packs into few writes ({len(w)})")
    check("R 0 light Living Room" in lines, "areas go out with R")
    check("R 4 scene Living room" in lines, "a Hue scene gets its Hue room")
    check("P 2 100 60" in lines, "cover presets")
    check("S 2 60" in lines and "X 3 heating" in lines and "C 3 20.8" in lines, "states")
    check("E grid 640" in lines and "E gas_day 2430" in lines, "the energy")
    check("H 51.8492 4.2436" in lines, "home, for the radar")
    del DB["zone.home"]
    check(not any(x.startswith("H ") for x in lines_of(run({"id": "command", "event": {"data": {"payload": "sync"}}}))),
          "no home zone: no H line")


def test_resync_trigger():
    reset()
    lines = lines_of(run({"id": "resync"}))
    check(lines[:2] == [f"V {PROTOCOL}", f"L {len(TARGETS)}"], "a reload or start sends the list unasked")


def test_late_pass():
    reset()
    e = "light.living_room_ceiling"

    def dim(ctx):                            # the light changes while the sync is going out
        put(e, "on", {"friendly_name": "Living Room Ceiling", "brightness": 26},
            updated=T0 + datetime.timedelta(seconds=1))
    CLOCK[0] = T0 + datetime.timedelta(milliseconds=500)
    w = run({"id": "command", "event": {"data": {"payload": "sync"}}}, between=dim)
    lines = lines_of(w)
    check(lines[-2:] == ["S 0 10", "X 0 on"], "a sync ends with what changed meanwhile")
    check(lines.count("L 5") == 1, "the second pass sends no list")
    CLOCK[0] = T0


def test_state_changes():
    reset()
    e = "light.living_room_ceiling"
    old = State(e, "on", {"brightness": 179})
    put(e, "on", {"brightness": 100})
    check(lines_of(run({"id": "state", "entity_id": e, "from_state": old})) == ["S 0 39"], "dimmed: S only")

    put(e, "on", {"brightness": 179, "color_temp": 350})
    check(run({"id": "state", "entity_id": e, "from_state": State(e, "on", {"brightness": 179, "color_temp": 300})})
          == [], "a colour change sends nothing")

    # a late run: its trigger saw 100, the light is off by now. It sends now's state.
    put(e, "off", {})
    lines = lines_of(run({"id": "state", "entity_id": e, "from_state": old}))
    check(lines == ["S 0 0", "X 0 off"], "a late run sends the state of now, not its trigger's")

    sc = "scene.living_room_relax"
    put(sc, "2026-12-08T10:00:00", DB[sc].attributes)
    check(run({"id": "state", "entity_id": sc, "from_state": State(sc, "2026-12-08T09:00:00", {})}) == [],
          "a scene turned on sends nothing")


def test_energy_and_set():
    reset()
    lines = lines_of(run({"id": "command", "event": {"data": {"payload": "energy"}}}))
    check(lines == ["E grid 640", "E gas_day 2430"], "energy: the E lines only")
    for payload, entities, domain in [("set 0,1 42", TARGETS[:2], "light"), ("set 2 60", [TARGETS[2]], "cover"),
                                      ("set 0,9,x 0", [TARGETS[0]], "light"), ("set 4 1", [TARGETS[4]], "scene")]:
        ctx = dict(BASE, words=payload.split(" "))
        es = render(SET_VARS["es"], ctx)
        d = render(SET_VARS["d"], dict(ctx, es=es))
        check(es == entities and d == domain, f'"{payload}" -> {d} {es}')
    # a cover all the way: the open and close actions; in between, its position
    branches = next(a for a in ACTS if "if" in a and "'set'" in a["if"])["then"][1]["choose"]
    for v, want in [(100, "cover.open_cover"), (99.6, "cover.open_cover"), (0, "cover.close_cover"),
                    (60, "cover.set_cover_position")]:
        ctx = dict(BASE, d="cover", v=v, es=[TARGETS[2]])
        got = next(b["sequence"][0]["action"] for b in branches if render(b["conditions"], ctx) is True
                   or str(render(b["conditions"], ctx)) == "True")
        check(got == want, f"cover to {v}: {want}")


CAR_LINES = ["K battery 64", "K range 312.2", "K power 11.0", "K charging 1", "K plugged 1", "K wish 0",
             "K inside 21.5", "K outside -3.2", "K climate 1", "K locked 0", "K doors 0", "K door_fl 1", "K door_rr 0", "K trunk 1",
             "K sentry 1", "K tyre_fl 2.9", "K tyre_fr 2.9", "K tyre_rl 2.5", "K tyre_rr -",
             "T charging", "J 0 2 2 Abtstraat", "J 1 - 2 sensor.laadpaal_jan_vrij"]


def test_car():
    reset()
    lines = lines_of(run({"id": "command", "event": {"data": {"payload": "car"}}}))
    check(lines == CAR_LINES, f"car: the K, T and J lines only ({lines})")
    check(all(x in lines_of(run({"id": "command", "event": {"data": {"payload": "sync"}}})) for x in CAR_LINES),
          "a sync sends the car too")
    put("input_boolean.laadwens", "on", {})     # the bell's "wish 1" turned it on
    lines = lines_of(run({"id": "command", "event": {"data": {"payload": "wish 1"}}}))
    check("K wish 1" in lines, "wish: answered with the car's lines")
    wish = next(a for a in ACTS if "if" in a and "'wish'" in a["if"] and "then" in a and "action" in a["then"][0])
    act = wish["then"][0]
    check(render(act["action"], dict(BASE, words=["wish", "1"])) == "homeassistant.turn_on"
          and render(act["action"], dict(BASE, words=["wish", "0"])) == "homeassistant.turn_off", "wish switches it")
    ctx = dict(BASE, car_in={k: "" for k in CAR}, chargers=[dict(c, entity="") for c in CHARGERS])
    saved = dict(BASE)
    BASE.update(ctx)
    check(run({"id": "command", "event": {"data": {"payload": "car"}}}) == [], "no car configured: nothing sent")
    BASE.clear()
    BASE.update(saved)


def test_catchup():
    reset()
    CLOCK[0] = T0 + datetime.timedelta(minutes=10)
    check(run({"id": "catchup"}) == [], "catch-up: nothing changed, nothing sent")
    put("cover.window_left", "open", {"friendly_name": "Living Room Window left", "current_position": 80},
        updated=T0 + datetime.timedelta(minutes=8))
    check(lines_of(run({"id": "catchup"})) == ["S 2 80", "X 2 open"], "catch-up: what changed in the last 5 min")
    CLOCK[0] = T0


def test_mode():
    check(BP["mode"] == "parallel" and BP["max"] >= 100, "runs are parallel, and many may run at once")
    ids = [t.get("id") for t in BP["trigger"]]
    check({"resync", "start", "catchup"} <= set(ids), "resync on start and reload, catch-up every 5 min")
    lines = lines_of(run({"id": "start"}))
    check(lines[:2] == [f"V {PROTOCOL}", f"L {len(TARGETS)}"], "after a start: the whole list")


if __name__ == "__main__":
    for t in [test_sync, test_resync_trigger, test_late_pass, test_state_changes, test_energy_and_set, test_car, test_catchup, test_mode]:
        t()
    print(f"{len(FAILED)} failed")
    sys.exit(1 if FAILED else 0)

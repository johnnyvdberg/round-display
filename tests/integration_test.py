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
    for verb in ["sync", "energy", "car"]:
        mine, theirs = s.handle(verb).lines, first_pass(verb)
        check(mine == theirs, f"{verb} with odd states: the blueprint's lines" + ("" if mine == theirs else
              f"\n  mine:   {mine}\n  theirs: {theirs}"))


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
    check((c.domain, c.service, c.entities, c.data) == ("light", "turn_on", bt.TARGETS[:2], {"brightness_pct": 42}),
          "set: the lights dimmed together")
    check(r.events == [("turned", {"entities": bt.TARGETS[:2], "value": 42.0})], "set: an event")
    for payload, want in [("set 0 0", ("light", "turn_off", {})),
                          ("set 2 60", ("cover", "set_cover_position", {"position": 60})),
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


if __name__ == "__main__":
    for t in [test_parity, test_packing, test_only_changes, test_sleep_holds, test_knob_says, test_config]:
        t()
    print(f"{len(bt.FAILED)} failed")
    sys.exit(1 if bt.FAILED else 0)

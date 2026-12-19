"""The knob's line protocol, without Home Assistant: what to send, and what the knob's messages mean.

The same lines as the blueprint (homeassistant/knob_blueprint.yaml), from the same states, so the
knob can't tell the two apart (tests/integration_test.py checks this line for line). What the
integration adds is memory: it knows what the knob was last sent, so a change sends only the lines
it altered; and it knows when the knob's screen is off, so it holds changes until the screen is back
(one write instead of one per change, while the knob sleeps).

knob_starter/main/targets.h has the lines; knob_starter/main/app.c the knob's messages.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable, Iterable, Protocol as _Protocol

PROTOCOL = 2              # TARGETS_PROTOCOL in knob_starter/main/targets.h
WRITE_MAX = 240           # LINK_WRITE_MAX in knob_starter/main/link.h
LINE_MAX = 160            # LINK_LINE_MAX
LIGHT_FADE = 0.8          # s: a light's transition to the level the knob sent (once the knob rests)
MESSAGE_MAX = 80          # an "M" text: a status line on the knob's round screen

DOMAINS = ("light", "cover", "fan", "media_player", "climate", "number", "input_number", "scene")
ENERGY_KEYS = ("grid", "solar", "battery", "home", "day_in", "day_out", "day_solar", "day_home",
               "gas_day", "gas_avg", "gas_rate")
CAR_KEYS = ("battery", "limit", "range", "power", "charging", "plugged", "wish",
            "inside", "outside", "climate", "locked", "doors", "door_fl", "door_fr", "door_rl", "door_rr",
            "windows", "trunk", "frunk", "sentry", "tyre_fl", "tyre_fr", "tyre_rl", "tyre_rr")
CAR_ON = ("on", "true", "charging", "starting", "yes", "open", "opening")
UNKNOWN = ("unavailable", "unknown", None)
PLANNED_RESETS = ("restart", "deepsleep")   # the knob's own doing: an update, a setting, deep sleep
POWER_KEYS = ("grid", "solar", "battery", "home")   # power now (W): each the sum of its sensors
FLIP_KEYS = ("grid", "battery")     # where a sensor may count the other way round (energy_flip)
# today's totals: each the change since midnight of its meters (meter_<name> in the options);
# day_home is worked out from them, gas_avg is gas since the 1st
METERS = {"day_in": "meter_in", "day_out": "meter_out", "day_solar": "meter_solar",
          "bat_in": "meter_bat_in", "bat_out": "meter_bat_out", "gas_day": "meter_gas"}


class World(_Protocol):
    """What the lines are made from: Home Assistant's states, or a test's."""

    def state(self, entity_id: str) -> tuple[str, dict[str, Any]] | None: ...
    def area(self, entity_id: str) -> str | None: ...
    def home(self) -> tuple[float, float] | None: ...
    def day_of_month(self) -> int: ...
    # optional: today's totals from the meters, (state, unit) per key (see knob.HassWorld)
    # def dashboard(self, key: str) -> tuple[str, str] | None: ...


# ------------------------------------------------------------------ numbers like Jinja's ----
def _float(v: Any, default: Any = None) -> Any:
    try:
        return float(v)
    except (TypeError, ValueError):
        return default


def _int(v: Any) -> int:
    return int(v)


def _s(v: Any) -> str:
    """str() the way the blueprint's templates print a value."""
    return str(v)


# ------------------------------------------------------------------------- the config ----
def _ids(v: Any) -> list[str]:
    """An option that holds one entity or a list of them, as a list."""
    if isinstance(v, str):
        return [v] if v else []
    return [str(e) for e in v or [] if e]


@dataclass
class Config:
    targets: list[str] = field(default_factory=list)
    presets: list[dict[str, Any]] = field(default_factory=list)
    energy: dict[str, list[str]] = field(default_factory=dict)  # ENERGY_KEYS -> its sensors (power: summed)
    flip: set[str] = field(default_factory=set)                 # grid or battery sensors read the other way
    meters: dict[str, list[str]] = field(default_factory=dict)  # METERS keys -> energy meters
    car: dict[str, str] = field(default_factory=dict)          # CAR_KEYS -> entity
    car_state: str = ""
    chargers: list[dict[str, Any]] = field(default_factory=list)  # entity, name, spots
    rooms: dict[str, str] = field(default_factory=dict)        # entity -> its room, over its area
    energy_dashboard: bool = False      # from before the meters: the meters taken from the energy dashboard

    @classmethod
    def from_options(cls, o: dict[str, Any]) -> "Config":
        chargers = [c for c in o.get("chargers") or [] if c.get("entity")]
        energy = {k: _ids(o.get(f"energy_{k}")) for k in ENERGY_KEYS}
        flip = set(_ids(o.get("energy_flip")))
        for k in FLIP_KEYS:                 # the older switch for the whole field
            if o.get(f"{k}_invert"):
                flip |= set(energy[k])
        return cls(
            targets=[t for t in o.get("targets") or [] if t.split(".")[0] in DOMAINS],
            presets=list(o.get("presets") or [])[:6],
            energy=energy,
            flip=flip,
            meters={k: _ids(o.get(opt)) for k, opt in METERS.items() if _ids(o.get(opt))},
            car={k: o.get(f"car_{k}") or "" for k in CAR_KEYS},
            car_state=o.get("car_state") or "",
            chargers=chargers[:2],
            rooms={e: str(r) for e, r in (o.get("rooms") or {}).items() if r},
            energy_dashboard=bool(o.get("energy_dashboard")),
        )

    @property
    def has_energy(self) -> bool:
        return bool(self.energy.get("grid") or self.energy.get("gas_day") or self.meters or self.energy_dashboard)

    @property
    def has_car(self) -> bool:
        return bool(any(self.car.values()) or self.chargers)

    def watched(self) -> set[str]:
        """Every entity whose state the knob shows."""
        out = set(self.targets)
        out |= {e for ids in self.energy.values() for e in ids}
        out |= {e for e in self.car.values() if e}
        out |= {c["entity"] for c in self.chargers}
        if self.car_state:
            out.add(self.car_state)
        return out


# -------------------------------------------------------------------------- the lines ----
def _value(d: str, st: str | None, a: dict[str, Any]) -> str:
    if d == "scene":
        return "0"
    if st in UNKNOWN:
        return "-"
    if d == "light":
        return _s(_int(round(_float(a.get("brightness"), 255.0) / 2.55, 0))) if st == "on" else "0"
    if d == "cover":
        return _s(_int(round(_float(a.get("current_position"), 100.0 if st == "open" else 0.0), 0)))
    if d == "fan":
        return _s(_int(round(_float(a.get("percentage"), 100.0), 0))) if st == "on" else "0"
    if d == "media_player":
        return _s(_int(round(_float(a.get("volume_level"), 0.0) * 100, 0)))
    if d == "climate":
        return _s(_float(a.get("temperature"), "-"))
    return _s(_float(st, "-"))


def now_lines(i: int, d: str, st: str | None, a: dict[str, Any]) -> list[str]:
    """S, X and C for one device, from its state and attributes."""
    w = (a.get("hvac_action") or st) if d == "climate" else "scene" if d == "scene" else st
    out = [f"S {i} {_value(d, st, a)}", f"X {i} {_s(w).replace(' ', '_')[:12]}"]
    if d == "climate":
        out.append(f"C {i} {_s(_float(a.get('current_temperature'), '-'))}")
    return out


def _num(v: float) -> str:
    return _s(v)


def describe_lines(i: int, e: str, st: str | None, a: dict[str, Any], area: str | None,
                   presets: list[dict[str, Any]]) -> list[str]:
    """D, R and P: what a device is, sent on a sync."""
    d = e.split(".")[0]
    if d == "climate":
        lo, hi, step = _float(a.get("min_temp"), 7), _float(a.get("max_temp"), 35), _float(a.get("target_temp_step"), 0.5)
        unit = "°"
    elif d in ("number", "input_number"):
        lo, hi, step = _float(a.get("min"), 0), _float(a.get("max"), 100), _float(a.get("step"), 1)
        unit = (a.get("unit_of_measurement") or "-").replace(" ", "")
    else:
        lo, hi, step = 0, 1 if d == "scene" else 100, 1
        unit = "-" if d == "scene" else "%"
    name = (a.get("friendly_name") or e)[:24].strip()
    room = (area or a.get("group_name") or "")[:24].strip()
    out = [f"D {i} {_num(lo)} {_num(hi)} {_num(step)} {unit} {name}", f"R {i} {d}" + (f" {room}" if room else "")]
    if d == "cover" and presets:
        ps = []
        for p in presets:
            pos = p.get("position", "-")
            if isinstance(pos, dict):
                pos = pos.get(e, pos.get("default", "-"))
            if str(pos) == "-":
                ps.append("-")
            else:
                try:
                    ps.append(str(int(float(pos))) if not isinstance(pos, str) or "." in pos else str(int(pos)))
                except (TypeError, ValueError):
                    ps.append("0")
        out.append(f"P {i} " + " ".join(ps))
    return out


def energy_value(key: str, st: str | None, unit: str, invert: bool, day: int) -> str:
    v = _float(st)
    if v is None:
        return "-"
    if key.startswith("gas_"):
        base = unit.split("/")[0]
        v = v * (1000 if base == "m³" else 28.3168 if base == "ft³" else 1)
        v = v * 60 if unit.endswith("/min") else v
        v = v / day if key == "gas_avg" else v
        return _s(_int(round(v, 0)))
    if key.startswith("day_"):
        return _s(round(v / 1000 if unit == "Wh" else v * 1000 if unit == "MWh" else v, 1))
    v = v * 1000 if unit == "kW" else v
    v = -v if invert else v
    return _s(_int(round(v, 0)))


def car_value(key: str, st: str | None, unit: str, dc: str = "") -> str:
    if st in ("unavailable", "unknown", "none", "", None):
        return "-"
    low = st.lower()
    if key == "climate":                    # a climate entity's mode, or on/off
        return "0" if low in ("off", "false", "no") else "1"
    if key == "locked":                     # a lock; a binary sensor of class lock is on when unlocked
        if low in ("on", "true"):
            return "0" if dc == "lock" else "1"
        if low in ("off", "false"):         # TeslaMate's: off, which Home Assistant shows as Locked
            return "1" if dc == "lock" else "0"
        return "1" if low in ("locked", "locking") else "0"
    if key in ("charging", "plugged", "wish", "doors", "windows", "trunk", "frunk", "sentry") or key.startswith("door_"):
        return "1" if low in CAR_ON else "0"
    v = _float(st)
    if v is None:
        return "-"
    if key == "range":
        return _s(round(v * (1.609344 if unit == "mi" else 1), 1))
    if key == "power":
        return _s(round(v / (1000 if unit == "W" else 1), 1))
    if key in ("inside", "outside"):
        return _s(round((v - 32) * 5 / 9 if unit == "°F" else v, 1))
    if key.startswith("tyre_"):
        return _s(round(v * (0.0689476 if unit == "psi" else 0.01 if unit == "kPa" else 1), 1))
    return _s(_int(round(v, 0)))


class Renderer:
    """The lines for a config, from a World."""

    def __init__(self, config: Config, world: World):
        self.c, self.w = config, world

    def _st(self, e: str) -> tuple[str | None, dict[str, Any]]:
        s = self.w.state(e)
        return (s[0], s[1]) if s else ("unknown", {})

    def device(self, e: str) -> list[str]:
        i = self.c.targets.index(e)
        st, a = self._st(e)
        return now_lines(i, e.split(".")[0], st, a)

    def sync(self) -> list[str]:
        out = [f"V {PROTOCOL}", f"L {len(self.c.targets)}"]
        home = self.w.home()
        if home:
            out.append(f"H {home[0]:.4f} {home[1]:.4f}")
        for k, p in enumerate(self.c.presets):
            out.append(f"N {k} " + str(p.get("name", "?"))[:16].strip())
        for i, e in enumerate(self.c.targets):
            st, a = self._st(e)
            room = self.c.rooms.get(e)
            g = str(a.get("group_name") or "")
            name = str(a.get("friendly_name") or "")
            if room and g and name.lower().startswith(g.lower() + " "):   # a Hue scene moved to another room
                a = {**a, "friendly_name": name[len(g) + 1:]}               # without its Hue room's name
            out += describe_lines(i, e, st, a, room or self.w.area(e), self.c.presets)
            out += now_lines(i, e.split(".")[0], st, a)
        out += self.energy()
        out += self.car()
        out.append("Z")       # the sync is complete: the knob shows it now (older knobs skip it)
        return out

    def _power(self, key: str) -> str | None:
        """Power now: its sensors added up, in W ("-" while none has a value; None: no sensor)."""
        ids = self.c.energy.get(key) or []
        if not ids:
            return None
        total, any_ = 0.0, False
        for e in ids:
            st, a = self._st(e)
            v = _float(energy_value(key, st, a.get("unit_of_measurement") or "", e in self.c.flip and key in FLIP_KEYS,
                                    1))
            if v is not None:
                total, any_ = total + v, True
        return _s(_int(round(total, 0))) if any_ else "-"

    def energy(self) -> list[str]:
        if not self.c.has_energy:
            return []
        out = []
        today = getattr(self.w, "dashboard", None)
        power: dict[str, int] = {}
        for key in ENERGY_KEYS:
            ids = self.c.energy.get(key) or []
            if key in POWER_KEYS:
                v = self._power(key)
                if v is None and key == "home" and "grid" in power and (self.c.energy.get("solar")
                                                                        or self.c.energy.get("battery")):
                    v = _s(max(power["grid"] + power.get("solar", 0) + power.get("battery", 0), 0))  # all sides in
                if v is None:
                    continue
                if v != "-":
                    power[key] = int(v)
                out.append(f"E {key} " + v)
                continue
            if ids:
                st, a = self._st(ids[0])
                unit = a.get("unit_of_measurement") or ""
            elif today and today(key):
                st, unit = today(key)
            else:
                continue
            out.append(f"E {key} " + energy_value(key, st, unit, False, self.w.day_of_month()))
        if not any(l.startswith(("E grid", "E gas_day")) for l in out):
            return []                                       # nothing the knob's energy page shows
        return out

    def car(self) -> list[str]:
        if not self.c.has_car:
            return []
        out = []
        for key in CAR_KEYS:
            e = self.c.car.get(key)
            if not e:
                continue
            st, a = self._st(e)
            out.append(f"K {key} " + car_value(key, st, a.get("unit_of_measurement") or "",
                                                a.get("device_class") or ""))
        if self.c.car_state:
            st = str(self._st(self.c.car_state)[0]).lower().replace(" ", "_")
            out.append("T " + (st[:12] if st not in ("unavailable", "unknown") else "-"))
        out += self.chargers()
        return out

    def chargers(self, entity_id: str | None = None) -> list[str]:
        """The public chargers' J lines; with entity_id, only the ones that sensor feeds."""
        out = []
        for k, ch in enumerate(self.c.chargers):
            if entity_id is not None and ch["entity"] != entity_id:
                continue
            st, a = self._st(ch["entity"])
            n = _float(st, -1.0)
            name = ((ch.get("name") or "").strip() or a.get("friendly_name") or ch["entity"])[:24].strip()
            try:
                spots = int(ch.get("spots") or 2)
            except (TypeError, ValueError):
                spots = 2
            out.append(f"J {k} {_int(round(n, 0)) if n >= 0 else '-'} {spots} {name}")
        return out


# ------------------------------------------------------------------------- the writes ----
def pack(lines: Iterable[str], limit: int = WRITE_MAX) -> list[str]:
    """Lines into writes of up to `limit` bytes, "\\n" between them: a write per connection event."""
    out: list[str] = []
    cur, n = "", 0
    for line in lines:
        b = len(line.encode())
        if cur and n + 1 + b > limit:
            out.append(cur)
            cur, n = line, b
        else:
            cur, n = (cur + "\n" + line, n + 1 + b) if cur else (line, b)
    if cur:
        out.append(cur)
    return out


def _key(line: str) -> str:
    """What a line is about: "S 3", "K battery", "E grid"..."""
    return " ".join(line.split(" ", 2)[:2])


def clean_text(text: str, limit: int = MESSAGE_MAX) -> str:
    """One line of text, at most `limit` bytes, not cut inside a character."""
    t = " ".join(str(text).split())
    b = t.encode()[:limit]
    return b.decode(errors="ignore").strip()


# ------------------------------------------------------------- what the knob tells us ----
@dataclass
class Call:
    domain: str
    service: str
    entities: list[str]
    data: dict[str, Any] = field(default_factory=dict)


@dataclass
class Result:
    """What one message from the knob asks of Home Assistant."""
    lines: list[str] = field(default_factory=list)     # to send, in order
    calls: list[Call] = field(default_factory=list)
    events: list[tuple[str, dict[str, Any]]] = field(default_factory=list)   # for the event entity
    changed: bool = False                               # hello, sleep, bat: the entities' values
    then_car: bool = False                              # once the calls have run: the car's lines


def set_call(es: list[str], v: float) -> Call | None:
    """The blueprint's mapping from a knob turn to an action."""
    if not es:
        return None
    d = es[0].split(".")[0]
    if d == "scene":
        return Call("scene", "turn_on", es)
    if d == "light":                        # the knob sends a level once it rests: the lights fade there
        if v <= 0:
            return Call("light", "turn_off", es, {"transition": LIGHT_FADE})
        return Call("light", "turn_on", es, {"brightness_pct": int(round(v)), "transition": LIGHT_FADE})
    if d == "cover":                        # all the way: the open and close actions, as a remote does
        pos = int(round(v))
        if pos >= 100:
            return Call("cover", "open_cover", es)
        if pos <= 0:
            return Call("cover", "close_cover", es)
        return Call("cover", "set_cover_position", es, {"position": pos})
    if d == "fan":
        return Call("fan", "set_percentage", es, {"percentage": int(round(v))})
    if d == "media_player":
        return Call("media_player", "volume_set", es, {"volume_level": round(v / 100, 2)})
    if d == "climate":
        return Call("climate", "set_temperature", es, {"temperature": v})
    if d in ("number", "input_number"):
        return Call(d, "set_value", es, {"value": v})
    return None


class Session:
    """One knob, one connection at a time: what it was sent, and what it said about itself.

    Not thread-safe, not async: the caller feeds it messages and state changes in order, and
    sends what it returns.
    """

    def __init__(self, config: Config, world: World, now: Callable[[], float]):
        self.r = Renderer(config, world)
        self.config = config
        self.now = now
        self.sent: dict[str, str] = {}      # _key -> the line the knob has
        self.held: list[str] = []           # entities changed while the screen was off
        self.screen_on = True
        self.version: str | None = None
        self.protocol: int | None = None
        self.boot: str | None = None        # the knob's token for this boot (hello): new = it restarted
        self.reset: str | None = None       # why it started: power, restart, crash, watchdog, ...
        self.battery: int | None = None
        self.external: bool | None = None
        self.charging: bool | None = None
        self.last_seen: float | None = None
        self.last_lines: list[str] = []     # for diagnostics

    # --- the connection ---
    def connected(self) -> None:
        """A new connection: the knob asks for a sync anyway; until then it is sent nothing held."""
        self.sent.clear()
        self.held.clear()
        self.screen_on = True

    def reconfigure(self, config: Config) -> list[str]:
        self.config = config
        self.r = Renderer(config, self.r.w)
        return self.sync()

    def sync(self) -> list[str]:
        lines = self.r.sync()
        self.sent = {_key(l): l for l in lines}
        self.held.clear()
        return self._out(lines)

    def resync(self) -> list[str]:
        """A sync if the knob's lines would differ (an area renamed, say), else nothing."""
        lines = self.r.sync()
        if {_key(l): l for l in lines} == self.sent:
            return []
        self.sent = {_key(l): l for l in lines}
        return self._out(lines)

    def car_lines(self) -> list[str]:
        """The car's lines as they are now (after a wish has been switched)."""
        return self._out(self._sent(self.r.car()))

    def _sent(self, lines: list[str]) -> list[str]:
        """Lines going out whole (an answer to "energy" or "car"): what the knob has from now."""
        for l in lines:
            self.sent[_key(l)] = l
        return lines

    def _out(self, lines: list[str]) -> list[str]:
        if lines:
            self.last_lines = (self.last_lines + lines)[-60:]
        return lines

    def _fresh(self, lines: list[str]) -> list[str]:
        """The lines the knob doesn't have yet; remembered as sent."""
        out = [l for l in lines if self.sent.get(_key(l)) != l]
        for l in out:
            self.sent[_key(l)] = l
        return out

    # --- Home Assistant changed something ---
    def _changed_lines(self, entity_id: str) -> list[str]:
        """What an entity's state shows on the knob: a device's lines, or a charger's."""
        lines = self.r.device(entity_id) if entity_id in self.config.targets else []
        return lines + self.r.chargers(entity_id)

    def state_changed(self, entity_id: str, urgent: bool = False) -> list[str]:
        """The lines a device's or a charger's change alters: now if the screen is on, else on
        waking. The energy and the car change all the time: the knob asks for them."""
        lines = self._changed_lines(entity_id)
        if not lines:
            return []
        if not self.screen_on and not urgent:
            if entity_id not in self.held:
                self.held.append(entity_id)
            return []
        return self._out(self._fresh(lines))

    def message(self, text: str) -> list[str]:
        t = clean_text(text)
        return self._out([f"M {t}" if t else "M"])

    def find(self) -> list[str]:
        return self._out(["F"])

    def update(self) -> list[str]:
        return self._out(["U"])

    # --- the knob said something ---
    def handle(self, payload: str) -> Result:
        self.last_seen = self.now()
        words = payload.strip().split(" ")
        verb = words[0] if words else ""
        res = Result()
        if verb == "set" and len(words) >= 3:
            es = []
            for s in words[1].split(","):
                try:
                    k = int(s)
                except ValueError:
                    continue
                if 0 <= k < len(self.config.targets):
                    es.append(self.config.targets[k])
            v = _float(words[2], 0.0)
            call = set_call(es, v)
            if call:
                res.calls.append(call)
                res.events.append(("turned", {"entities": es, "value": v}))
        elif verb == "sync":
            res.lines = self.sync()
        elif verb == "energy":
            res.lines = self._out(self._sent(self.r.energy()))
        elif verb == "car":
            res.lines = self._out(self._sent(self.r.car()))
        elif verb == "wish" and len(words) >= 2:
            on = words[1] == "1"
            wish = self.config.car.get("wish")
            if wish:
                res.calls.append(Call("homeassistant", "turn_on" if on else "turn_off", [wish]))
            res.events.append(("wish_on" if on else "wish_off", {}))
            res.then_car = True   # the knob shows its guess until these come: after the switch, not before
        elif verb == "hello" and len(words) >= 3:
            self.version = words[1]
            try:
                self.protocol = int(words[2])
            except ValueError:
                self.protocol = None
            if len(words) >= 4:                # older knobs send no token
                boot, reset = words[3], words[4] if len(words) >= 5 else "other"
                if self.boot is not None and boot != self.boot:
                    res.events.append(("restarted", {"reason": reset, "planned": reset in PLANNED_RESETS}))
                self.boot, self.reset = boot, reset
            res.changed = True
        elif verb == "sleep":
            self.screen_on = False
            res.events.append(("slept", {}))
            res.changed = True
        elif verb == "wake":
            self.screen_on = True
            held, self.held = self.held, []
            lines: list[str] = []
            for e in held:
                lines += self._fresh(self._changed_lines(e))
            res.lines = self._out(lines)
            res.events.append(("woke", {}))
            res.changed = True
        elif verb == "bat" and len(words) >= 4:
            try:
                self.battery = max(0, min(100, int(words[1])))
                self.external, self.charging = words[2] == "1", words[3] == "1"
                res.changed = True
            except ValueError:
                pass
        return res

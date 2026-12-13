"""Guesses for the setup, without Home Assistant: which of a car's entities is which, which scenes
belong to a room, and what the energy dashboard already knows.

The config flow gathers the facts (the registries, the states, the energy preferences) and asks
here; tests/integration_test.py checks the guesses with made-up cars and dashboards.
"""
from __future__ import annotations

from dataclasses import dataclass
import re
from typing import Any, Iterable

ROOM_DOMAINS = ("light", "cover", "climate", "fan", "media_player", "scene")   # a room's devices, in this order


@dataclass
class Ent:
    """One entity, as far as the guesses need it."""
    entity_id: str
    name: str = ""                 # its name in the registry, or its friendly name
    device_class: str = ""
    translation_key: str = ""
    unit: str = ""

    @property
    def domain(self) -> str:
        return self.entity_id.split(".")[0]

    def words(self) -> str:
        """Its entity id, name and translation key as _words_, to look for keywords in."""
        text = " ".join((self.entity_id.split(".", 1)[-1], self.name, self.translation_key)).lower()
        return "_" + "_".join(w for w in re.split(r"[^a-z0-9]+", text) if w) + "_"


def norm(name: str | None) -> str:
    """A room's name, for matching: case, spaces and punctuation left out."""
    return re.sub(r"[^a-z0-9]", "", (name or "").lower())


# ------------------------------------------------------------------------------ the car ----
# per field: the domains it may be (better first), a device class that settles it, the keywords
# (better first) and words that rule an entity out
_TYRE = ("tpms", "tyre", "tire", "pressure")
_NOT_DOOR = ("window", "lock", "trunk", "frunk", "charge", "port", "seat", "heater", "mirror", "handle")
CAR_RULES: dict[str, dict[str, Any]] = {
    "battery": {"domains": ("sensor",), "dc": "battery", "unit": "%",
                "words": ("battery_level", "state_of_charge", "soc", "battery"),
                "not": ("range", "heater", "limit", "target", "voltage", "temperature", "power", "capacity",
                        "charge_energy", "phone", "key", "12v")},
    "limit": {"domains": ("number", "sensor"), "unit": "%",
              "words": ("charge_limit", "charge_limit_soc", "charging_limit", "target_soc", "target_state_of_charge",
                        "charge_target", "limit")},
    "range": {"domains": ("sensor",), "dc": "distance",
              "words": ("battery_range", "est_battery_range", "estimated_range", "electric_range", "range"),
              "not": ("ideal", "odometer", "mileage")},
    "power": {"domains": ("sensor",), "dc": "power",
              "words": ("charger_power", "charging_power", "charge_power", "charge_rate", "power"),
              "not": ("climate", "heater", "drive", "battery_power")},
    "charging": {"domains": ("binary_sensor", "sensor", "switch"), "dc": "battery_charging",
                 "words": ("charging", "charging_state", "charge_state", "charger"),
                 "not": ("limit", "power", "rate", "current", "voltage", "cable", "port", "energy", "time", "amps")},
    "plugged": {"domains": ("binary_sensor", "sensor"), "dc": "plug",
                "words": ("plugged_in", "plugged", "charge_cable", "charger_connected", "cable", "plug"),
                "not": ("lock", "latch", "door")},
    "inside": {"domains": ("sensor",), "dc": "temperature",
               "words": ("inside_temp", "inside_temperature", "interior", "cabin", "inside", "inner"),
               "not": ("battery", "outside", "exterior")},
    "outside": {"domains": ("sensor",), "dc": "temperature",
                "words": ("outside_temp", "outside_temperature", "exterior", "outside", "ambient", "outdoor"),
                "not": ("battery", "inside", "interior")},
    "climate": {"domains": ("climate", "switch", "binary_sensor"),
                "words": ("climate", "hvac", "preconditioning", "air_conditioning"),
                "not": ("seat", "steering", "defrost", "keeper", "dog", "camp")},
    "locked": {"domains": ("lock", "binary_sensor"), "dc": "lock",
               "words": ("lock", "locked", "door_lock", "doors_locked"),
               "not": ("charge", "cable", "port", "child", "speed")},
    "doors": {"domains": ("binary_sensor", "sensor"), "dc": "door",
              "words": ("doors", "door"),
              "not": ("trunk", "frunk", "port", "charge", "lock", "boot", "hood", "tailgate", "window",
                      "front", "rear", "driver", "passenger", "left", "right")},
    # one door each; the driver's side is the left (Tesla Fleet: df pf dr pr; TeslaMate:
    # driver_front_door_open ...)
    "door_fl": {"domains": ("binary_sensor", "sensor"), "dc": "door", "need": ("door", "df"),
                "words": ("front_driver_door", "driver_front_door", "front_left_door", "left_front_door",
                          "front_driver", "driver_front", "front_left", "df"),
                "not": _NOT_DOOR},
    "door_fr": {"domains": ("binary_sensor", "sensor"), "dc": "door", "need": ("door", "pf"),
                "words": ("front_passenger_door", "passenger_front_door", "front_right_door", "right_front_door",
                          "front_passenger", "passenger_front", "front_right", "pf"),
                "not": _NOT_DOOR},
    "door_rl": {"domains": ("binary_sensor", "sensor"), "dc": "door", "need": ("door", "dr"),
                "words": ("rear_driver_door", "driver_rear_door", "rear_left_door", "left_rear_door",
                          "rear_driver", "driver_rear", "rear_left", "dr"),
                "not": _NOT_DOOR},
    "door_rr": {"domains": ("binary_sensor", "sensor"), "dc": "door", "need": ("door", "pr"),
                "words": ("rear_passenger_door", "passenger_rear_door", "rear_right_door", "right_rear_door",
                          "rear_passenger", "passenger_rear", "rear_right", "pr"),
                "not": _NOT_DOOR},
    "windows": {"domains": ("binary_sensor", "sensor", "cover"), "dc": "window",
                "words": ("windows", "window"),
                "not": ("sunroof", "heater", "defrost", "front", "rear", "driver", "passenger", "left", "right")},
    "trunk": {"domains": ("cover", "binary_sensor", "sensor"),
              "words": ("rear_trunk", "trunk", "boot", "tailgate", "liftgate"),
              "not": ("frunk", "front")},
    "frunk": {"domains": ("cover", "binary_sensor", "sensor"),
              "words": ("frunk", "front_trunk", "bonnet", "hood")},
    "sentry": {"domains": ("switch", "binary_sensor", "sensor"), "words": ("sentry", "sentry_mode", "guard")},
    "tyre_fl": {"domains": ("sensor",), "dc": "pressure", "words": ("front_left", "fl", "frontleft", "lf"),
                "need": _TYRE},
    "tyre_fr": {"domains": ("sensor",), "dc": "pressure", "words": ("front_right", "fr", "frontright", "rf"),
                "need": _TYRE},
    "tyre_rl": {"domains": ("sensor",), "dc": "pressure", "words": ("rear_left", "rl", "rearleft", "lr", "back_left"),
                "need": _TYRE},
    "tyre_rr": {"domains": ("sensor",), "dc": "pressure",
                "words": ("rear_right", "rr", "rearright", "back_right"), "need": _TYRE},
    "state": {"domains": ("sensor",),
              "words": ("car_state", "vehicle_state$", "shift_state", "state$", "status$"),
              "not": ("charg", "charging", "charge", "door", "lock", "window", "trunk", "frunk", "sentry", "climate",
                      "tpms", "software", "update", "battery")},
}
CAR_FIELDS = tuple(CAR_RULES)       # car_<field> in the options; "state" is car_state


def _has(words: str, kw: str) -> bool:
    return f"_{kw}_" in words


def car_score(field: str, e: Ent) -> int:
    """How well an entity fits a car field: 0 is not at all."""
    r = CAR_RULES[field]
    if e.domain not in r["domains"]:
        return 0
    w = e.words()
    if any(_has(w, x) for x in r.get("not", ())):
        return 0
    if r.get("need") and not any(_has(w, x) for x in r["need"]):
        return 0
    if r.get("need") and r.get("dc") and e.device_class not in ("", r["dc"]):
        return 0
    score = 0
    own = Ent(e.entity_id, e.name).words()          # its id and name, without the translation key
    for k, kw in enumerate(r["words"]):
        # "state$": only as the last word of its id or name (an odometer's key says vehicle_state too)
        hit = (own.endswith(f"_{kw[:-1]}_") or Ent(e.name).words().endswith(f"_{kw[:-1]}_")) \
            if kw.endswith("$") else _has(w, kw)
        if hit:
            score = max(score, 20 - k)
    dc = r.get("dc")
    if dc and e.device_class == dc:
        score += 15 if score else 8      # a battery sensor named "Battery" or just of class battery
    elif dc and e.device_class and score and field not in ("charging", "plugged", "locked", "sentry", "climate"):
        return 0                          # a temperature sensor for the range: no
    if not score:
        return 0
    if r.get("unit") and e.unit and e.unit != r["unit"]:
        return 0
    return score + (len(r["domains"]) - r["domains"].index(e.domain))   # the better domain first


def suggest_car(entities: Iterable[Ent]) -> dict[str, str]:
    """The car's fields from one car's entities: each field its best entity, each entity once."""
    ents = list(entities)
    scored = sorted(((car_score(f, e), f, e.entity_id) for f in CAR_FIELDS for e in ents), reverse=True)
    out: dict[str, str] = {}
    used: set[str] = set()
    for s, f, eid in scored:
        if s <= 0 or f in out or eid in used:
            continue
        out[f] = eid
        used.add(eid)
    return out


def car_likeness(entities: Iterable[Ent]) -> int:
    """How much a device looks like a car: the fields its entities fill, the telling ones twice."""
    found = suggest_car(entities)
    telling = ("range", "limit", "plugged", "trunk", "frunk", "tyre_fl", "tyre_rr", "charging")
    return len(found) + sum(1 for f in telling if f in found)


# ---------------------------------------------------------------------------- a room ----
def room_order(entity_ids: Iterable[str]) -> list[str]:
    """A room's devices the way the knob shows them best: lights first, scenes last."""
    def key(e: str) -> tuple[int, str]:
        d = e.split(".")[0]
        return (ROOM_DOMAINS.index(d) if d in ROOM_DOMAINS else len(ROOM_DOMAINS), e)
    return sorted(dict.fromkeys(entity_ids), key=key)


def scene_in_room(attrs: dict[str, Any], room: str, aliases: Iterable[str] = ()) -> bool:
    """A Hue scene (or any with a group_name) whose room or zone is this one."""
    g = norm(attrs.get("group_name"))
    return bool(g) and g in {norm(room), *(norm(a) for a in aliases)}


def place_room(targets: list[str], room_of: dict[str, str], room: str, chosen: list[str],
               domain: str | None = None) -> list[str]:
    """Targets with a room's devices (of one domain, if given) replaced by the chosen ones, where the
    first of them was; else after the room's last device; else at the end.
    room_of: each target's room as the knob will show it."""
    key = norm(room)
    in_room = [t for t in targets if norm(room_of.get(t)) == key]
    mine = [t for t in in_room if domain is None or t.split(".")[0] == domain]
    rest = [t for t in targets if t not in mine and t not in chosen]
    if mine:
        at = len([t for t in targets[:targets.index(mine[0])] if t in rest])
    elif in_room and in_room[-1] in rest:
        at = rest.index(in_room[-1]) + 1
    else:
        at = len(rest)
    return rest[:at] + list(dict.fromkeys(chosen)) + rest[at:]


def suggest_wish(entities: Iterable[Ent]) -> str:
    """The charge-wish switch, if there is one that says so."""
    for e in entities:
        w = e.words()
        if e.domain in ("input_boolean", "switch") and any(_has(w, k) for k in ("wish", "laadwens", "charge_wish",
                                                                                  "charge_request")):
            return e.entity_id
    return ""


# ------------------------------------------------------------------------ curtain groups ----
def cover_positions(presets: list[dict[str, Any]], values: dict[str, dict[str, Any]],
                    drop: Iterable[str] = ()) -> list[dict[str, Any]]:
    """Presets with each cover at its own position per preset: values[cover][preset name]. A value
    left empty, or the same as the preset's default, needs no entry of its own. Covers in drop are
    forgotten. A preset no cover differs in is one number again."""
    out = []
    for p in presets:
        pos = p.get("position", "-")
        d = dict(pos) if isinstance(pos, dict) else {"default": pos}
        for c in list(d):
            if c in drop or c in values:
                del d[c]
        for c, per in values.items():
            v = per.get(str(p.get("name")))
            if v in (None, ""):
                continue
            v = int(float(v))
            if str(v) != str(d.get("default")):
                d[c] = v
        out.append({**p, "position": d["default"] if set(d) == {"default"} else d})
    return out


def cover_position(preset: dict[str, Any], cover: str) -> Any:
    """Where a cover goes in a preset: its own position, else the preset's default ("-": stays)."""
    pos = preset.get("position", "-")
    if not isinstance(pos, dict):
        return pos
    return pos.get(cover, pos.get("default", "-"))


# ------------------------------------------------------------------------ the energy page ----
def energy_from_dashboard(prefs: dict[str, Any] | None) -> dict[str, Any]:
    """Fields from the energy dashboard's preferences: its power sensors (energy_grid and so on,
    with grid_invert and battery_invert), and the meters the knob's daily values come from
    (meters: day key -> statistic ids, added up since midnight; gas_avg since the 1st)."""
    out: dict[str, Any] = {}
    meters: dict[str, list[str]] = {"day_in": [], "day_out": [], "day_solar": [], "bat_in": [], "bat_out": [],
                                    "gas_day": []}
    for src in (prefs or {}).get("energy_sources") or []:
        t = src.get("type")
        if t == "grid":
            meters["day_in"] += [f["stat_energy_from"] for f in src.get("flow_from") or [] if f.get("stat_energy_from")]
            meters["day_out"] += [f["stat_energy_to"] for f in src.get("flow_to") or [] if f.get("stat_energy_to")]
            if src.get("stat_energy_from"):          # the newer one-meter form
                meters["day_in"].append(src["stat_energy_from"])
            if src.get("stat_energy_to"):
                meters["day_out"].append(src["stat_energy_to"])
            rate = _rate(src.get("power_config"), src.get("stat_rate"))
            for p in src.get("power") or []:
                rate = rate or _rate(p.get("power_config"), p.get("stat_rate"))
            if rate and "energy_grid" not in out:
                out["energy_grid"], out["grid_invert"] = rate
        elif t == "solar":
            if src.get("stat_energy_from"):
                meters["day_solar"].append(src["stat_energy_from"])
            if src.get("stat_rate") and "energy_solar" not in out:
                out["energy_solar"] = src["stat_rate"]
        elif t == "battery":
            if src.get("stat_energy_from"):
                meters["bat_out"].append(src["stat_energy_from"])
            if src.get("stat_energy_to"):
                meters["bat_in"].append(src["stat_energy_to"])
            rate = _rate(src.get("power_config"), src.get("stat_rate"))
            if rate and "energy_battery" not in out:
                out["energy_battery"], out["battery_invert"] = rate
        elif t == "gas":
            if src.get("stat_energy_from"):
                meters["gas_day"].append(src["stat_energy_from"])
    out["meters"] = {k: list(dict.fromkeys(v)) for k, v in meters.items() if v}
    return out


def _rate(config: dict[str, Any] | None, stat_rate: str | None) -> tuple[str, bool] | None:
    """A power sensor the knob can read as it is: one sensor, maybe the other way round. A pair
    (from and to in two sensors) it can't."""
    c = config or {}
    if c.get("stat_rate"):
        return c["stat_rate"], False
    if c.get("stat_rate_inverted"):
        return c["stat_rate_inverted"], True
    if stat_rate:
        return stat_rate, False
    return None


def day_values(changes: dict[str, float | None]) -> dict[str, float]:
    """The knob's daily values from the meters' changes since midnight (kWh), house = what came in
    from the grid, solar and the battery, less what went out."""
    out = {k: v for k, v in changes.items() if k in ("day_in", "day_out", "day_solar") and v is not None}
    if "day_in" in out:
        home = (out["day_in"] + out.get("day_solar", 0.0) - out.get("day_out", 0.0)
                + (changes.get("bat_out") or 0.0) - (changes.get("bat_in") or 0.0))
        out["day_home"] = max(home, 0.0)
    return out


def home_power(grid: float | None, solar: float | None, battery: float | None) -> float | None:
    """The house's power from the grid (in +), solar and the battery (discharging +), in W."""
    if grid is None:
        return None
    return max(grid + (solar or 0.0) + (battery or 0.0), 0.0)

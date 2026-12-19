"""Set a knob up: found over Bluetooth by its service, then the rooms and devices it controls.

The options are a menu: a room at a time (its area's devices and Hue scenes found for it), curtain
groups (covers from anywhere as one room's curtains, a position per preset), the car (its entities
guessed from the car's device), energy (filled in from SolarEdge Modbus Multi, Marstek batteries or
the energy dashboard) and the full device list.
Saving applies them to the knob at once, over the same connection.
"""
from __future__ import annotations

from typing import Any

import voluptuous as vol

from homeassistant.components.bluetooth import BluetoothServiceInfoBleak, async_discovered_service_info
from homeassistant.config_entries import ConfigEntry, ConfigFlow, ConfigFlowResult, OptionsFlow
from homeassistant.core import HomeAssistant, callback
from homeassistant.data_entry_flow import section
from homeassistant.helpers import area_registry as ar, device_registry as dr, entity_registry as er
from homeassistant.helpers import selector as sel

from .const import CONF_ADDRESS, CONF_PRESETS, CONF_TARGETS, DEFAULT_PRESETS, DOMAIN, SERVICE_UUID
from .dashboard import async_prefs
from .protocol import CAR_KEYS, DOMAINS
from .suggest import (
    ROOM_DOMAINS,
    Ent,
    car_likeness,
    cover_position,
    cover_positions,
    ENERGY_METERS,
    ENERGY_POWER,
    SOURCES,
    energy_from_dashboard,
    energy_from_marstek,
    energy_from_solaredge,
    energy_guess,
    gas_flow,
    norm,
    place_room,
    room_order,
    scene_in_room,
    suggest_car,
    suggest_wish,
)

TARGETS = sel.EntitySelector(sel.EntitySelectorConfig(domain=list(DOMAINS), multiple=True))
COVERS = sel.EntitySelector(sel.EntitySelectorConfig(domain=["cover"], multiple=True))
AREA = sel.AreaSelector(sel.AreaSelectorConfig())
AREAS = sel.AreaSelector(sel.AreaSelectorConfig(multiple=True))
DEVICE = sel.DeviceSelector(sel.DeviceSelectorConfig())
SENSOR = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"]))
SENSORS = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"], multiple=True))
POWER = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"], device_class=["power"], multiple=True))
METER = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"], device_class=["energy"], multiple=True))
GAS = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"], device_class=["gas"], multiple=True))
STATE = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor", "binary_sensor", "input_boolean", "switch"]))
WISH = sel.EntitySelector(sel.EntitySelectorConfig(domain=["input_boolean", "switch"]))
SPOTS = sel.NumberSelector(sel.NumberSelectorConfig(min=1, max=4, step=1, mode=sel.NumberSelectorMode.BOX))
POSITION = sel.NumberSelector(sel.NumberSelectorConfig(min=0, max=100, step=1, unit_of_measurement="%",
                                                       mode=sel.NumberSelectorMode.SLIDER))
PERCENT = sel.NumberSelector(sel.NumberSelectorConfig(min=0, max=100, step=1, unit_of_measurement="%",
                                                      mode=sel.NumberSelectorMode.BOX))
TEXT = sel.TextSelector()
BOOL = sel.BooleanSelector()

OPEN = sel.EntitySelector(sel.EntitySelectorConfig(domain=["binary_sensor", "cover", "sensor"]))
CAR_SELECTORS = {"battery": SENSOR,
                 "limit": sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor", "number"])),
                 "range": SENSOR, "power": SENSOR,
                 "charging": STATE, "plugged": STATE, "wish": WISH,
                 "inside": SENSOR, "outside": SENSOR,
                 "climate": sel.EntitySelector(sel.EntitySelectorConfig(
                     domain=["climate", "switch", "binary_sensor", "sensor"])),
                 "locked": sel.EntitySelector(sel.EntitySelectorConfig(domain=["lock", "binary_sensor", "sensor"])),
                 "doors": OPEN, "windows": OPEN, "trunk": OPEN, "frunk": OPEN, "sentry": STATE,
                 "tyre_fl": SENSOR, "tyre_fr": SENSOR, "tyre_rl": SENSOR, "tyre_rr": SENSOR}
NEW_GROUP = "+new"
PRESETS_MAX = 6
CAR_GROUPS = {"openings": ("doors", "door_fl", "door_fr", "door_rl", "door_rr", "windows", "trunk", "frunk",
                          "sentry"),
              "tyres": ("tyre_fl", "tyre_fr", "tyre_rl", "tyre_rr")}
CAR_FOLDED = {f for g in CAR_GROUPS.values() for f in g}
CAR_LIKE = 6           # at first setup, a device this car-like is taken for the car without asking
CAR_HINT = 3           # in the options, one this car-like is offered


ENERGY_LEGACY = {"energy_day_in": "meter_in", "energy_day_out": "meter_out", "energy_day_solar": "meter_solar",
                 "energy_gas_day": "meter_gas"}      # sensors of today's totals, from before the meters
ENERGY_OLD = ("energy_day_home", "energy_gas_avg", "grid_invert", "battery_invert", "energy_dashboard")
SOURCE_NAMES = {"found": "Everything found", "solaredge": "SolarEdge Modbus Multi", "marstek": "Marstek",
                "dashboard": "The energy dashboard"}


def _ids(v: Any) -> list[str]:
    """One entity or a list of them, as a list."""
    if isinstance(v, str):
        return [v] if v else []
    return [str(e) for e in v or [] if e]


def _flat(user_input: dict[str, Any]) -> dict[str, Any]:
    """A form's answers with its sections' answers taken out of them."""
    out: dict[str, Any] = {}
    for k, v in user_input.items():
        if isinstance(v, dict):
            out.update(v)
        else:
            out[k] = v
    return out


def energy_settings(opts: dict[str, Any], found: dict[str, dict[str, Any]]) -> dict[str, Any]:
    """The energy settings as the form shows them: power sensors as lists, energy_flip, meters. From
    before: an invert switch per field, today's totals as sensors or from the energy dashboard."""
    out: dict[str, Any] = {k: _ids(opts.get(k)) for k in ENERGY_POWER + ENERGY_METERS + ("energy_flip",)}
    for k in ("grid", "battery"):
        if opts.get(f"{k}_invert"):
            out["energy_flip"] += [e for e in out[f"energy_{k}"] if e not in out["energy_flip"]]
    for old, new in ENERGY_LEGACY.items():
        if opts.get(old) and not out[new]:
            out[new] = [opts[old]]
    if opts.get("energy_dashboard"):
        for k in ENERGY_METERS:
            out[k] = out[k] or list((found.get("dashboard") or {}).get(k, []))
    out["energy_gas_rate"] = opts.get("energy_gas_rate") or ""
    return out


def _knob(info: BluetoothServiceInfoBleak) -> bool:
    return SERVICE_UUID in [u.lower() for u in info.service_uuids]


def _opt(key: str, current: dict[str, Any], suggest: Any = None, blank: bool = True) -> vol.Optional:
    """An optional field that shows its current value and can be cleared. One never filled in (or
    in a section still blank) shows the suggestion instead; one cleared on purpose stays clear."""
    v = current.get(key)
    if v in (None, "", []) and (blank or key not in current):
        v = suggest
    return vol.Optional(key, description={"suggested_value": v} if v not in (None, "", []) else None)


def _ordered(entities: list[str]) -> sel.EntitySelector:
    """A list of these entities to drag into order; where Home Assistant can't drag (before
    reorder came), taking one out and adding it again puts it last."""
    config = sel.EntitySelectorConfig(include_entities=entities, multiple=True)
    try:
        return sel.EntitySelector({**config, "reorder": True})
    except vol.Invalid:
        return sel.EntitySelector(config)


# ------------------------------------------------------------------ what Home Assistant has ----
class Facts:
    """The registries and states, asked the way the setup needs them."""

    def __init__(self, hass: HomeAssistant) -> None:
        self.hass = hass
        self.ents = er.async_get(hass)
        self.devs = dr.async_get(hass)
        self.areas = ar.async_get(hass)

    def ent(self, entity_id: str) -> Ent:
        r = self.ents.async_get(entity_id)
        s = self.hass.states.get(entity_id)
        a = s.attributes if s else {}
        dev = self.devs.async_get(r.device_id) if r and r.device_id else None
        return Ent(entity_id, (r and (r.name or r.original_name)) or a.get("friendly_name") or "",
                   (r and (r.device_class or r.original_device_class)) or a.get("device_class") or "",
                   (r and r.translation_key) or "",
                   (r and r.unit_of_measurement) or a.get("unit_of_measurement") or "",
                   (r and r.platform) or "", (r and r.unique_id) or "", (r and r.device_id) or "",
                   (dev and dev.hw_version) or "")

    def area_id(self, entity_id: str) -> str | None:
        r = self.ents.async_get(entity_id)
        if not r:
            return None
        if r.area_id:
            return r.area_id
        dev = self.devs.async_get(r.device_id) if r.device_id else None
        return dev.area_id if dev else None

    def area_name(self, area_id: str | None) -> str:
        a = self.areas.async_get_area(area_id) if area_id else None
        return a.name if a else ""

    def natural_room(self, entity_id: str) -> str:
        """The room the knob shows a device in by itself: its area, else its Hue room."""
        name = self.area_name(self.area_id(entity_id))
        if name:
            return name
        s = self.hass.states.get(entity_id)
        return str(s.attributes.get("group_name") or "") if s else ""

    def room_of(self, opts: dict[str, Any]) -> dict[str, str]:
        rooms = opts.get("rooms") or {}
        return {t: rooms.get(t) or self.natural_room(t) for t in opts.get(CONF_TARGETS) or []}

    def in_area(self, area_id: str) -> list[str]:
        """An area's devices the knob can control, and the scenes for it: the area's own and the
        Hue scenes of the Hue room or zone with its name."""
        area = self.areas.async_get_area(area_id)
        if not area:
            return []
        out = []
        for r in self.ents.entities.values():
            if r.domain in ROOM_DOMAINS and not r.disabled_by and not r.hidden_by and not r.entity_category \
                    and self.area_id(r.entity_id) == area_id:
                out.append(r.entity_id)
        for s in self.hass.states.async_all("scene"):
            if s.entity_id not in out and not self.area_id(s.entity_id) \
                    and scene_in_room(s.attributes, area.name, area.aliases or ()):
                out.append(s.entity_id)
        return room_order(out)

    def device_ents(self, device_id: str) -> list[Ent]:
        return [self.ent(r.entity_id) for r in er.async_entries_for_device(self.ents, device_id)
                if not r.disabled_by]

    def best_car(self) -> tuple[str | None, int]:
        """The device that looks most like a car, and how much."""
        best, score = None, 0
        by_dev: dict[str, list[Ent]] = {}
        for r in self.ents.entities.values():
            if r.device_id and not r.disabled_by and r.platform != DOMAIN:
                by_dev.setdefault(r.device_id, []).append(self.ent(r.entity_id))
        for dev, ents in by_dev.items():
            s = car_likeness(ents)
            if s > score:
                best, score = dev, s
        return best, score

    def car(self, device_id: str | None) -> dict[str, str]:
        """car_<field> (and car_state) for a car's device, and the charge wish if one says so."""
        out = {}
        if device_id:
            for f, e in suggest_car(self.device_ents(device_id)).items():
                out["car_state" if f == "state" else f"car_{f}"] = e
        wish = suggest_wish(self.ent(s.entity_id) for s in self.hass.states.async_all(["input_boolean", "switch"]))
        if wish:
            out["car_wish"] = wish
        return out

    async def energy(self) -> dict[str, dict[str, Any]]:
        """The energy settings each source would give (SOURCES), the ones that have any."""
        ents = [self.ent(r.entity_id) for r in self.ents.entities.values()
                if r.platform in ("solaredge_modbus_multi", "marstek") and not r.disabled_by]
        found = {"solaredge": energy_from_solaredge(ents), "marstek": energy_from_marstek(ents),
                 "dashboard": energy_from_dashboard(await async_prefs(self.hass))}
        for d in found.values():                  # the gas meter's flow, from the same device
            for m in d.get("meter_gas", []):
                r = self.ents.async_get(m)
                flow = gas_flow(self.ent(m), self.device_ents(r.device_id)) if r and r.device_id else ""
                if flow:
                    d["energy_gas_rate"] = [flow]
                    break
        return {k: v for k, v in found.items() if v}

    def add_room(self, opts: dict[str, Any], room: str, chosen: list[str]) -> None:
        """A room's devices into the targets: in the room's place, the room's name kept for those
        (a Hue scene, a device from elsewhere) that wouldn't be in it by themselves."""
        old = list(opts.get(CONF_TARGETS) or [])
        opts[CONF_TARGETS] = place_room(old, self.room_of(opts), room, chosen)
        rooms = dict(opts.get("rooms") or {})
        for e in old:
            if e not in opts[CONF_TARGETS]:
                rooms.pop(e, None)
        for e in chosen:
            if norm(self.natural_room(e)) == norm(room):
                rooms.pop(e, None)
            else:
                rooms[e] = room
        opts["rooms"] = rooms


async def _first_guesses(hass: HomeAssistant) -> dict[str, Any]:
    """What a new knob starts with besides its devices: energy from what is there (an inverter, home
    batteries, the energy dashboard), the car if one is plainly there."""
    facts = Facts(hass)
    out: dict[str, Any] = energy_guess(await facts.energy())
    if out.get("energy_gas_rate"):
        out["energy_gas_rate"] = out["energy_gas_rate"][0]
    dev, score = facts.best_car()
    if dev and score >= CAR_LIKE:
        out["car_device"] = dev
        out.update(facts.car(dev))
    return out


# ------------------------------------------------------------------------------ the flow ----
class KnobConfigFlow(ConfigFlow, domain=DOMAIN):
    VERSION = 1

    def __init__(self) -> None:
        self._info: BluetoothServiceInfoBleak | None = None
        self._found: dict[str, str] = {}

    async def async_step_bluetooth(self, discovery_info: BluetoothServiceInfoBleak) -> ConfigFlowResult:
        await self.async_set_unique_id(discovery_info.address)
        self._abort_if_unique_id_configured()
        self._info = discovery_info
        self.context["title_placeholders"] = {"name": discovery_info.name or discovery_info.address}
        return await self.async_step_confirm()

    async def async_step_confirm(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        assert self._info
        if user_input is not None:
            return await self.async_step_devices()
        self._set_confirm_only()
        return self.async_show_form(step_id="confirm", description_placeholders={
            "name": self._info.name or self._info.address, "address": self._info.address})

    async def async_step_user(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            address = user_input[CONF_ADDRESS]
            await self.async_set_unique_id(address, raise_on_progress=False)
            self._abort_if_unique_id_configured()
            self._info = next((i for i in async_discovered_service_info(self.hass, connectable=True)
                               if i.address == address), None)
            if self._info is None:                  # gone since the list was shown
                return self.async_abort(reason="no_devices_found")
            return await self.async_step_devices()
        configured = self._async_current_ids(include_ignore=False)
        self._found = {i.address: f"{i.name or 'Knob'} ({i.address})"
                       for i in async_discovered_service_info(self.hass, connectable=True)
                       if _knob(i) and i.address not in configured}
        if not self._found:
            return self.async_abort(reason="no_devices_found")
        return self.async_show_form(step_id="user", data_schema=vol.Schema(
            {vol.Required(CONF_ADDRESS): vol.In(self._found)}))

    async def async_step_devices(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """Whole areas (their devices and Hue scenes), and devices one by one."""
        assert self._info
        if user_input is not None:
            facts = Facts(self.hass)
            opts: dict[str, Any] = {CONF_TARGETS: list(user_input.get(CONF_TARGETS) or []),
                                    CONF_PRESETS: DEFAULT_PRESETS, "rooms": {}}
            for area_id in user_input.get("areas") or []:
                found = [e for e in facts.in_area(area_id) if e not in opts[CONF_TARGETS]]
                facts.add_room(opts, facts.area_name(area_id), found)
            opts.update(await _first_guesses(self.hass))
            return self.async_create_entry(title=self._info.name or "Knob",
                                           data={CONF_ADDRESS: self._info.address}, options=opts)
        return self.async_show_form(step_id="devices", data_schema=vol.Schema({
            vol.Optional("areas", default=[]): AREAS,
            vol.Optional(CONF_TARGETS, default=[]): TARGETS}))

    @staticmethod
    @callback
    def async_get_options_flow(config_entry: ConfigEntry) -> OptionsFlow:
        return KnobOptionsFlow()


class KnobOptionsFlow(OptionsFlow):
    """A menu: rooms, curtain groups, the car, energy, every device; then save."""

    def __init__(self) -> None:
        self._opts: dict[str, Any] | None = None
        self._area: str | None = None
        self._group: str = ""
        self._fresh_car: dict[str, str] = {}
        self._covers: list[str] = []
        self._found: dict[str, dict[str, Any]] | None = None      # energy: what each source would give
        self._fill: dict[str, Any] | None = None                  # energy: a source's, to show in the form

    @property
    def opts(self) -> dict[str, Any]:
        if self._opts is None:
            self._opts = dict(self.config_entry.options)
            for k, c in enumerate((self._opts.get("chargers") or [])[:2], start=1):
                self._opts[f"charger_{k}"] = c.get("entity", "")
                self._opts[f"charger_{k}_name"] = c.get("name", "")
                self._opts[f"charger_{k}_spots"] = c.get("spots", 2)
        return self._opts

    @property
    def facts(self) -> Facts:
        return Facts(self.hass)

    def _rooms_text(self) -> str:
        """The rooms as the knob will show them, with how many devices each."""
        counts: dict[str, int] = {}
        for r in self.facts.room_of(self.opts).values():
            counts[r or "-"] = counts.get(r or "-", 0) + 1
        return ", ".join(f"{r} ({n})" for r, n in counts.items()) or "-"

    async def async_step_init(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        return self.async_show_menu(step_id="init", menu_options=["room", "curtains", "presets", "scenes", "car",
                                                                  "energy", "devices", "save"],
                                    description_placeholders={"rooms": self._rooms_text()})

    def _take(self, user_input: dict[str, Any], keys: list[str]) -> None:
        for k in keys:
            self.opts[k] = user_input.get(k, "")

    # --- a room ---
    async def async_step_room(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            self._area = user_input["area"]
            return await self.async_step_room_devices()
        return self.async_show_form(step_id="room", data_schema=vol.Schema({vol.Required("area"): AREA}),
                                    description_placeholders={"rooms": self._rooms_text()})

    async def async_step_room_devices(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        facts = self.facts
        room = facts.area_name(self._area)
        if user_input is not None:
            facts.add_room(self.opts, room, list(user_input.get(CONF_TARGETS) or []))
            return await self.async_step_init()
        room_of = facts.room_of(self.opts)
        now = [t for t, r in room_of.items() if norm(r) == norm(room)]
        found = [e for e in facts.in_area(self._area or "") if e not in room_of]
        shown = now or found
        return self.async_show_form(
            step_id="room_devices",
            data_schema=vol.Schema({vol.Optional(CONF_TARGETS, description={"suggested_value": shown}
                                                 if shown else None): TARGETS}),
            description_placeholders={"room": room, "more": ", ".join(found) if now and found else "-"})

    # --- a curtain group ---
    def _groups(self) -> list[str]:
        """The curtain groups on the knob: the rooms its covers are in."""
        return list(dict.fromkeys(r for t, r in self.facts.room_of(self.opts).items() if t.startswith("cover.") and r))

    async def async_step_curtains(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """A group to change, or a new one; with none yet, straight to picking curtains."""
        groups = self._groups()
        if user_input is not None or not groups:
            self._group = str((user_input or {}).get("group") or "").strip()
            if self._group == NEW_GROUP:
                self._group = ""
            return await self.async_step_curtain_group()
        return self.async_show_form(step_id="curtains", data_schema=vol.Schema({
            vol.Required("group"): sel.SelectSelector(sel.SelectSelectorConfig(
                options=[*(sel.SelectOptionDict(value=g, label=g) for g in groups),
                         sel.SelectOptionDict(value=NEW_GROUP, label="New group")],
                mode=sel.SelectSelectorMode.LIST))}))

    async def async_step_curtain_group(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """The group's curtains, any of them, and its name (a room's name puts them in that room)."""
        facts = self.facts
        room_of = facts.room_of(self.opts)
        now = [t for t, r in room_of.items() if t.startswith("cover.") and self._group
               and norm(r) == norm(self._group)]
        if user_input is not None:
            covers = list(user_input.get("covers") or [])
            name = str(user_input.get("name") or "").strip() or self._group
            if not name and covers:                       # unnamed: the first curtain's area, else Curtains
                name = facts.area_name(facts.area_id(covers[0])) or "Curtains"
            dropped = [c for c in now if c not in covers]
            for c in now:                                # renamed: the covers go along
                room_of[c] = name
            self.opts[CONF_TARGETS] = place_room(self.opts.get(CONF_TARGETS) or [], room_of, name, covers,
                                                 domain="cover")
            rooms = dict(self.opts.get("rooms") or {})
            for c in dropped:
                rooms.pop(c, None)
            for c in covers:
                if norm(facts.natural_room(c)) == norm(name):
                    rooms.pop(c, None)
                else:
                    rooms[c] = name
            self.opts["rooms"] = rooms
            self.opts[CONF_PRESETS] = cover_positions(list(self.opts.get(CONF_PRESETS) or []), {}, drop=dropped)
            return await self.async_step_init()
        return self.async_show_form(step_id="curtain_group", data_schema=vol.Schema({
            vol.Optional("covers", description={"suggested_value": now} if now else None): COVERS,
            vol.Optional("name", description={"suggested_value": self._group} if self._group else None): TEXT,
        }), description_placeholders={"group": self._group or "a new group"})

    # --- the curtain presets ---
    async def async_step_presets(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """The presets: a name and a position each (empty: the curtains stay where they are)."""
        presets = list(self.opts.get(CONF_PRESETS) or [])
        if user_input is not None:
            out = []
            for k in range(1, PRESETS_MAX + 1):
                name = str(user_input.get(f"preset_{k}") or "").strip()
                if not name:
                    continue
                v = user_input.get(f"preset_{k}_position")
                default: Any = "-" if v in (None, "") else int(float(v))
                old = presets[k - 1].get("position", "-") if k <= len(presets) else "-"
                own = {c: p for c, p in old.items() if c != "default"} if isinstance(old, dict) else {}
                out.append({**(presets[k - 1] if k <= len(presets) else {}), "name": name[:16],
                            "position": {"default": default, **own} if own else default})
            self.opts[CONF_PRESETS] = out
            self._covers = [t for t in self.opts.get(CONF_TARGETS) or [] if t.startswith("cover.")]
            if self._covers and out:
                return await self.async_step_curtain_positions()
            return await self.async_step_init()
        schema: dict[Any, Any] = {}
        for k in range(1, PRESETS_MAX + 1):
            p = presets[k - 1] if k <= len(presets) else {}
            pos = cover_position(p, "") if p else "-"
            schema[vol.Optional(f"preset_{k}", description={"suggested_value": p.get("name")}
                                if p.get("name") else None)] = TEXT
            schema[vol.Optional(f"preset_{k}_position", description={"suggested_value": pos}
                                if p and str(pos) != "-" else None)] = PERCENT
        return self.async_show_form(step_id="presets", data_schema=vol.Schema(schema))

    def _position_fields(self) -> dict[str, tuple[str, str]]:
        """A field per curtain per preset, "Default · Bedroom Curtain": (cover, preset name)."""
        out: dict[str, tuple[str, str]] = {}
        for c in self._covers:
            s = self.hass.states.get(c)
            label = (s.attributes.get("friendly_name") if s else None) or c
            for p in self.opts.get(CONF_PRESETS) or []:
                n = str(p.get("name"))
                key = f"{n} · {label}"
                while key in out:
                    key += " "
                out[key] = (c, n)
        return out

    async def async_step_curtain_positions(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """Each curtain's own position per preset, where it differs from the preset's."""
        presets = list(self.opts.get(CONF_PRESETS) or [])
        fields = self._position_fields()
        if user_input is not None:
            values: dict[str, dict[str, Any]] = {c: {} for c in self._covers}
            for key, (c, n) in fields.items():
                values[c][n] = user_input.get(key)
            self.opts[CONF_PRESETS] = cover_positions(presets, values)
            return await self.async_step_init()
        by_name = {str(p.get("name")): p for p in presets}
        schema: dict[Any, Any] = {}
        for key, (c, n) in fields.items():
            p = by_name[n]
            own = p.get("position", {}).get(c) if isinstance(p.get("position"), dict) else None
            schema[vol.Optional(key, description={"suggested_value": own} if own is not None else None)] = POSITION
        return self.async_show_form(step_id="curtain_positions", data_schema=vol.Schema(schema))

    # --- the scenes' order ---
    def _scene_rooms(self) -> dict[str, list[str]]:
        """Each room's scenes on the knob, in their order."""
        out: dict[str, list[str]] = {}
        for t, r in self.facts.room_of(self.opts).items():
            if t.startswith("scene."):
                out.setdefault(r or "-", []).append(t)
        return out

    async def async_step_scenes(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """A list per room to drag the scenes into order (the knob steps through them so); one
        taken out of its list leaves the knob."""
        rooms = self._scene_rooms()
        if user_input is not None:
            targets = list(self.opts.get(CONF_TARGETS) or [])
            for room, now in rooms.items():
                order = [e for e in user_input.get(room) or [] if e in now]
                slots = [i for i, t in enumerate(targets) if t in now]
                for i, e in zip(slots, order):     # the same places, in the new order
                    targets[i] = e
                for i in slots[len(order):]:        # taken out
                    targets[i] = ""
            self.opts[CONF_TARGETS] = [t for t in targets if t]
            rooms_opt = self.opts.get("rooms") or {}
            self.opts["rooms"] = {e: r for e, r in rooms_opt.items() if e in self.opts[CONF_TARGETS]}
            return await self.async_step_init()
        if not rooms:
            return await self.async_step_init()          # no scenes on the knob: nothing to order

        schema = {vol.Optional(room, default=now): _ordered(now) for room, now in rooms.items()}
        return self.async_show_form(step_id="scenes", data_schema=vol.Schema(schema))

    # --- every device, in order, and the presets ---
    async def async_step_devices(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            self.opts[CONF_TARGETS] = user_input.get(CONF_TARGETS, [])
            rooms = self.opts.get("rooms") or {}
            self.opts["rooms"] = {e: r for e, r in rooms.items() if e in self.opts[CONF_TARGETS]}
            return await self.async_step_init()
        return self.async_show_form(step_id="devices", data_schema=vol.Schema({
            _opt(CONF_TARGETS, self.opts): TARGETS,
        }))

    # --- energy ---
    async def async_step_energy(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """Power now and today's totals; "fill in from" puts a source's sensors in the form to check."""
        if user_input is not None:
            fill = user_input.get("fill")
            if fill:
                found = self._found or {}
                self._fill = energy_guess(found) if fill == "found" else energy_guess({fill: found.get(fill, {})})
                return await self.async_step_energy()
            got = _flat(user_input)
            before = energy_settings(self.opts, self._found or {})
            for k in ENERGY_POWER + ENERGY_METERS + ("energy_flip",):
                kept = [e for e in before[k] if ":" in e]       # an external statistic: the form can't show it
                self.opts[k] = list(dict.fromkeys(_ids(got.get(k)) + kept))
            self.opts["energy_flip"] = [e for e in self.opts["energy_flip"]
                                        if e in self.opts["energy_grid"] + self.opts["energy_battery"]]
            self.opts["energy_gas_rate"] = got.get("energy_gas_rate") or ""
            for k in tuple(ENERGY_LEGACY) + ENERGY_OLD:
                self.opts.pop(k, None)
            self._fill = None
            return await self.async_step_init()
        if self._found is None:
            self._found = await self.facts.energy()
        now = energy_settings(self.opts, self._found)
        if self._fill is not None:
            shown = {**{k: [] for k in now}, "energy_gas_rate": now["energy_gas_rate"],
                     **{k: v for k, v in self._fill.items() if v}}
        elif not any(now[k] for k in ENERGY_POWER + ENERGY_METERS) and not now["energy_gas_rate"]:
            shown = {**now, **energy_guess(self._found)}         # nothing set yet: what is there
        else:
            shown = now
        if isinstance(shown.get("energy_gas_rate"), list):
            shown["energy_gas_rate"] = (shown["energy_gas_rate"] or [""])[0]

        def opt(k: str) -> vol.Optional:
            v = [e for e in shown.get(k) or [] if ":" not in e] if k != "energy_gas_rate" else shown.get(k)
            return vol.Optional(k, description={"suggested_value": v} if v else None)

        sources = [s for s in SOURCES if self._found.get(s)]
        options = (["found"] if len(sources) > 1 else []) + sources
        schema: dict[Any, Any] = {}
        if options:
            schema[vol.Optional("fill")] = sel.SelectSelector(sel.SelectSelectorConfig(
                options=[sel.SelectOptionDict(value=o, label=SOURCE_NAMES[o]) for o in options],
                mode=sel.SelectSelectorMode.DROPDOWN))
        schema[vol.Required("power")] = section(vol.Schema({
            opt("energy_grid"): POWER, opt("energy_solar"): POWER, opt("energy_battery"): POWER,
            opt("energy_flip"): SENSORS, opt("energy_home"): POWER}), {"collapsed": False})
        schema[vol.Required("today")] = section(vol.Schema({
            opt("meter_in"): METER, opt("meter_out"): METER, opt("meter_solar"): METER,
            opt("meter_bat_in"): METER, opt("meter_bat_out"): METER, opt("meter_gas"): GAS,
            opt("energy_gas_rate"): SENSOR}), {"collapsed": self._fill is None and not any(
                shown.get(k) for k in ENERGY_METERS)})
        return self.async_show_form(step_id="energy", data_schema=vol.Schema(schema), description_placeholders={
            "found": ", ".join(SOURCE_NAMES[s] for s in sources) or "-"})

    # --- the car ---
    async def async_step_car(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            dev = user_input.get("car_device") or ""
            # another car: its entities over the old car's
            self._fresh_car = self.facts.car(dev) if dev and dev != self.opts.get("car_device") else {}
            self.opts["car_device"] = dev
            return await self.async_step_car_entities()
        dev = self.opts.get("car_device")
        if not dev:
            best, score = self.facts.best_car()
            dev = best if score >= CAR_HINT else None
        return self.async_show_form(step_id="car", data_schema=vol.Schema({
            vol.Optional("car_device", description={"suggested_value": dev} if dev else None): DEVICE}))

    async def async_step_car_entities(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        keys = [f"car_{k}" for k in CAR_KEYS] + ["car_state", "charger_1", "charger_1_name",
                                                  "charger_2", "charger_2_name"]
        if user_input is not None:
            got = _flat(user_input)
            self._take(got, keys)
            for k in (1, 2):
                self.opts[f"charger_{k}_spots"] = int(got.get(f"charger_{k}_spots") or 2)
            return await self.async_step_init()
        guess = self._fresh_car or self.facts.car(self.opts.get("car_device"))
        shown = {**self.opts, **self._fresh_car}
        blank = bool(self._fresh_car) or not any(self.opts.get(k) for k in keys[:len(CAR_KEYS) + 1])
        fields: dict[Any, Any] = {_opt(f"car_{k}", shown, guess.get(f"car_{k}"), blank): s
                                  for k, s in CAR_SELECTORS.items()}
        fields[_opt("car_state", shown, guess.get("car_state"), blank)] = SENSOR
        # the main fields first; openings, tyres and the chargers folded away (open where something is set)
        schema: dict[Any, Any] = {k: v for k, v in fields.items() if str(k)[4:] not in CAR_FOLDED}
        for name, group in CAR_GROUPS.items():
            inner = {k: v for k, v in fields.items() if str(k)[4:] in group}
            schema[vol.Required(name)] = section(vol.Schema(inner), {"collapsed": not any(
                (k.description or {}).get("suggested_value") for k in inner)})
        chargers: dict[Any, Any] = {}
        for k in (1, 2):
            chargers[_opt(f"charger_{k}", self.opts)] = SENSOR
            chargers[_opt(f"charger_{k}_name", self.opts)] = TEXT
            chargers[vol.Optional(f"charger_{k}_spots", default=self.opts.get(f"charger_{k}_spots", 2))] = SPOTS
        schema[vol.Required("chargers")] = section(vol.Schema(chargers),
                                                   {"collapsed": not self.opts.get("charger_1")})
        return self.async_show_form(step_id="car_entities", data_schema=vol.Schema(schema))

    async def async_step_save(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        o = dict(self.opts)
        chargers = []
        for k in (1, 2):
            entity = o.pop(f"charger_{k}", "")
            name = o.pop(f"charger_{k}_name", "")
            spots = o.pop(f"charger_{k}_spots", 2)
            if entity:
                chargers.append({"entity": entity, "name": name or "", "spots": int(spots or 2)})
        o["chargers"] = chargers
        return self.async_create_entry(data=o)

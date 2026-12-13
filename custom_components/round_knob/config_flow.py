"""Set a knob up: found over Bluetooth by its service, then the devices it controls."""
from __future__ import annotations

from typing import Any

import voluptuous as vol

from homeassistant.components.bluetooth import BluetoothServiceInfoBleak, async_discovered_service_info
from homeassistant.config_entries import ConfigEntry, ConfigFlow, ConfigFlowResult, OptionsFlow
from homeassistant.core import callback
from homeassistant.helpers import selector as sel

from .const import CONF_ADDRESS, CONF_PRESETS, CONF_TARGETS, DEFAULT_PRESETS, DOMAIN, SERVICE_UUID
from .protocol import CAR_KEYS, DOMAINS, ENERGY_KEYS

TARGETS = sel.EntitySelector(sel.EntitySelectorConfig(domain=list(DOMAINS), multiple=True))
SENSOR = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor"]))
STATE = sel.EntitySelector(sel.EntitySelectorConfig(domain=["sensor", "binary_sensor", "input_boolean", "switch"]))
WISH = sel.EntitySelector(sel.EntitySelectorConfig(domain=["input_boolean", "switch"]))
SPOTS = sel.NumberSelector(sel.NumberSelectorConfig(min=1, max=4, step=1, mode=sel.NumberSelectorMode.BOX))
TEXT = sel.TextSelector()
BOOL = sel.BooleanSelector()

OPEN = sel.EntitySelector(sel.EntitySelectorConfig(domain=["binary_sensor", "cover", "sensor"]))
CAR_SELECTORS = {"battery": SENSOR, "limit": SENSOR, "range": SENSOR, "power": SENSOR,
                 "charging": STATE, "plugged": STATE, "wish": WISH,
                 "inside": SENSOR, "outside": SENSOR,
                 "climate": sel.EntitySelector(sel.EntitySelectorConfig(
                     domain=["climate", "switch", "binary_sensor", "sensor"])),
                 "locked": sel.EntitySelector(sel.EntitySelectorConfig(domain=["lock", "binary_sensor", "sensor"])),
                 "doors": OPEN, "windows": OPEN, "trunk": OPEN, "frunk": OPEN, "sentry": STATE,
                 "tyre_fl": SENSOR, "tyre_fr": SENSOR, "tyre_rl": SENSOR, "tyre_rr": SENSOR}


def _knob(info: BluetoothServiceInfoBleak) -> bool:
    return SERVICE_UUID in [u.lower() for u in info.service_uuids]


def _opt(key: str, current: dict[str, Any]) -> vol.Optional:
    """An optional field that shows its current value and can be cleared."""
    v = current.get(key)
    return vol.Optional(key, description={"suggested_value": v} if v not in (None, "") else None)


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
        assert self._info
        if user_input is not None:
            return self.async_create_entry(
                title=self._info.name or "Knob", data={CONF_ADDRESS: self._info.address},
                options={CONF_TARGETS: user_input.get(CONF_TARGETS, []), CONF_PRESETS: DEFAULT_PRESETS})
        return self.async_show_form(step_id="devices", data_schema=vol.Schema(
            {vol.Optional(CONF_TARGETS, default=[]): TARGETS}))

    @staticmethod
    @callback
    def async_get_options_flow(config_entry: ConfigEntry) -> OptionsFlow:
        return KnobOptionsFlow()


class KnobOptionsFlow(OptionsFlow):
    """A menu: devices, energy, the car and chargers; then save."""

    def __init__(self) -> None:
        self._opts: dict[str, Any] | None = None

    @property
    def opts(self) -> dict[str, Any]:
        if self._opts is None:
            self._opts = dict(self.config_entry.options)
            for k, c in enumerate((self._opts.get("chargers") or [])[:2], start=1):
                self._opts[f"charger_{k}"] = c.get("entity", "")
                self._opts[f"charger_{k}_name"] = c.get("name", "")
                self._opts[f"charger_{k}_spots"] = c.get("spots", 2)
        return self._opts

    async def async_step_init(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        return self.async_show_menu(step_id="init", menu_options=["devices", "energy", "car", "save"])

    def _take(self, user_input: dict[str, Any], keys: list[str]) -> None:
        for k in keys:
            self.opts[k] = user_input.get(k, "")

    async def async_step_devices(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            presets = user_input.get(CONF_PRESETS)
            self.opts[CONF_TARGETS] = user_input.get(CONF_TARGETS, [])
            self.opts[CONF_PRESETS] = presets if isinstance(presets, list) else DEFAULT_PRESETS
            return await self.async_step_init()
        return self.async_show_form(step_id="devices", data_schema=vol.Schema({
            _opt(CONF_TARGETS, self.opts): TARGETS,
            _opt(CONF_PRESETS, self.opts): sel.ObjectSelector(),
        }))

    async def async_step_energy(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        keys = [f"energy_{k}" for k in ENERGY_KEYS]
        if user_input is not None:
            self._take(user_input, keys)
            self.opts["grid_invert"] = bool(user_input.get("grid_invert"))
            self.opts["battery_invert"] = bool(user_input.get("battery_invert"))
            return await self.async_step_init()
        schema: dict[Any, Any] = {_opt(k, self.opts): SENSOR for k in keys}
        schema[vol.Optional("grid_invert", default=bool(self.opts.get("grid_invert")))] = BOOL
        schema[vol.Optional("battery_invert", default=bool(self.opts.get("battery_invert")))] = BOOL
        return self.async_show_form(step_id="energy", data_schema=vol.Schema(schema))

    async def async_step_car(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        keys = [f"car_{k}" for k in CAR_KEYS] + ["car_state", "charger_1", "charger_1_name",
                                                  "charger_2", "charger_2_name"]
        if user_input is not None:
            self._take(user_input, keys)
            for k in (1, 2):
                self.opts[f"charger_{k}_spots"] = int(user_input.get(f"charger_{k}_spots") or 2)
            return await self.async_step_init()
        schema: dict[Any, Any] = {_opt(f"car_{k}", self.opts): s for k, s in CAR_SELECTORS.items()}
        schema[_opt("car_state", self.opts)] = SENSOR
        for k in (1, 2):
            schema[_opt(f"charger_{k}", self.opts)] = SENSOR
            schema[_opt(f"charger_{k}_name", self.opts)] = TEXT
            schema[vol.Optional(f"charger_{k}_spots", default=self.opts.get(f"charger_{k}_spots", 2))] = SPOTS
        return self.async_show_form(step_id="car", data_schema=vol.Schema(schema))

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

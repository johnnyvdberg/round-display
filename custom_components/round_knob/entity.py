"""What every knob entity shares: the device, and updates from the connection."""
from __future__ import annotations

from homeassistant.helpers.device_registry import CONNECTION_BLUETOOTH, DeviceInfo
from homeassistant.helpers.dispatcher import async_dispatcher_connect
from homeassistant.helpers.entity import Entity

from .const import DOMAIN, GITHUB_REPO, signal_update
from .knob import Knob


class KnobEntity(Entity):
    _attr_has_entity_name = True
    _attr_should_poll = False

    def __init__(self, knob: Knob, key: str) -> None:
        self.knob = knob
        self._attr_unique_id = f"{knob.address}_{key}"
        self._attr_translation_key = key
        self._attr_device_info = DeviceInfo(
            identifiers={(DOMAIN, knob.address)},
            connections={(CONNECTION_BLUETOOTH, knob.address)},
            name=knob.name,
            manufacturer="round-display",
            model="Round knob",
            sw_version=knob.session.version,
            configuration_url=f"https://github.com/{GITHUB_REPO}",
        )

    @property
    def available(self) -> bool:
        return self.knob.connected

    async def async_added_to_hass(self) -> None:
        self.async_on_remove(async_dispatcher_connect(
            self.hass, signal_update(self.knob.entry.entry_id), self.async_write_ha_state))

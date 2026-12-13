"""What happens at the knob, for automations: a turn, the charge wish, the screen."""
from __future__ import annotations

from typing import Any

from homeassistant.components.event import EventEntity
from homeassistant.core import HomeAssistant, callback
from homeassistant.helpers.dispatcher import async_dispatcher_connect
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .const import EVENT_TYPES, signal_event
from .entity import KnobEntity


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    add([KnobEvent(entry.runtime_data)])


class KnobEvent(KnobEntity, EventEntity):
    _attr_event_types = EVENT_TYPES

    def __init__(self, knob) -> None:
        super().__init__(knob, "knob")

    @property
    def available(self) -> bool:
        return True

    async def async_added_to_hass(self) -> None:
        await super().async_added_to_hass()
        self.async_on_remove(async_dispatcher_connect(
            self.hass, signal_event(self.knob.entry.entry_id), self._event))

    @callback
    def _event(self, kind: str, data: dict[str, Any]) -> None:
        self._trigger_event(kind, data)
        self.async_write_ha_state()

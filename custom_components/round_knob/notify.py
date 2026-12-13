"""A message on the knob's screen, with a buzz: notify.send_message."""
from __future__ import annotations

from homeassistant.components.notify import NotifyEntity
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .entity import KnobEntity


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    add([KnobNotify(entry.runtime_data)])


class KnobNotify(KnobEntity, NotifyEntity):
    def __init__(self, knob) -> None:
        super().__init__(knob, "message")

    async def async_send_message(self, message: str, title: str | None = None) -> None:
        if not self.knob.connected:
            raise HomeAssistantError(f"{self.knob.name} is not connected")
        self.knob.message(f"{title}: {message}" if title else message)

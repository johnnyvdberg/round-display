"""Resync and Find my knob."""
from __future__ import annotations

from homeassistant.components.button import ButtonEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .entity import KnobEntity


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    knob = entry.runtime_data
    add([Resync(knob), Find(knob)])


class Resync(KnobEntity, ButtonEntity):
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    def __init__(self, knob) -> None:
        super().__init__(knob, "resync")

    async def async_press(self) -> None:
        self.knob.resync()


class Find(KnobEntity, ButtonEntity):
    def __init__(self, knob) -> None:
        super().__init__(knob, "find")

    async def async_press(self) -> None:
        self.knob.find()

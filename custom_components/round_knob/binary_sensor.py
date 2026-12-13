"""Connected, charging, screen on."""
from __future__ import annotations

from homeassistant.components.binary_sensor import BinarySensorDeviceClass, BinarySensorEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .entity import KnobEntity


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    knob = entry.runtime_data
    add([Connected(knob), Charging(knob), Screen(knob)])


class Connected(KnobEntity, BinarySensorEntity):
    _attr_device_class = BinarySensorDeviceClass.CONNECTIVITY
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    def __init__(self, knob) -> None:
        super().__init__(knob, "connected")

    @property
    def available(self) -> bool:
        return True

    @property
    def is_on(self) -> bool:
        return self.knob.connected


class Charging(KnobEntity, BinarySensorEntity):
    _attr_device_class = BinarySensorDeviceClass.BATTERY_CHARGING

    def __init__(self, knob) -> None:
        super().__init__(knob, "charging")

    @property
    def available(self) -> bool:
        return self.knob.connected and self.knob.session.charging is not None

    @property
    def is_on(self) -> bool | None:
        return self.knob.session.charging


class Screen(KnobEntity, BinarySensorEntity):
    def __init__(self, knob) -> None:
        super().__init__(knob, "screen")

    @property
    def is_on(self) -> bool:
        return self.knob.session.screen_on

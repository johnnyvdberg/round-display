"""Battery, signal, the proxy it is connected through, last heard from."""
from __future__ import annotations

from datetime import datetime, timezone

from homeassistant.components.sensor import SensorDeviceClass, SensorEntity, SensorStateClass
from homeassistant.const import PERCENTAGE, SIGNAL_STRENGTH_DECIBELS_MILLIWATT, EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .entity import KnobEntity


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    knob = entry.runtime_data
    add([Battery(knob), Rssi(knob), Proxy(knob), LastSeen(knob)])


class Battery(KnobEntity, SensorEntity):
    _attr_device_class = SensorDeviceClass.BATTERY
    _attr_native_unit_of_measurement = PERCENTAGE
    _attr_state_class = SensorStateClass.MEASUREMENT

    def __init__(self, knob) -> None:
        super().__init__(knob, "battery")

    @property
    def available(self) -> bool:
        return self.knob.session.battery is not None   # the last known, while away too

    @property
    def native_value(self) -> int | None:
        return self.knob.session.battery


class Rssi(KnobEntity, SensorEntity):
    """From the knob's advertisements: it stops advertising once connected, so this is the
    signal just before the connection."""
    _attr_device_class = SensorDeviceClass.SIGNAL_STRENGTH
    _attr_native_unit_of_measurement = SIGNAL_STRENGTH_DECIBELS_MILLIWATT
    _attr_state_class = SensorStateClass.MEASUREMENT
    _attr_entity_category = EntityCategory.DIAGNOSTIC
    _attr_entity_registry_enabled_default = False

    def __init__(self, knob) -> None:
        super().__init__(knob, "rssi")

    @property
    def available(self) -> bool:
        return self.knob.rssi is not None

    @property
    def native_value(self) -> int | None:
        return self.knob.rssi


class Proxy(KnobEntity, SensorEntity):
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    def __init__(self, knob) -> None:
        super().__init__(knob, "proxy")

    @property
    def native_value(self) -> str | None:
        return self.knob.source_name

    @property
    def extra_state_attributes(self) -> dict:
        return {"source": self.knob.source}


class LastSeen(KnobEntity, SensorEntity):
    _attr_device_class = SensorDeviceClass.TIMESTAMP
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    def __init__(self, knob) -> None:
        super().__init__(knob, "last_seen")

    @property
    def available(self) -> bool:
        return self.knob.last_seen is not None

    @property
    def native_value(self) -> datetime | None:
        t = self.knob.last_seen
        return datetime.fromtimestamp(t, timezone.utc) if t else None

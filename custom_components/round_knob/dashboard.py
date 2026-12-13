"""The energy dashboard: its preferences, and today's totals from its meters' statistics."""
from __future__ import annotations

from datetime import timedelta
import logging
from typing import Any

from homeassistant.core import HomeAssistant
from homeassistant.util import dt as dt_util

from .suggest import day_values

_LOGGER = logging.getLogger(__name__)

REFRESH = timedelta(minutes=5)


async def async_prefs(hass: HomeAssistant) -> dict[str, Any] | None:
    """The energy dashboard's preferences, or None without one."""
    try:
        from homeassistant.components.energy.data import async_get_manager
        manager = await async_get_manager(hass)
    except Exception:  # noqa: BLE001 - no energy integration: no dashboard
        return None
    return dict(manager.data) if manager.data else None


async def async_today(hass: HomeAssistant, meters: dict[str, list[str]]) -> dict[str, tuple[str, str]]:
    """The knob's daily values ("E day_in" and the rest) from the dashboard's meters: their change
    since midnight (gas_avg: since the 1st), as (state, unit) the way the knob's sensors would be."""
    if not meters:
        return {}
    try:
        from homeassistant.components.recorder import get_instance
        from homeassistant.components.recorder.statistics import statistic_during_period
        recorder = get_instance(hass)
    except Exception:  # noqa: BLE001 - no recorder: no totals
        return {}
    midnight = dt_util.start_of_local_day()
    first = midnight.replace(day=1)

    async def change(ids: list[str], since, units: dict[str, str]) -> float | None:
        total, any_ = 0.0, False
        for sid in ids:
            try:
                r = await recorder.async_add_executor_job(statistic_during_period, hass, since, None, sid,
                                                          {"change"}, units)
            except Exception as err:  # noqa: BLE001 - one meter missing doesn't stop the rest
                _LOGGER.debug("statistics for %s: %s", sid, err)
                continue
            if r.get("change") is not None:
                total += float(r["change"])
                any_ = True
        return total if any_ else None

    kwh = {"energy": "kWh"}
    changes = {k: await change(ids, midnight, kwh) for k, ids in meters.items() if k != "gas_day"}
    out = {k: (str(round(v, 3)), "kWh") for k, v in day_values(changes).items()}
    gas = meters.get("gas_day")
    if gas:
        litres = {"volume": "L"}
        day, month = await change(gas, midnight, litres), await change(gas, first, litres)
        if day is not None:
            out["gas_day"] = (str(round(day, 1)), "L")
        if month is not None:
            out["gas_avg"] = (str(round(month, 1)), "L")
    return out

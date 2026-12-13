"""Today's totals from the energy dashboard's meters, with a real recorder."""
from datetime import timedelta

import pytest

from homeassistant.components.recorder.statistics import async_import_statistics
from homeassistant.util import dt as dt_util

from custom_components.round_knob.dashboard import async_today


@pytest.fixture
def recorder_db_url():
    return "sqlite://"


async def test_today_from_statistics(recorder_mock, hass):
    from homeassistant.components.recorder.models import StatisticMeanType
    from pytest_homeassistant_custom_component.components.recorder.common import async_wait_recording_done
    midnight = dt_util.start_of_local_day()
    hour = (dt_util.utcnow() - timedelta(hours=1)).replace(minute=0, second=0, microsecond=0)
    if hour < midnight:
        pytest.skip("too close to midnight for an hour of today")

    def meter(sid, unit, before, now, unit_class):
        meta = {"source": "recorder", "statistic_id": sid, "name": None, "unit_of_measurement": unit,
                "has_sum": True, "mean_type": StatisticMeanType.NONE, "unit_class": unit_class}
        rows = [{"start": midnight - timedelta(hours=1), "state": before, "sum": before},
                {"start": hour, "state": now, "sum": now}]
        async_import_statistics(hass, meta, rows)

    meter("sensor.in", "kWh", 100.0, 104.5, "energy")
    meter("sensor.pv", "Wh", 0.0, 2000.0, "energy")
    meter("sensor.gas", "m³", 10.0, 11.25, "volume")
    await async_wait_recording_done(hass)
    out = await async_today(hass, {"day_in": ["sensor.in"], "day_solar": ["sensor.pv"], "gas_day": ["sensor.gas"]})
    assert out["day_in"] == ("4.5", "kWh")
    assert out["day_solar"] == ("2.0", "kWh"), "Wh in kWh"
    assert out["day_home"] == ("6.5", "kWh")
    assert out["gas_day"] == ("1250.0", "L")

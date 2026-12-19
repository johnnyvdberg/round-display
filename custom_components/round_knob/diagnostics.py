"""What the knob was sent, and how its connection went."""
from __future__ import annotations

from typing import Any

from homeassistant.core import HomeAssistant


async def async_get_config_entry_diagnostics(hass: HomeAssistant, entry) -> dict[str, Any]:
    knob = entry.runtime_data
    s = knob.session
    return {
        "options": dict(entry.options),
        "connected": knob.connected,
        "proxy": {"source": knob.source, "name": knob.source_name, "rssi": knob.rssi},
        "refused_proxies": knob.refused,
        "knob": {"version": s.version, "protocol": s.protocol, "last_reset": s.reset, "battery": s.battery,
                 "external_power": s.external, "charging": s.charging, "screen_on": s.screen_on,
                 "last_seen": s.last_seen},
        "held_while_asleep": list(s.held),
        "lines_known_to_knob": len(s.sent),
        "last_lines": list(s.last_lines),
        "connection_history": [{"at": t, "what": w, "detail": d} for t, w, d in knob.history],
    }

"""Constants for the round knob."""
DOMAIN = "round_knob"

SERVICE_UUID = "a988a8ea-ea25-4f5c-a89e-c591c9246a80"
COMMAND_UUID = "a988a8ea-ea25-4f5c-a89e-c591c9246a81"   # knob -> Home Assistant, notify
STATE_UUID = "a988a8ea-ea25-4f5c-a89e-c591c9246a82"     # Home Assistant -> knob, write without response

GITHUB_REPO = "johnnyvdberg/round-display"

CONF_ADDRESS = "address"
CONF_TARGETS = "targets"
CONF_PRESETS = "presets"

DEFAULT_PRESETS = [
    {"name": "Open", "position": 100},
    {"name": "Default", "position": 60},
    {"name": "Closed", "position": 0},
]

EVENT_TYPES = ["turned", "wish_on", "wish_off", "woke", "slept", "restarted"]

UNREACHABLE_AFTER = 30 * 60      # seconds without a connection before a repair card
REFUSED_WITHIN = 5.0             # a disconnect this soon after connecting, before a word: refused


def signal_update(entry_id: str) -> str:
    return f"{DOMAIN}_{entry_id}_update"


def signal_event(entry_id: str) -> str:
    return f"{DOMAIN}_{entry_id}_event"

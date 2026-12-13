"""The round knob, straight over Bluetooth: no blueprint, no proxy YAML."""
from __future__ import annotations

import logging

from homeassistant.config_entries import ConfigEntry
from homeassistant.const import Platform
from homeassistant.core import HomeAssistant, callback
from homeassistant.exceptions import ConfigEntryNotReady
from homeassistant.helpers import issue_registry as ir
from homeassistant.helpers.start import async_at_started
from homeassistant.components import bluetooth

from .const import DOMAIN
from .knob import Knob

_LOGGER = logging.getLogger(__name__)

PLATFORMS = [Platform.BINARY_SENSOR, Platform.BUTTON, Platform.EVENT, Platform.NOTIFY,
             Platform.SENSOR, Platform.UPDATE]

type KnobConfigEntry = ConfigEntry[Knob]


async def async_setup_entry(hass: HomeAssistant, entry: KnobConfigEntry) -> bool:
    address = entry.unique_id
    if not address:
        raise ConfigEntryNotReady("no address")
    knob = Knob(hass, entry)
    entry.runtime_data = knob
    await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
    await knob.async_start()
    entry.async_on_unload(entry.add_update_listener(_options_changed))

    @callback
    def _started(_hass: HomeAssistant) -> None:
        _old_setup(hass, entry)

    entry.async_on_unload(async_at_started(hass, _started))
    if not bluetooth.async_address_present(hass, address, connectable=True):
        _LOGGER.info("%s: not in range of a connectable proxy or adapter yet; waiting for it", entry.title)
    return True


async def async_unload_entry(hass: HomeAssistant, entry: KnobConfigEntry) -> bool:
    ok = await hass.config_entries.async_unload_platforms(entry, PLATFORMS)
    if ok:
        await entry.runtime_data.async_stop()
    return ok


async def async_remove_entry(hass: HomeAssistant, entry: ConfigEntry) -> None:
    for issue in list(ir.async_get(hass).issues.values()):
        if issue.domain == DOMAIN and entry.entry_id in issue.issue_id:
            ir.async_delete_issue(hass, DOMAIN, issue.issue_id)


async def _options_changed(hass: HomeAssistant, entry: KnobConfigEntry) -> None:
    """New options take effect at once, over the same connection: no reload, no reconnect."""
    await entry.runtime_data.async_reconfigure()


def _takes_msg(svc) -> bool:
    """knob_proxy.yaml's action takes one string, "msg"."""
    schema = getattr(svc, "schema", None)
    keys = getattr(schema, "schema", None)
    return isinstance(keys, dict) and any(str(k) == "msg" for k in keys)


@callback
def _old_setup(hass: HomeAssistant, entry: ConfigEntry) -> None:
    """The blueprint and the proxy package from before: both would fight the integration.

    The ESPHome proxy's ble_client keeps the knob connected (so it never advertises for us), and
    the blueprint would answer the same knob a second time. Found by the action the package adds
    (esphome.<proxy>_<knob_id>_send) and the automations made from knob_blueprint.yaml.
    """
    sends = sorted(f"esphome.{name}" for name, svc in hass.services.async_services_for_domain("esphome").items()
                   if name.endswith("_send") and _takes_msg(svc))
    automations: list[str] = []
    try:
        from homeassistant.components.automation import blueprint_in_automation
        for state in hass.states.async_all("automation"):
            path = blueprint_in_automation(hass, state.entity_id) or ""
            if "knob_blueprint" in path:
                automations.append(state.entity_id)
    except ImportError:
        pass
    issue = f"old_setup_{entry.entry_id}"
    if sends or automations:
        ir.async_create_issue(
            hass, DOMAIN, issue, is_fixable=False, severity=ir.IssueSeverity.WARNING,
            translation_key="old_setup",
            translation_placeholders={
                "knob": entry.title,
                "actions": ", ".join(sends) or "-",
                "automations": ", ".join(automations) or "-",
            })
    else:
        ir.async_delete_issue(hass, DOMAIN, issue)

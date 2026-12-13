"""The knob's firmware against the latest release on GitHub. Install asks the knob to update
itself: it restarts into its update mode and fetches the release over its own Wi-Fi."""
from __future__ import annotations

from datetime import timedelta
import logging
from typing import Any

from awesomeversion import AwesomeVersion, AwesomeVersionException

from homeassistant.components.update import UpdateEntity, UpdateEntityFeature
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.aiohttp_client import async_get_clientsession
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .const import GITHUB_REPO
from .entity import KnobEntity

_LOGGER = logging.getLogger(__name__)
SCAN_INTERVAL = timedelta(hours=6)


async def async_setup_entry(hass: HomeAssistant, entry, add: AddEntitiesCallback) -> None:
    add([KnobUpdate(entry.runtime_data)], update_before_add=False)


class KnobUpdate(KnobEntity, UpdateEntity):
    _attr_should_poll = True
    _attr_supported_features = UpdateEntityFeature.INSTALL | UpdateEntityFeature.RELEASE_NOTES
    _attr_title = "Knob firmware"

    def __init__(self, knob) -> None:
        super().__init__(knob, "firmware")
        self._latest: str | None = None
        self._notes: str | None = None
        self._url: str | None = None

    @property
    def available(self) -> bool:
        return True

    @property
    def installed_version(self) -> str | None:
        return self.knob.session.version

    @property
    def latest_version(self) -> str | None:
        return self._latest or self.installed_version

    @property
    def release_url(self) -> str | None:
        return self._url

    def version_is_newer(self, latest_version: str, installed_version: str) -> bool:
        try:
            return AwesomeVersion(latest_version.lstrip("v")) > AwesomeVersion(installed_version.lstrip("v"))
        except AwesomeVersionException:
            return latest_version != installed_version

    async def async_added_to_hass(self) -> None:
        await super().async_added_to_hass()
        self.hass.async_create_task(self.async_update_ha_state(force_refresh=True))

    async def async_update(self) -> None:
        url = f"https://api.github.com/repos/{GITHUB_REPO}/releases/latest"
        try:
            async with async_get_clientsession(self.hass).get(
                    url, headers={"Accept": "application/vnd.github+json"}, timeout=20) as r:
                if r.status != 200:
                    _LOGGER.debug("releases: %s", r.status)
                    return
                data: dict[str, Any] = await r.json()
        except Exception as err:  # noqa: BLE001 - offline: try again later
            _LOGGER.debug("releases: %s", err)
            return
        self._latest = data.get("tag_name") or self._latest
        self._notes = data.get("body")
        self._url = data.get("html_url")

    async def async_release_notes(self) -> str | None:
        return self._notes

    async def async_install(self, version: str | None, backup: bool, **kwargs: Any) -> None:
        if not self.knob.connected:
            raise HomeAssistantError(f"{self.knob.name} is not connected")
        self.knob.install_update()

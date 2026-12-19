"""One knob: its Bluetooth connection, kept up through whichever proxy or adapter reaches it best."""
from __future__ import annotations

import asyncio
from collections import deque
import contextlib
import logging
import time
from typing import Any

from bleak.backends.device import BLEDevice
from bleak.exc import BleakError
from bleak_retry_connector import BleakClientWithServiceCache, establish_connection

from homeassistant.components import bluetooth
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import CALLBACK_TYPE, Event, EventStateChangedData, HomeAssistant, callback
from homeassistant.helpers import area_registry as ar, device_registry as dr, entity_registry as er
from homeassistant.helpers import issue_registry as ir
from homeassistant.helpers.dispatcher import async_dispatcher_send
from homeassistant.helpers.event import async_call_later, async_track_state_change_event, async_track_time_interval
from homeassistant.util import dt as dt_util

from .const import (
    COMMAND_UUID,
    DOMAIN,
    REFUSED_WITHIN,
    STATE_UUID,
    UNREACHABLE_AFTER,
    signal_event,
    signal_update,
)
from .dashboard import REFRESH, async_prefs, async_today
from .protocol import PROTOCOL, Config, Session, pack
from .suggest import energy_from_dashboard, meters_of

_LOGGER = logging.getLogger(__name__)

BACKOFF = (1, 2, 5, 10, 30, 60)      # seconds between attempts, the last one repeated
EARLY_MIN = 0.5                      # the knob advertising again cuts a wait short, to a fifth of it,
EARLY_SHARE = 0.2                    # but not below this: it restarted, or came back in range
COALESCE = 0.1                       # a scene's five lights in one write, not five
REGISTRY_SETTLE = 2.0                # an area renamed, a scene added: one resync once it settles
GONE_AFTER = 5.0                     # s connected before an advertisement means the link is gone


class HassWorld:
    """Home Assistant's states, for the protocol."""

    def __init__(self, hass: HomeAssistant) -> None:
        self.hass = hass
        self.today: dict[str, tuple[str, str]] = {}     # today's totals from the meters' statistics

    def dashboard(self, key: str) -> tuple[str, str] | None:
        return self.today.get(key)

    def state(self, entity_id: str) -> tuple[str, dict[str, Any]] | None:
        s = self.hass.states.get(entity_id)
        return (s.state, dict(s.attributes)) if s else None

    def area(self, entity_id: str) -> str | None:
        ent = er.async_get(self.hass).async_get(entity_id)
        if not ent:
            return None
        area_id = ent.area_id
        if not area_id and ent.device_id:
            dev = dr.async_get(self.hass).async_get(ent.device_id)
            area_id = dev.area_id if dev else None
        area = ar.async_get(self.hass).async_get_area(area_id) if area_id else None
        return area.name if area else None

    def home(self) -> tuple[float, float] | None:
        z = self.hass.states.get("zone.home")
        if not z:
            return None
        lat, lon = z.attributes.get("latitude"), z.attributes.get("longitude")
        if isinstance(lat, (int, float)) and isinstance(lon, (int, float)):
            return lat, lon
        return None

    def day_of_month(self) -> int:
        return dt_util.now().day


class Knob:
    """The connection and everything the entities show."""

    def __init__(self, hass: HomeAssistant, entry: ConfigEntry) -> None:
        self.hass = hass
        self.entry = entry
        self.address: str = entry.unique_id or entry.data["address"]
        self.name: str = entry.title
        self.world = HassWorld(hass)
        self.session = Session(Config.from_options(dict(entry.options)), self.world, time.time)
        self.client: BleakClientWithServiceCache | None = None
        self.connected = False
        self.source: str | None = None         # the proxy or adapter it is connected through
        self.source_name: str | None = None
        self.rssi: int | None = None
        self.last_seen: float | None = None
        self.history: deque[tuple[str, str, str | None]] = deque(maxlen=30)
        self.refused: dict[str, str] = {}      # source -> its name: proxies the knob turned away
        self._task: asyncio.Task | None = None
        self._stop = False
        self._seen = asyncio.Event()
        self._disconnected = asyncio.Event()
        self._write_lock = asyncio.Lock()
        self._outbox: list[str] = []
        self._flush_handle: CALLBACK_TYPE | None = None
        self._unsubs: list[CALLBACK_TYPE] = []
        self._connected_at = 0.0
        self._heard = False
        self._down_since = time.monotonic()
        self._unreachable_handle: CALLBACK_TYPE | None = None
        self._watching: list[CALLBACK_TYPE] = []    # follows the config: redone when it changes
        self._registry_handle: CALLBACK_TYPE | None = None
        self._today_at = 0.0

    # ------------------------------------------------------------------ lifecycle ----
    async def async_start(self) -> None:
        self._unsubs.append(bluetooth.async_register_callback(
            self.hass, self._advertised,
            bluetooth.BluetoothCallbackMatcher(address=self.address, connectable=True),
            bluetooth.BluetoothScanningMode.ACTIVE))
        self._watch()
        for ev in (er.EVENT_ENTITY_REGISTRY_UPDATED, dr.EVENT_DEVICE_REGISTRY_UPDATED, ar.EVENT_AREA_REGISTRY_UPDATED):
            self._unsubs.append(self.hass.bus.async_listen(ev, self._registry_changed))
        self._arm_unreachable()
        self._task = self.entry.async_create_background_task(self.hass, self._run(), f"{DOMAIN} {self.address}")

    async def async_stop(self) -> None:
        self._stop = True
        for u in self._unsubs + self._watching:
            u()
        self._unsubs.clear()
        self._watching.clear()
        if self._registry_handle:
            self._registry_handle()
        if self._flush_handle:
            self._flush_handle()
        if self._unreachable_handle:
            self._unreachable_handle()
        self._seen.set()
        if self._task:
            self._task.cancel()
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await self._task
        if self.client:
            with contextlib.suppress(Exception):
                await self.client.disconnect()

    # --------------------------------------------------------------- configuration ----
    def _watch(self) -> None:
        """Follow the states the config shows, and today's totals if it has meters."""
        for u in self._watching:
            u()
        self._watching.clear()
        config = self.session.config
        watched = sorted(config.watched())
        if watched:
            self._watching.append(async_track_state_change_event(self.hass, watched, self._state_changed))
        if config.meters or config.energy_dashboard:
            self._watching.append(async_track_time_interval(self.hass, self._refresh_today, REFRESH))
            self.hass.async_create_task(self._refresh_today())
        else:
            self.world.today = {}

    async def async_reconfigure(self) -> None:
        """New options, applied on the fly: the connection stays, the knob gets a fresh sync."""
        self.name = self.entry.title
        config = Config.from_options(dict(self.entry.options))
        lines = self.session.reconfigure(config)
        self._watch()
        self.send(lines, now=True)

    @callback
    def _registry_changed(self, event: Event) -> None:
        """An area renamed, a device moved, a scene added: the rooms may read differently."""
        if self._registry_handle:
            self._registry_handle()

        @callback
        def _resync(_now: Any) -> None:
            self._registry_handle = None
            if self.connected:
                self.send(self.session.resync(), now=True)
        self._registry_handle = async_call_later(self.hass, REGISTRY_SETTLE, _resync)

    async def _refresh_today(self, _now: Any = None) -> None:
        self._today_at = time.monotonic()
        meters = self.session.config.meters
        if not meters and self.session.config.energy_dashboard:     # set up before the meters were options
            meters = meters_of(energy_from_dashboard(await async_prefs(self.hass)))
        self.world.today = await async_today(self.hass, meters)

    # ----------------------------------------------------------------- advertising ----
    @callback
    def _advertised(self, info: bluetooth.BluetoothServiceInfoBleak, change: bluetooth.BluetoothChange) -> None:
        self.rssi = info.rssi
        if not self.connected:
            self.source = info.source
        elif self.client and time.monotonic() - self._connected_at > GONE_AFTER:
            # It advertises only while nothing is connected to it: it restarted (power, a crash)
            # and this link is dead, though the proxy only notices at the supervision timeout,
            # up to 22 s. Hang up now: the next attempt connects to the knob as it is.
            self._log("gone", "advertising while connected")
            _LOGGER.debug("%s: advertising while connected: reconnecting", self.name)
            client, self.client = self.client, None
            self.hass.async_create_task(self._hang_up(client))
        self._seen.set()
        self._changed()

    async def _hang_up(self, client: Any) -> None:
        with contextlib.suppress(Exception):
            await client.disconnect()
        self._disconnected.set()             # if the proxy had already let it go: down all the same

    def _best_device(self) -> BLEDevice | None:
        """The knob as Home Assistant sees it. Which proxy or adapter connects is Home Assistant's
        choice at each attempt: the strongest with a free slot, fewer failures first, so a proxy
        that goes away or is full fails over to the next by itself."""
        return bluetooth.async_ble_device_from_address(self.hass, self.address, connectable=True)

    def _path(self, client: Any) -> str | None:
        """The proxy or adapter a connection went through. Home Assistant doesn't say so
        publicly: an ESPHome proxy's client knows its source; else the best advertisement's."""
        backend = getattr(client, "_backend", None)
        source = getattr(backend, "_source", None)
        if isinstance(source, str):
            return source
        info = bluetooth.async_last_service_info(self.hass, self.address, connectable=True)
        return info.source if info else None

    # ------------------------------------------------------------------ connection ----
    async def _run(self) -> None:
        attempt = 0
        while not self._stop:
            device = self._best_device()
            if device is None:
                self._seen.clear()
                with contextlib.suppress(asyncio.TimeoutError):
                    await asyncio.wait_for(self._seen.wait(), 300)
                continue
            try:
                await self._connect(device)
                attempt = 0
                await self._disconnected.wait()
            except asyncio.CancelledError:
                raise
            except (BleakError, TimeoutError, asyncio.TimeoutError, OSError) as err:
                _LOGGER.debug("%s: connecting failed: %s", self.name, err)
                self._log("failed", str(err)[:80])
            refused = await self._went_down()
            await self._pause(BACKOFF[min(attempt, len(BACKOFF) - 1)], early=not refused)
            attempt += 1

    async def _pause(self, delay: float, early: bool) -> None:
        """The wait before the next attempt. The knob only advertises while nothing is connected to
        it, so an advertisement means it can be reached now (back from a restart, back in range):
        it ends the wait once a fifth of it has passed. Not after a refusal: the knob would only
        hang up again."""
        if not early:
            await asyncio.sleep(delay)
            return
        self._seen.clear()
        first = min(delay, max(EARLY_MIN, delay * EARLY_SHARE))
        await asyncio.sleep(first)
        if delay > first and not self._stop:
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self._seen.wait(), delay - first)

    async def _connect(self, device: BLEDevice) -> None:
        self._disconnected = asyncio.Event()
        client = await establish_connection(
            BleakClientWithServiceCache, device, self.name,
            disconnected_callback=lambda _c: self.hass.loop.call_soon_threadsafe(self._disconnected.set),
            ble_device_callback=self._best_device,
            max_attempts=3,
        )
        self.client = client
        self._connected_at = time.monotonic()
        self._heard = False
        self.source = self._path(client)
        self.source_name = self._scanner_name(self.source)
        self.session.connected()
        # Up before the subscription: the knob says hello and asks for a sync as soon as it lands,
        # possibly before start_notify returns, and the answer must not be dropped.
        self.connected = True
        try:
            await client.start_notify(COMMAND_UUID, self._notified)
        except BaseException:
            self.connected = False
            with contextlib.suppress(Exception):
                await client.disconnect()
            self.client = None
            raise
        self._down_since = 0.0
        self._cancel_unreachable()
        ir.async_delete_issue(self.hass, DOMAIN, f"unreachable_{self.entry.entry_id}")
        self._log("connected", self.source_name or self.source)
        _LOGGER.info("%s: connected through %s", self.name, self.source_name or self.source)
        self._changed()

    def _scanner_name(self, source: str | None) -> str | None:
        if not source:
            return None
        with contextlib.suppress(Exception):
            scanner = bluetooth.async_scanner_by_source(self.hass, source)
            if scanner:
                return scanner.name
        return source

    async def _went_down(self) -> bool:
        """The link is down; true if the knob refused this proxy."""
        was = self.connected
        quick = was and not self._heard and time.monotonic() - self._connected_at < REFUSED_WITHIN
        self.connected = False
        self.client = None
        if self._flush_handle:
            self._flush_handle()
            self._flush_handle = None
        self._outbox.clear()
        if was:
            self._log("refused" if quick else "disconnected", self.source_name or self.source)
            _LOGGER.info("%s: %s", self.name, "refused the proxy" if quick else "disconnected")
        if quick and self.source:
            self._refused(self.source, self.source_name or self.source)
        if not self._down_since:
            self._down_since = time.monotonic()
        self._arm_unreachable()
        self._changed()
        return quick

    def _refused(self, source: str, name: str) -> None:
        """The knob trusts other proxies: it hung up on this one before saying a word."""
        self.refused[source] = name
        ir.async_create_issue(
            self.hass, DOMAIN, f"refused_{self.entry.entry_id}_{source.replace(':', '').lower()}",
            is_fixable=False, severity=ir.IssueSeverity.WARNING, translation_key="refused_proxy",
            translation_placeholders={"knob": self.name, "proxy": name, "address": source})

    def _arm_unreachable(self) -> None:
        if self._unreachable_handle or self._stop:
            return
        self._unreachable_handle = async_call_later(self.hass, UNREACHABLE_AFTER, self._unreachable)

    def _cancel_unreachable(self) -> None:
        if self._unreachable_handle:
            self._unreachable_handle()
            self._unreachable_handle = None

    @callback
    def _unreachable(self, _now: Any) -> None:
        self._unreachable_handle = None
        if self.connected:
            return
        ir.async_create_issue(
            self.hass, DOMAIN, f"unreachable_{self.entry.entry_id}",
            is_fixable=False, severity=ir.IssueSeverity.WARNING, translation_key="unreachable",
            translation_placeholders={"knob": self.name, "address": self.address,
                                      "minutes": str(UNREACHABLE_AFTER // 60)})

    # --------------------------------------------------------------------- receive ----
    def _notified(self, _char: Any, data: bytearray) -> None:
        text = bytes(data).decode(errors="replace").strip("\x00").strip()
        if text:
            self.hass.loop.call_soon_threadsafe(self._received, text)

    @callback
    def _received(self, text: str) -> None:
        if not self._heard:
            self._heard = True
            if self.source in self.refused:      # it talks to this proxy now: trusted after all
                self.refused.pop(self.source)
                ir.async_delete_issue(self.hass, DOMAIN,
                                      f"refused_{self.entry.entry_id}_{self.source.replace(':', '').lower()}")
        self.last_seen = time.time()
        if text.strip() == "energy" and (self.session.config.meters or self.session.config.energy_dashboard) \
                and time.monotonic() - self._today_at > 60:
            self.hass.async_create_task(self._refresh_today())   # this answer from the last; the next fresh
        res = self.session.handle(text)
        if res.then_car:                         # the wish: its new state, once it is switched
            self.hass.async_create_task(self._calls_then_car(res.calls))
        else:
            for call in res.calls:
                self.hass.async_create_task(self._call(call))
        for kind, data in res.events:
            if kind == "restarted":              # a new boot token in hello: not just a reconnect
                self._log("restarted", data["reason"])
                (_LOGGER.debug if data["planned"] else _LOGGER.warning)(
                    "%s: restarted (%s)", self.name, data["reason"])
            async_dispatcher_send(self.hass, signal_event(self.entry.entry_id), kind, data)
        if text.startswith("hello "):
            self._hello()
        if res.lines:
            self.send(res.lines, now=True)
        self._changed()

    def _hello(self) -> None:
        issue = f"protocol_{self.entry.entry_id}"
        p = self.session.protocol
        if p is not None and p != PROTOCOL:
            ir.async_create_issue(
                self.hass, DOMAIN, issue, is_fixable=False, severity=ir.IssueSeverity.ERROR,
                translation_key="protocol_mismatch",
                translation_placeholders={"knob": self.name, "theirs": str(p), "ours": str(PROTOCOL),
                                          "update": "the knob" if p < PROTOCOL else "this integration"})
        else:
            ir.async_delete_issue(self.hass, DOMAIN, issue)
        dev = dr.async_get(self.hass).async_get_device(identifiers={(DOMAIN, self.address)})
        if dev and self.session.version and dev.sw_version != self.session.version:
            dr.async_get(self.hass).async_update_device(dev.id, sw_version=self.session.version)

    async def _calls_then_car(self, calls: list[Any]) -> None:
        for call in calls:
            await self._call(call, blocking=True)
        self.send(self.session.car_lines(), now=True)

    async def _call(self, call: Any, blocking: bool = False) -> None:
        try:
            await self.hass.services.async_call(call.domain, call.service, dict(call.data),
                                                target={"entity_id": call.entities}, blocking=blocking)
        except Exception as err:  # noqa: BLE001 - a missing service or a refused value: logged, not fatal
            _LOGGER.warning("%s: %s.%s failed: %s", self.name, call.domain, call.service, err)

    # ------------------------------------------------------------------------ send ----
    @callback
    def _state_changed(self, event: Event[EventStateChangedData]) -> None:
        if self.connected:
            self.send(self.session.state_changed(event.data["entity_id"]))

    @callback
    def send(self, lines: list[str], now: bool = False) -> None:
        """Queue lines; a short wait first lets the changes of one moment share a write."""
        if not lines or not self.connected:
            return
        self._outbox += lines
        if now:
            if self._flush_handle:
                self._flush_handle()
                self._flush_handle = None
            self.hass.async_create_task(self._flush())
        elif not self._flush_handle:
            self._flush_handle = async_call_later(self.hass, COALESCE, self._flush_later)

    @callback
    def _flush_later(self, _now: Any) -> None:
        self._flush_handle = None
        self.hass.async_create_task(self._flush())

    async def _flush(self) -> None:
        async with self._write_lock:
            lines, self._outbox = self._outbox, []
            client = self.client
            if not lines or not client or not self.connected:
                return
            for w in pack(lines):
                try:
                    await client.write_gatt_char(STATE_UUID, w.encode(), response=False)
                except (BleakError, TimeoutError, asyncio.TimeoutError, OSError) as err:
                    # What the knob has is uncertain now, and the link is in trouble: hang up.
                    # On reconnecting the knob says hello and asks for a full sync.
                    _LOGGER.debug("%s: write failed, reconnecting: %s", self.name, err)
                    self._log("write failed", str(err)[:80])
                    with contextlib.suppress(Exception):
                        await client.disconnect()
                    return

    # ---------------------------------------------------------- for the entities ----
    def message(self, text: str) -> None:
        self.send(self.session.message(text), now=True)

    def find(self) -> None:
        self.send(self.session.find(), now=True)

    def install_update(self) -> None:
        self.send(self.session.update(), now=True)

    def resync(self) -> None:
        self.send(self.session.sync(), now=True)

    def _log(self, what: str, detail: str | None) -> None:
        self.history.append((dt_util.utcnow().isoformat(timespec="seconds"), what, detail))

    @callback
    def _changed(self) -> None:
        async_dispatcher_send(self.hass, signal_update(self.entry.entry_id))

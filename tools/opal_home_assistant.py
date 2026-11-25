"""Forward OPAL's USB smart-home requests to an explicitly configured local Home Assistant."""
import argparse
from getpass import getpass
from ipaddress import ip_address
import json
from math import isfinite
import os
import re
import socket
import sys
from time import monotonic, sleep
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

POLL_SECONDS = 2.0
HTTP_TIMEOUT = 1.2
REQUEST = re.compile(rb"opal_smart: request id=(\d{1,5}) set=([012])\b")
BRIDGE_UP, LIGHT_VALID, LIGHT_ON, TEMP_VALID, FAILED = (1, 2, 4, 8, 16)


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *_args):
        return None


def local_url(url):
    parsed = urlsplit(url)
    if (parsed.scheme not in ("http", "https") or parsed.username or parsed.password
            or parsed.query or parsed.fragment or not parsed.hostname or parsed.path not in ("", "/")):
        raise ValueError("Supply a local Home Assistant origin, including scheme and port.")
    addresses = {item[4][0] for item in socket.getaddrinfo(
        parsed.hostname, parsed.port or (443 if parsed.scheme == "https" else 80), type=socket.SOCK_STREAM)}
    if not addresses or any(not (ip_address(value).is_private or ip_address(value).is_link_local)
                            for value in addresses):
        raise ValueError("Home Assistant must resolve to a private or loopback address.")
    return url.rstrip("/")


class HomeAssistant:
    def __init__(self, url, token, light, sensor=None):
        if not re.fullmatch(r"light\.[a-z0-9_]+", light):
            raise ValueError("Use a light.* entity for --light.")
        if sensor and not re.fullmatch(r"sensor\.[a-z0-9_]+", sensor):
            raise ValueError("Use a sensor.* entity for --temperature.")
        self.url, self.token = local_url(url), token
        self.light, self.sensor = light, sensor
        self.opener = build_opener(ProxyHandler({}), NoRedirect())

    def call(self, path, body=None):
        data = None if body is None else json.dumps(body).encode("utf-8")
        request = Request(self.url + path, data=data, headers={
            "Authorization": "Bearer " + self.token,
            "Content-Type": "application/json",
            "Accept": "application/json",
        })
        with self.opener.open(request, timeout=HTTP_TIMEOUT) as result:
            return json.loads(result.read(65536))

    def read(self):
        flags, temperature = 0, 0
        try:
            light = self.call("/api/states/" + self.light)
            flags |= BRIDGE_UP
            if light.get("state") in ("on", "off"):
                flags |= LIGHT_VALID
                if light["state"] == "on":
                    flags |= LIGHT_ON
        except HTTPError as e:
            if e.code == 404:
                flags |= BRIDGE_UP
            else:
                raise
        if self.sensor and flags & BRIDGE_UP:
            try:
                reading = self.call("/api/states/" + self.sensor)
                value = float(reading["state"])
                unit = reading.get("attributes", {}).get("unit_of_measurement")
                if unit == "°F":
                    value = (value - 32) / 1.8
                if unit in ("°C", "°F") and isfinite(value) and -50 <= value <= 100:
                    temperature, flags = round(value * 10), flags | TEMP_VALID
            except (URLError, TimeoutError, ValueError, KeyError, TypeError):
                pass
        return flags, temperature

    def set_light(self, enabled):
        action = "turn_on" if enabled else "turn_off"
        self.call("/api/services/light/" + action, {"entity_id": self.light})


def snapshot(connection, ident, flags, temperature):
    line = f"opal hs {ident} {flags} {temperature}\n".encode("ascii")
    if len(line.rstrip()) > 23:
        raise ValueError("OPAL serial record too long.")
    connection.write(line)


def refresh(gateway):
    try:
        return gateway.read()
    except (URLError, TimeoutError, ValueError, TypeError) as error:
        print(f"Home Assistant not ready ({type(error).__name__}).", file=sys.stderr)
        return 0, 0


def service(connection, gateway):
    next_poll = 0.0
    flags, temperature = 0, 0
    seen_at = 0.0
    pending = b""
    while True:
        pending = (pending + connection.readline(512))[-512:]
        found = REQUEST.search(pending) if pending.endswith(b"\n") else None
        if pending.endswith(b"\n"):
            pending = b""
        if found:
            ident, setting = map(int, found.groups())
            if not 0 < ident <= 65535:
                continue
            outcome = 0
            started = monotonic()
            if setting != 2:
                fresh = monotonic() - seen_at <= 2 * POLL_SECONDS
                if not fresh or not flags & LIGHT_VALID:
                    outcome = FAILED
                else:
                    try:
                        gateway.set_light(setting == 1)
                    except (URLError, TimeoutError, ValueError, TypeError):
                        outcome = FAILED
            flags, temperature = refresh(gateway)
            if setting != 2:
                while (not outcome and flags & LIGHT_VALID and bool(flags & LIGHT_ON) != bool(setting)
                       and monotonic() - started < 2.35):
                    # An integration can publish the reported state shortly after its action returns.
                    sleep(0.15)
                    flags, temperature = refresh(gateway)
                if not flags & LIGHT_VALID or bool(flags & LIGHT_ON) != bool(setting):
                    outcome = FAILED
            if not flags & BRIDGE_UP:
                outcome = FAILED
            snapshot(connection, ident, flags | outcome, temperature)
            seen_at = monotonic()
            next_poll = seen_at + POLL_SECONDS
        if monotonic() >= next_poll:
            flags, temperature = refresh(gateway)
            seen_at = monotonic()
            snapshot(connection, 0, flags, temperature)
            next_poll = seen_at + POLL_SECONDS


def main():
    import serial
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--url", required=True)
    parser.add_argument("--light", required=True)
    parser.add_argument("--temperature")
    args = parser.parse_args()
    token = os.environ.get("OPAL_HA_TOKEN") or getpass("Home Assistant access token: ")
    if not token:
        parser.error("Home Assistant access token required.")
    try:
        gateway = HomeAssistant(args.url, token, args.light, args.temperature)
    except (ValueError, OSError) as error:
        parser.error(str(error))
    with serial.Serial(port=None, baudrate=115200, timeout=0.2, write_timeout=1) as connection:
        connection.port, connection.dtr, connection.rts = args.port, False, False
        connection.open()
        try:
            service(connection, gateway)
        except KeyboardInterrupt:
            return


if __name__ == "__main__":
    main()

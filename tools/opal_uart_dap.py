"""Local OpenOCD CMSIS-DAP TCP to OPAL UART1 bridge."""

from __future__ import annotations

import argparse
import logging
import re
import secrets
import socket
import struct
import time
import zlib


LOG = logging.getLogger("opal-uart-dap")
LOOPBACK = "127.0.0.1"
TCP_HEADER = struct.Struct("<4sHBB")
TCP_MAGIC = b"DAP\x00"
TCP_REQUEST = 1
TCP_RESPONSE = 2
MAX_DAP = 1024
MIN_DAP = 64

UART_HEADER = struct.Struct("<BBQH")
CRC = struct.Struct("<I")
LENGTH = struct.Struct("<H")
UART_VERSION = 1
UART_BAUD = 460800
UART_OPEN = 1
UART_DATA = 2
UART_CLOSE = 3
UART_KEEPALIVE = 4
UART_ACK = 0x80
UART_ERROR = 0xFF
UART_HELLO = b"OPAL-DAP"
MAX_RAW = UART_HEADER.size + MAX_DAP + CRC.size
MAX_ENCODED = MAX_RAW + MAX_RAW // 254 + 1
MAX_SEQUENCE = (1 << 32) - 1
KEEPALIVE_SECONDS = 2.0
RESPONSE_TIMEOUT = 0.35
FRAME_TIMEOUT = 2.0


class BridgeError(Exception):
    """Failure code safe for metadata-only logging."""


def cobs_encode(raw: bytes) -> bytes:
    encoded = bytearray(1)
    code_index = 0
    code = 1
    for value in raw:
        if value:
            encoded.append(value)
            code += 1
        if not value or code == 255:
            encoded[code_index] = code
            code_index = len(encoded)
            encoded.append(0)
            code = 1
    encoded[code_index] = code
    return bytes(encoded)


def cobs_decode(encoded: bytes) -> bytes:
    raw = bytearray()
    start = 0
    while start < len(encoded):
        code = encoded[start]
        end = start + code
        if code == 0 or end > len(encoded):
            raise BridgeError("uart-cobs")
        raw.extend(encoded[start + 1:end])
        if code != 255 and end < len(encoded):
            raw.append(0)
        start = end
    return bytes(raw)


def encode_uart(kind: int, transaction: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_DAP:
        raise BridgeError("uart-payload-size")
    body = UART_HEADER.pack(UART_VERSION, kind, transaction, len(payload)) + payload
    return b"\x00" + cobs_encode(body + CRC.pack(zlib.crc32(body))) + b"\x00"


def decode_uart(encoded: bytes) -> tuple[int, int, bytes]:
    if not encoded or len(encoded) > MAX_ENCODED or b"\x00" in encoded:
        raise BridgeError("uart-frame-size")
    raw = cobs_decode(encoded)
    if not UART_HEADER.size + CRC.size <= len(raw) <= MAX_RAW:
        raise BridgeError("uart-frame-size")
    version, kind, transaction, size = UART_HEADER.unpack_from(raw)
    body = raw[:-CRC.size]
    if version != UART_VERSION or size != len(body) - UART_HEADER.size:
        raise BridgeError("uart-header")
    if CRC.unpack_from(raw, len(body))[0] != zlib.crc32(body):
        raise BridgeError("uart-crc")
    return kind, transaction, body[UART_HEADER.size:]


def receive_exact(sock: socket.socket, size: int, deadline: float) -> bytes:
    data = bytearray()
    while len(data) < size:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise BridgeError("tcp-frame-timeout")
        sock.settimeout(remaining)
        try:
            part = sock.recv(size - len(data))
        except TimeoutError:
            raise BridgeError("tcp-frame-timeout") from None
        if not part:
            raise BridgeError("tcp-frame-truncated")
        data.extend(part)
    return bytes(data)


def receive_request(sock: socket.socket, first: bytes, limit: int) -> bytes:
    deadline = time.monotonic() + FRAME_TIMEOUT
    header = first + receive_exact(sock, TCP_HEADER.size - len(first), deadline)
    signature, size, kind, reserved = TCP_HEADER.unpack(header)
    if signature != TCP_MAGIC or kind != TCP_REQUEST or reserved != 0:
        raise BridgeError("tcp-header")
    if not 1 <= size <= limit:
        raise BridgeError("tcp-payload-size")
    return receive_exact(sock, size, deadline)


class UartLink:
    def __init__(self, port, response_timeout: float = RESPONSE_TIMEOUT):
        self.port = port
        self.response_timeout = response_timeout
        self.session = 1 + secrets.randbelow(MAX_SEQUENCE)
        self.sequence = 0
        self.buffer = bytearray()
        self.discarding = False

    def _extract_frame(self) -> bytes | None:
        while self.buffer:
            end = self.buffer.find(0)
            if end < 0:
                if self.discarding or len(self.buffer) > MAX_ENCODED:
                    self.buffer.clear()
                    self.discarding = True
                break
            encoded = bytes(self.buffer[:end])
            del self.buffer[:end + 1]
            discard = self.discarding
            self.discarding = False
            if encoded and not discard:
                return encoded
        return None

    def exchange(self, kind: int, data: bytes = b"", *, timeout: float | None = None) -> bytes:
        if self.sequence == MAX_SEQUENCE:
            raise BridgeError("uart-sequence-exhausted")
        self.sequence += 1
        transaction = (self.session << 32) | self.sequence
        frame = encode_uart(kind, transaction, data)
        budget = self.response_timeout if timeout is None else timeout
        deadline = time.monotonic() + budget
        try:
            self.port.write_timeout = budget
            if self.port.write(frame) != len(frame):
                raise BridgeError("uart-short-write")
            while (remaining := deadline - time.monotonic()) > 0:
                encoded = self._extract_frame()
                if encoded is None:
                    self.port.timeout = remaining
                    waiting = min(256, self.port.in_waiting)
                    chunk = self.port.read(max(1, waiting))
                    self.buffer.extend(chunk)
                    continue
                try:
                    reply_kind, reply_transaction, reply = decode_uart(encoded)
                except BridgeError:
                    continue
                if reply_transaction != transaction:
                    continue
                if reply_kind == UART_ERROR and len(reply) == 1:
                    raise BridgeError(f"uart-device-error-{reply[0]:02x}")
                if reply_kind != (kind | UART_ACK):
                    raise BridgeError("uart-reply-kind")
                return reply
        except OSError:
            raise BridgeError("uart-io") from None
        raise BridgeError("uart-response-timeout")

    def open_session(self) -> int:
        ack = self.exchange(UART_OPEN, UART_HELLO)
        if len(ack) != LENGTH.size:
            raise BridgeError("uart-handshake")
        (limit,) = LENGTH.unpack(ack)
        if not MIN_DAP <= limit <= MAX_DAP:
            raise BridgeError("uart-handshake-limit")
        return limit

    def keepalive(self) -> None:
        if self.exchange(UART_KEEPALIVE):
            raise BridgeError("uart-keepalive-ack")

    def close_session(self) -> None:
        if self.exchange(UART_CLOSE, timeout=min(self.response_timeout, 0.15)):
            raise BridgeError("uart-close-ack")


def serve_client(sock: socket.socket, link: UartLink, idle_timeout: float) -> None:
    packets = 0
    request_bytes = 0
    response_bytes = 0
    try:
        limit = link.open_session()
        LOG.info("UART session accepted, packet_limit=%d", limit)
        idle_deadline = time.monotonic() + idle_timeout
        while (idle_remaining := idle_deadline - time.monotonic()) > 0:
            sock.settimeout(min(KEEPALIVE_SECONDS, idle_remaining))
            try:
                first = sock.recv(1)
            except TimeoutError:
                if time.monotonic() < idle_deadline:
                    link.keepalive()
                continue
            if not first:
                return
            req = receive_request(sock, first, limit)
            reply = link.exchange(UART_DATA, req)
            if not 1 <= len(reply) <= limit:
                raise BridgeError("uart-dap-payload-size")
            sock.settimeout(FRAME_TIMEOUT)
            sock.sendall(TCP_HEADER.pack(TCP_MAGIC, len(reply), TCP_RESPONSE, 0) + reply)
            packets += 1
            request_bytes += len(req)
            response_bytes += len(reply)
            idle_deadline = time.monotonic() + idle_timeout
        raise BridgeError("tcp-idle-timeout")
    except OSError:
        raise BridgeError("tcp-io") from None
    finally:
        try:
            link.close_session()
        except BridgeError as exc:
            LOG.warning("UART close pending device lease, code=%s", exc)
        LOG.info("Session ended, packets=%d request_bytes=%d response_bytes=%d",
                 packets, request_bytes, response_bytes)


def parse_com(value: str) -> str:
    port = value.upper()
    if not re.fullmatch(r"COM[1-9][0-9]{0,3}", port) or port == "COM7":
        raise argparse.ArgumentTypeError("select a canonical separate USB-TTL COM port; COM7 is reserved")
    return port


def check_port_identity(port: str, candidates) -> None:
    port = parse_com(port)
    matches = [candidate for candidate in candidates if candidate.device.upper() == port]
    if len(matches) != 1 or matches[0].vid is None or matches[0].pid is None:
        raise BridgeError("usb-uart-port-not-found")
    if (matches[0].vid, matches[0].pid) == (0x303A, 0x1001):
        raise BridgeError("reserved-native-esp-usb-port")


def open_usb_serial(port: str):
    try:
        import serial
        from serial.tools.list_ports import comports
    except ImportError:
        raise BridgeError("pyserial-required") from None
    device = None
    try:
        check_port_identity(port, comports())
        device = serial.Serial(baudrate=UART_BAUD, timeout=RESPONSE_TIMEOUT,
                               write_timeout=RESPONSE_TIMEOUT)
        device.port = port
        device.dtr = False
        device.rts = False
        device.open()
        return device
    except OSError:
        if device is not None:
            device.close()
        raise BridgeError("usb-uart-open") from None


def serve_once(port: int, accept_timeout: float, idle_timeout: float, open_port) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        listener.bind((LOOPBACK, port))
        listener.listen(1)
        listener.settimeout(accept_timeout)
        LOG.info("Listening once on %s:%d", LOOPBACK, listener.getsockname()[1])
        try:
            client, _ = listener.accept()
        except TimeoutError:
            raise BridgeError("tcp-accept-timeout") from None
    # The listening socket and any backlog are closed before UART opens.
    with client:
        client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        with open_port() as device:
            serve_client(client, UartLink(device), idle_timeout)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True, type=parse_com, metavar="COMn")
    parser.add_argument("--tcp-port", type=int, default=4441)
    parser.add_argument("--accept-seconds", type=int, default=30)
    parser.add_argument("--idle-seconds", type=int, default=300)
    args = parser.parse_args(argv)
    if not 1024 <= args.tcp_port <= 65535:
        parser.error("--tcp-port must be 1024–65535")
    if not 1 <= args.accept_seconds <= 600 or not 1 <= args.idle_seconds <= 3600:
        parser.error("--accept-seconds must be 1–600 and --idle-seconds 1–3600")
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(message)s")
    try:
        serve_once(args.tcp_port, args.accept_seconds, args.idle_seconds,
                   lambda: open_usb_serial(args.serial))
    except BridgeError as exc:
        LOG.error("Bridge stopped, code=%s", exc)
        return 1
    except OSError:
        LOG.error("Bridge stopped, code=host-socket-or-port-io")
        return 1
    except KeyboardInterrupt:
        LOG.info("Bridge stopped by operator")
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""dApp side of the E3 data channel (``docs/dapp/e3_data_channel.md``).

The data channel is an ``AF_UNIX`` ``SOCK_SEQPACKET`` connection to the RAN, on
the same host. The dApp presents the token of its E3 setup response and then
receives, for every shared region it is granted, one small message and the
file descriptor of the region (``SCM_RIGHTS``). Mirrors
``include/ocudu/dapp/e3/data_channel_protocol.h``; all integers are
little-endian and every message is one packet.

:class:`E3Client` drives this module by itself; a dApp uses it directly only
to read regions without the rest of the client.
"""
from __future__ import annotations

import array
import os
import select
import socket
import struct
from typing import Dict, Optional

from .shared_region import SharedRegion, SharedRegionError, SharedRegionReader

MAGIC = 0x43443345  # "E3DC"
VERSION = 1
HEADER = struct.Struct("<IBBH")  # magic, version, type, body_bytes
HELLO = struct.Struct("<16sHH")  # token, dapp_identifier, reserved
HELLO_ACK = struct.Struct("<B3x16s")  # status, resume_token
REGION = struct.Struct("<QQHHHHB7x")  # region_bytes, row_bytes, header_bytes, row_header_bytes, nof_rows, layout_version, name_bytes
REVOKE = struct.Struct("<B3x")  # name_bytes
BYE = struct.Struct("<B3x")  # reason
MAXIMUM_PACKET_BYTES = 128
MAXIMUM_NAME_BYTES = 63
TOKEN_BYTES = 16

TYPE_HELLO = 1
TYPE_HELLO_ACK = 2
TYPE_REGION = 3
TYPE_REVOKE = 4
TYPE_BYE = 5

STATUS_ACCEPTED = 0


BYE_OVERLOADED = 3


class DataChannelError(RuntimeError):
    pass


class DataChannelBusy(DataChannelError):
    """The RAN had too many unauthenticated connections; the token was not spent."""


def _address(path: str) -> str:
    """A leading '@' names the abstract namespace."""
    if len(path) < 2 or "\0" in path:
        raise DataChannelError("invalid data channel path")
    return "\0" + path[1:] if path.startswith("@") else path


class DataChannelClient:
    """One dApp session on the data channel: the connection and the regions received on it.

    ``connect`` presents a token. ``poll`` takes what arrived: it maps announced regions
    read-only and closes revoked ones. After a loss of the connection the regions stay mapped,
    and ``connect`` with :attr:`resume_token` makes the RAN send them again.
    """

    def __init__(self, *, maximum_region_bytes: int = 256 * 1024 * 1024):
        self._socket: Optional[socket.socket] = None
        self._regions: Dict[str, SharedRegionReader] = {}
        self._maximum_region_bytes = maximum_region_bytes
        self.path: Optional[str] = None
        self.dapp_id: Optional[int] = None
        #: Token of the next connection of this session, from the last hello acknowledgement.
        self.resume_token: Optional[bytes] = None
        #: Why the last region that arrived could not be mapped, if any.
        self.last_error: Optional[str] = None
        self.regions_received = 0
        self.regions_revoked = 0

    # ------------------------------------------------------------------
    @property
    def connected(self) -> bool:
        return self._socket is not None

    def fileno(self) -> int:
        return self._socket.fileno() if self._socket is not None else -1

    def connect(self, path: str, token: bytes, dapp_id: int, timeout: float = 2.0) -> None:
        """Connect, present ``token`` and wait for the acknowledgement. Raises
        :class:`DataChannelError` when the RAN cannot be reached or refuses the token."""
        if len(token) != TOKEN_BYTES:
            raise DataChannelError("the data channel token is 16 octets")
        self.disconnect()
        channel = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET | socket.SOCK_CLOEXEC)
        try:
            channel.settimeout(timeout)
            channel.connect(_address(path))
            body = HELLO.pack(token, dapp_id, 0)
            self._socket = channel
            try:
                channel.send(HEADER.pack(MAGIC, VERSION, TYPE_HELLO, len(body)) + body)
            except OSError:
                # A channel that is overloaded says so and closes at once: read its answer all the same.
                received = self._receive(0.1)
                if received is None:
                    raise
            else:
                received = self._receive(timeout)
        except DataChannelBusy:
            raise
        except (OSError, DataChannelError) as error:
            self._socket = None
            channel.close()
            raise DataChannelError(f"cannot connect the data channel {path}: {error}") from error
        if received is not None and received[2] >= 0:
            os.close(received[2])
        if received is not None and received[0] == TYPE_BYE and received[1][:1] == bytes([BYE_OVERLOADED]):
            # Nothing was spent: the same token is good for another attempt.
            self.disconnect()
            raise DataChannelBusy("the data channel of the RAN is overloaded")
        if received is None or received[0] != TYPE_HELLO_ACK or len(received[1]) != HELLO_ACK.size:
            self.disconnect()
            raise DataChannelError("the RAN did not acknowledge the data channel hello")
        status, resume = HELLO_ACK.unpack(received[1])
        if status != STATUS_ACCEPTED:
            self.disconnect()
            raise DataChannelError("the RAN refused the data channel token")
        self.path = path
        self.dapp_id = dapp_id
        self.resume_token = resume
        channel.setblocking(False)

    def resume(self, timeout: float = 2.0) -> None:
        """Connect again with the token of the last connection. The RAN sends every region the
        session holds once more."""
        if self.path is None or self.resume_token is None or self.dapp_id is None:
            raise DataChannelError("the data channel was never connected")
        token, self.resume_token = self.resume_token, None
        self.connect(self.path, token, self.dapp_id, timeout)

    def disconnect(self) -> None:
        """Close the connection and keep the mappings."""
        if self._socket is not None:
            try:
                self._socket.close()
            finally:
                self._socket = None

    def close(self) -> None:
        """Close the connection and every mapping."""
        self.disconnect()
        for reader in self._regions.values():
            reader.close()
        self._regions.clear()
        self.resume_token = None

    # ------------------------------------------------------------------
    def _receive(self, timeout: float):
        """One packet as (type, body, fd), or ``None`` when nothing arrived in time."""
        channel = self._socket
        if channel is None:
            return None
        if timeout is not None:
            ready, _, _ = select.select([channel], [], [], timeout)
            if not ready:
                return None
        fds = array.array("i")
        try:
            data, ancillary, flags, _ = channel.recvmsg(
                MAXIMUM_PACKET_BYTES, socket.CMSG_SPACE(4 * fds.itemsize), socket.MSG_CMSG_CLOEXEC | socket.MSG_DONTWAIT
            )
        except (BlockingIOError, InterruptedError):
            return None
        for level, kind, payload in ancillary:
            if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
                fds.frombytes(payload[: len(payload) - (len(payload) % fds.itemsize)])
        # Every descriptor that arrived is owned from here on; all but the first are closed.
        fd = fds[0] if len(fds) else -1
        for extra in fds[1:]:
            os.close(extra)
        try:
            if not data:
                raise DataChannelError("the RAN closed the data channel")
            if flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or len(data) < HEADER.size:
                raise DataChannelError("truncated data channel packet")
            magic, version, kind, body_bytes = HEADER.unpack_from(data)
            if magic != MAGIC or version != VERSION or body_bytes != len(data) - HEADER.size:
                raise DataChannelError("malformed data channel packet")
        except DataChannelError:
            if fd >= 0:
                os.close(fd)
            raise
        return kind, data[HEADER.size :], fd

    def poll(self, timeout: float = 0.0) -> bool:
        """Take the messages that arrived, waiting up to ``timeout`` for the first. Returns
        ``False`` once the connection has ended; the mappings stay."""
        while self._socket is not None:
            try:
                received = self._receive(timeout)
            except (OSError, DataChannelError):
                self.disconnect()
                return False
            if received is None:
                return True
            timeout = 0.0
            kind, body, fd = received
            if kind == TYPE_REGION and len(body) >= REGION.size and fd >= 0:
                self._take_region(body, fd)
            elif kind == TYPE_REVOKE and len(body) >= REVOKE.size and len(body) == REVOKE.size + body[0]:
                if fd >= 0:
                    os.close(fd)
                reader = self._regions.pop(body[REVOKE.size :].decode("utf-8", "replace"), None)
                if reader is not None:
                    reader.close()
                    self.regions_revoked += 1
            else:
                # A bye, or a message the protocol does not have.
                if fd >= 0:
                    os.close(fd)
                self.disconnect()
                return False
        return False

    def _take_region(self, body: bytes, fd: int) -> None:
        region_bytes, row_bytes, header_bytes, row_header_bytes, nof_rows, layout_version, name_bytes = REGION.unpack_from(body)
        if not 1 <= name_bytes <= MAXIMUM_NAME_BYTES or len(body) != REGION.size + name_bytes or row_header_bytes != 64:
            os.close(fd)
            self.last_error = "malformed region message"
            return
        name = body[REGION.size :].decode("utf-8", "replace")
        region = SharedRegion("sharedFd", name, region_bytes, header_bytes, row_bytes, nof_rows, layout_version)
        try:
            reader = SharedRegionReader(region, fd, maximum_bytes=self._maximum_region_bytes)
        except (OSError, ValueError, SharedRegionError) as error:
            self.last_error = f"cannot map region {name}: {error}"
            return
        previous = self._regions.pop(name, None)
        if previous is not None:
            previous.close()
        self._regions[name] = reader
        self.regions_received += 1

    def region(self, name: str, timeout: float = 0.0) -> Optional[SharedRegionReader]:
        """The mapping of the named region, waiting up to ``timeout`` for it to arrive."""
        reader = self._regions.get(name)
        if reader is None and self._socket is not None:
            self.poll(0.0)
            reader = self._regions.get(name)
            if reader is None and timeout > 0:
                self.poll(timeout)
                reader = self._regions.get(name)
        return reader

    @property
    def regions(self) -> Dict[str, SharedRegionReader]:
        return dict(self._regions)

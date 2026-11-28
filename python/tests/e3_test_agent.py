# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Runs ``e3ap_test_server`` (the C++ loopback E3 agent) under a Python test.

The agent prints its port and "ready", then one line per dApp report and per xApp control it was
asked to send. A test may stop it gracefully (the agent releases every dApp first), kill it (the
associations just vanish) and start it again on the same port, which is what a client sees when a
gNB restarts.
"""

from __future__ import annotations

import queue
import socket
import subprocess
import tempfile
import threading
import time
from typing import Optional


def sctp_available() -> bool:
    """True when this kernel lets us open an SCTP association over loopback."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM, socket.IPPROTO_SCTP) as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM, socket.IPPROTO_SCTP) as peer:
                peer.settimeout(2)
                peer.connect(listener.getsockname())
        return True
    except OSError:
        return False


class TestAgent:
    __test__ = False  # not a test case, whatever a collector thinks of the name

    def __init__(self, server: str, period_ms: int = 5, extra_arguments=()):
        self.server = server
        self.period_ms = period_ms
        #: Further "--option value" pairs of the agent, e.g. ("--synthetic-ran", "1").
        self.extra_arguments = list(extra_arguments)
        self.tempdir = tempfile.TemporaryDirectory()
        self.process: Optional[subprocess.Popen] = None
        self.port = 0
        self.lines: "queue.Queue[str]" = queue.Queue()

    def start(self, port: int = 0) -> int:
        """Start the agent; ``port`` 0 lets the kernel choose, and a restart passes the old port."""
        deadline = time.monotonic() + 15
        while True:
            self.process = subprocess.Popen(
                [self.server, "--catalog", self.tempdir.name, "--period-ms", str(self.period_ms),
                 "--e3ap-port", str(port)] + self.extra_arguments,
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            self.port = 0
            while True:
                line = self.process.stdout.readline()
                if not line or line.startswith("ready"):
                    break
                if line.startswith("e3ap_port"):
                    self.port = int(line.split()[1])
            if self.port:
                break
            error = self.process.stderr.read()
            self.process.wait()
            # A port that was just in use may take a moment to bind again.
            if port == 0 or time.monotonic() > deadline:
                raise RuntimeError("test agent did not report its E3AP port: " + error)
            time.sleep(0.2)
        self.lines = queue.Queue()
        threading.Thread(target=self._pump, args=(self.process.stdout, self.lines), daemon=True).start()
        return self.port

    @staticmethod
    def _pump(stream, lines) -> None:
        for line in stream:
            lines.put(line.rstrip("\n"))

    def command(self, text: str) -> None:
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def expect(self, prefix: str, timeout: float = 5.0) -> str:
        """The next stdout line that starts with ``prefix``."""
        deadline = time.monotonic() + timeout
        while True:
            try:
                line = self.lines.get(timeout=max(0.01, deadline - time.monotonic()))
            except queue.Empty:
                raise AssertionError(f"the agent printed no line starting with {prefix!r}") from None
            if line.startswith(prefix):
                return line

    def stop(self) -> None:
        """Graceful shutdown: the agent sends E3-ReleaseMessage to every set-up dApp, then exits."""
        if self.process is None:
            return
        try:
            self.command("quit")
            self.process.wait(timeout=10)
        except Exception:
            self.process.kill()
            self.process.wait()
        self._reap()

    def kill(self) -> None:
        """Abrupt death: no release; the kernel aborts the associations."""
        if self.process is not None:
            self.process.kill()
            self.process.wait()
            self._reap()

    def _reap(self) -> None:
        for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
            try:
                stream.close()
            except Exception:
                pass
        self.process = None

    def cleanup(self) -> None:
        self.stop()
        self.tempdir.cleanup()

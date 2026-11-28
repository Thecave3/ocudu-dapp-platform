# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Command-line front end: ``python3 -m ocudu_e3 <command>``."""

from __future__ import annotations

import argparse
import json
import sys
import time
from typing import Optional

from .e3ap import E3Client, E3Error, SubscriptionConfig
from .isac import TaskState
from .schema import E3AP_DEFAULT_CAPABILITIES, E3AP_DEFAULT_PORT, E3AP_SUPPORTED_CAPABILITIES, TELEMETRY_IDS
from .telemetry import GnbMetricsJsonRecord, PuschCrcRecord, PuschSymbolsRecord


SERVICE_MODEL_ISAC = "E3SM-ISAC"


def _client(args, reconnect: bool = False, capabilities=E3AP_DEFAULT_CAPABILITIES) -> E3Client:
    return E3Client(
        args.host,
        args.port,
        dapp_name=args.dapp_name,
        schema_dir=args.schema_dir,
        timeout=args.timeout,
        capabilities=None if args.root_grammar else capabilities,
        reconnect=reconnect,
    )


def cmd_catalog(args) -> int:
    with _client(args) as client:
        setup = client.setup()
        print(f"RAN {setup.ran_identifier} (E3AP {setup.protocol_version}) assigned dApp id {setup.dapp_id}")
        if setup.capabilities is None:
            print("capabilities: none (root grammar only)")
        else:
            print(f"capabilities granted: {', '.join(sorted(setup.capabilities)) or 'none'}")
        if setup.ran_instance is not None:
            print(f"RAN instance {setup.ran_instance.hex()}")
        for function in setup.ran_functions.values():
            oid = f" (OID {function.oid})" if function.oid else ""
            print(f"- RAN function {function.ran_function_id}: {function.name} {function.version}{oid}")
            if function.control_ids:
                print(f"    control identifiers: {function.control_ids}")
            for stream in function.streams:
                interval = f", default floor {stream.minimum_interval_us / 1000:.0f} ms" if stream.minimum_interval_us else ""
                interval += f", hard floor {stream.hard_floor_interval_us / 1000:.0f} ms" if stream.hard_floor_interval_us else ""
                print(f"    telemetry {stream.telemetry_id:>2} {stream.name:<20} telemetry record (interface 0x{stream.interface_id:08x}{interval})")
                print(f"       {stream.description}")
    return 0


def _summarize(indication) -> str:
    record = indication.record
    prefix = f"[{indication.stream}] cell {indication.cell_id} seq {indication.sequence} dropped {indication.dropped_objects}"
    if isinstance(record, PuschSymbolsRecord):
        sinr = f"{record.sinr_db:.1f} dB" if record.sinr_db is not None else "n/a"
        return f"{prefix} rnti 0x{record.rnti:04x} sfn {record.radio_slot.sfn}.{record.radio_slot.slot} prb {record.nof_prb} mod {record.modulation_bits} sinr {sinr} samples {len(record.equalized_symbols) // 8}"
    if isinstance(record, PuschCrcRecord):
        return f"{prefix} rnti 0x{record.rnti:04x} sfn {record.radio_slot.sfn}.{record.radio_slot.slot} crc {'ok' if record.crc_ok else 'KO'}"
    if isinstance(record, GnbMetricsJsonRecord):
        return f"{prefix} json {len(record.json_bytes)} bytes"
    return f"{prefix} {type(record).__name__} rnti 0x{getattr(record, 'rnti', 0):04x}"


def cmd_subscribe(args) -> int:
    configs = []
    if args.rnti:
        rntis = [int(value, 0) for value in args.rnti]
        configs = [SubscriptionConfig(stream, rnti_filter=rntis, cell_id=args.cell) for stream in args.stream]
    elif args.cell is not None:
        configs = [SubscriptionConfig(stream, cell_id=args.cell) for stream in args.stream]
    # A subscriber runs until it is stopped, so it rides out a RAN restart unless told not to.
    with _client(args, reconnect=not args.no_reconnect) as client:
        client.on_disconnect = lambda reason: print(f"disconnected: {reason}", file=sys.stderr)
        client.on_reconnect = lambda event: print(
            f"reconnected after {event.attempts} attempt(s): dApp id {event.previous_dapp_id} -> {event.dapp_id}, "
            f"subscriptions {event.subscriptions}" + (", RAN restarted" if event.ran_restarted else ""),
            file=sys.stderr,
        )
        client.setup()
        subscription = client.subscribe(args.stream, configs=configs, periodicity_us=args.periodicity_us)
        granted = subscription.granted_periodicity_us
        print(
            f"subscription {subscription.subscription_id} -> telemetry {subscription.telemetry_ids}"
            + (f", granted interval {granted} us" if granted is not None else ""),
            file=sys.stderr,
        )
        deadline = None if args.duration is None else time.monotonic() + args.duration
        count = 0
        for indication in client.indications(timeout=1.0, stop=lambda: deadline is not None and time.monotonic() >= deadline):
            count += 1
            if args.json:
                record = indication.record
                payload = {
                    "stream": indication.stream,
                    "cell_id": indication.cell_id,
                    "sequence": indication.sequence,
                    "dropped_objects": indication.dropped_objects,
                    "record": {k: v for k, v in vars(record).items() if not isinstance(v, (bytes, bytearray))},
                }
                print(json.dumps(payload, default=str))
            else:
                print(_summarize(indication))
            if args.maximum and count >= args.maximum:
                break
        if not args.no_release:
            try:
                client.release()
            except E3Error:
                pass
    return 0


def _print_json(value) -> None:
    print(json.dumps(value, indent=2, sort_keys=True, default=str))


def cmd_inventory(args) -> int:
    with _client(args) as client:
        client.setup()
        _print_json(client.inventory())
    return 0


def cmd_health(args) -> int:
    with _client(args) as client:
        client.setup()
        _print_json(client.health())
    return 0


def cmd_metrics(args) -> int:
    with _client(args) as client:
        client.setup()
        _print_json(client.metrics(args.instance, schema=args.schema))
    return 0


def _task_state_json(indication) -> dict:
    state: TaskState = indication.record
    radio_time = indication.radio_time
    return {
        "cell": state.cell,
        "radio_time": None if radio_time is None else {"frame": radio_time.frame, "slot": radio_time.slot},
        "generation": state.generation,
        "sensing_schedule": state.sensing_schedule,
        "schedule_origin": state.schedule_origin,
        "quiet_windows": [
            {
                "origin": window.origin,
                "dapp_identifier": window.dapp_identifier,
                "prb_ranges": [{"first_prb": first, "nof_prbs": count} for first, count in window.prb_ranges],
                "quietness": window.quietness,
                "start_frame": window.start_frame,
                "start_slot": window.start_slot,
                "duration_slots": window.duration_slots,
                "remaining_slots": window.remaining_slots,
                "repeat_period_slots": window.repeat_period_slots,
                "repeat_count": window.repeat_count,
            }
            for window in state.quiet_windows
        ],
        "muted_permille": state.muted_permille,
    }


def _task_state_text(indication) -> str:
    state: TaskState = indication.record
    radio_time = indication.radio_time
    at = f" at {radio_time.frame}.{radio_time.slot}" if radio_time is not None else ""
    lines = [f"cell {state.cell}{at}: muted share {state.muted_permille}/1000"]
    schedule = state.sensing_schedule
    if schedule is None:
        lines.append("  sensing schedule: none")
    else:
        lines.append(
            f"  sensing schedule: origin {state.schedule_origin} period {schedule['periodSlots']} slots"
            f" offset {schedule['offsetSlots']} duration {schedule['durationSlots']} slots"
            f" quietness {schedule['quietness']}"
        )
    if not state.quiet_windows:
        lines.append("  quiet windows: none")
    for window in state.quiet_windows:
        line = f"  quiet window: origin {window.origin}"
        if window.dapp_identifier is not None:
            line += f" dApp {window.dapp_identifier}"
        line += " PRBs " + ",".join(f"{first}..{first + count - 1}" for first, count in window.prb_ranges)
        if window.start_frame is not None and window.start_slot is not None:
            line += f" start {window.start_frame}.{window.start_slot}"
        if window.duration_slots is not None:
            line += f" duration {window.duration_slots} slots"
        if window.remaining_slots is not None:
            line += f" remaining {window.remaining_slots} slots"
        if window.repeat_count is not None:
            line += f" repeat {window.repeat_count} times every {window.repeat_period_slots} slots"
        lines.append(line + f" quietness {window.quietness}")
    return "\n".join(lines)


def cmd_sensing_tasks(args) -> int:
    with _client(args, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
        function = client.setup().ran_function(SERVICE_MODEL_ISAC)
        if function is None:
            print(f"ocudu_e3: this RAN does not serve {SERVICE_MODEL_ISAC}, whose product sensingTasks lists the "
                  "sensing-slot schedule and the quiet windows", file=sys.stderr)
            return 2
        cells = {cell["cell"] for cell in function.data["cells"]}
        client.subscribe(["sensingTasks"], ran_function=function)
        first = {}
        deadline = time.monotonic() + args.timeout
        while not (cells and cells <= first.keys()) and time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.2)
            if indication is not None and indication.stream == "sensingTasks":
                first.setdefault(indication.record.cell, indication)
        try:
            client.release()
        except E3Error:
            pass
    if not first:
        print(f"ocudu_e3: no sensingTasks record arrived within {args.timeout:g} s", file=sys.stderr)
        return 2
    records = [first[cell] for cell in sorted(first)]
    if args.json:
        _print_json([_task_state_json(record) for record in records])
    else:
        for record in records:
            print(_task_state_text(record))
    return 0


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="ocudu_e3", description="OCUDU E3AP client over SCTP")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=E3AP_DEFAULT_PORT)
    parser.add_argument("--schema-dir", default=None, help="directory holding the E3 ASN.1 modules")
    parser.add_argument("--dapp-name", default="ocudu-e3-cli")
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("--root-grammar", action="store_true",
                        help="request no capabilities: act as a peer of the root grammar (an unpatched libe3 dApp)")
    commands = parser.add_subparsers(dest="command", required=True)

    commands.add_parser("catalog", help="run E3 setup and list RAN functions and streams").set_defaults(func=cmd_catalog)

    subscribe = commands.add_parser("subscribe", help="subscribe to telemetry and print indications")
    subscribe.add_argument("stream", nargs="+", choices=sorted(TELEMETRY_IDS), help="telemetry stream names")
    subscribe.add_argument("--rnti", action="append", help="restrict per-UE streams to this RNTI (repeatable)")
    subscribe.add_argument("--cell", type=int, default=None)
    subscribe.add_argument("--periodicity-us", type=int, default=None,
                           help="requested interval between indications in microseconds; 0 = every event "
                                "(the RAN raises it to the stream's hard floor and reports what it applies)")
    subscribe.add_argument("--no-reconnect", action="store_true",
                           help="exit when the association is lost instead of reconnecting with backoff")
    subscribe.add_argument("--duration", type=float, default=None, help="stop after this many seconds")
    subscribe.add_argument("--maximum", type=int, default=0, help="stop after this many indications")
    subscribe.add_argument("--json", action="store_true", help="print one JSON object per indication")
    subscribe.add_argument("--no-release", action="store_true")
    subscribe.set_defaults(func=cmd_subscribe)

    commands.add_parser("inventory", help="dApp inventory over the management RAN function").set_defaults(func=cmd_inventory)
    commands.add_parser("health", help="aggregate dApp health").set_defaults(func=cmd_health)
    metrics = commands.add_parser("metrics", help="metrics of one dApp instance")
    metrics.add_argument("instance", help="instance identifier (32 hex digits)")
    metrics.add_argument("--schema", action="store_true")
    metrics.set_defaults(func=cmd_metrics)

    sensing_tasks = commands.add_parser(
        "sensing-tasks",
        help="sensing-slot schedule and quiet windows of each cell, from the sensingTasks product of E3SM-ISAC",
    )
    sensing_tasks.add_argument("--json", action="store_true", help="print one JSON array with one object per cell")
    sensing_tasks.set_defaults(func=cmd_sensing_tasks)
    return parser


def main(argv: Optional[list] = None) -> int:
    args = make_parser().parse_args(argv)
    try:
        return args.func(args)
    except E3Error as error:
        print(f"ocudu_e3: {error}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Evidence map for wineslab/libe3#84 and its sub-issues, against libe3 0.6.0.

Two libe3 variants run against the OCUDU agent: `upstream` (libe3 0.6.0 as it is) and `shared`
(the same libe3 with the series in tests/interop/libe3/patches, which declares the additions of the
shared grammar and lets a libe3 dApp ask for capabilities).

Disposition describes interoperability scope, not test success. Known differences are informational
and must never change the CI exit code. Evidence is resolved by exact CTest name against this run,
never inferred from a generic green codec test.
"""

TRACKER = "https://github.com/wineslab/libe3/issues/84"
BASELINE = ("Compared against libe3 0.6.0 (wineslab/libe3 2d337a4, upstream branch fix/109-asn1c-runtime), "
            "unmodified and with the proposed shared-grammar series. The tracker itself audited OCUDU "
            "38fc00bb526c; its descriptions are not assumed to describe this checkout.")

# What each disposition means; rendered in the report.
DISPOSITIONS = {
    "ALIGNED": "OCUDU behaves as libe3 0.6.0 does, or libe3 0.6.0 took OCUDU's behaviour.",
    "PROPOSED": "OCUDU is aligned on what libe3 0.6.0 has and goes further with an addition or rule it proposes to "
                "libe3; the addition is not sent to a peer that did not ask for it.",
    "REMAINING-DIFFERENCE": "An intentional or unresolved difference.",
    "NOT-APPLICABLE": "Concerns libe3 and another peer only; nothing for OCUDU to implement or test.",
    "DOCUMENTED": "Documentation item; no runtime check.",
}


def server(name):
    return "dapp_e3ap_sctp_server." + name


def codec(name):
    return "dapp_e3ap_asn1_codec." + name


def issue(number, topic, disposition, tests, note):
    assert disposition in DISPOSITIONS
    return {"number": number, "url": f"https://github.com/wineslab/libe3/issues/{number}",
            "topic": topic, "disposition": disposition, "tests": tests, "note": note}


SCHEMA = "dapp_e3ap_libe3.interop"
# libe3 0.6.0 as it is upstream.
SCTP = "dapp_e3ap_libe3.e2e_sctp"
ZMQ = "dapp_e3ap_libe3.e2e_zmq"
# libe3 0.6.0 with the proposed shared-grammar series.
SHARED_SCTP = "dapp_e3ap_libe3_shared.e2e_sctp"
SHARED_ZMQ = "dapp_e3ap_libe3_shared.e2e_zmq"
E2E = [SCTP, ZMQ, SHARED_SCTP, SHARED_ZMQ]
APER = codec("writes_what_libe3_writes_for_every_message_of_its_golden_test")
PROTOBUF = "dapp_e3ap_protobuf_codec.decodes_and_reproduces_vectors_from_the_libe3_protobuf_encoder"
PYTHON = "dapp_e3ap_python.cross_language"
REFUSALS = server("refuses_invalid_subscriptions_with_a_cause_and_without_leaking_partial_admission")
GRANTED = server("periodicity_is_microseconds_and_the_response_states_what_the_ran_applies")
GRANTED_RULE = server("granted_interval_follows_stream_override_then_request_then_default_then_hard_floor")
ROOT_PEER = server("root_grammar_peer_is_sent_only_what_its_grammar_has")
AERIAL_ONLY = ("Between libe3 and Aerial (JSON nesting, ZMQ request retry, release handling inside libe3). OCUDU "
               "implements no JSON encoding, by decision, so there is nothing to align or test here.")

# Every sub-issue of #84 (#85-#102, #104-#116, #119, #121) plus the related CI issue #81. Do not
# silently remove an unresolved item when changing the tests.
ISSUES = [
    issue(81, "CI transport execution", "ALIGNED", E2E,
          "The gate runs libe3's own POSIX link over SCTP and its ZMQ link against the agent, for both libe3 "
          "variants. A runner without kernel SCTP does not qualify SCTP; the absence is reported."),
    issue(85, "Encodings and links", "REMAINING-DIFFERENCE",
          [server("serves_both_encodings_and_both_kinds_of_peer_on_one_port"), SCTP, ZMQ],
          "One OCUDU port serves APER and Protobuf, detected per association; libe3's ZMQ link is served too. "
          "JSON is not implemented and will not be (not suited to a low-latency path); libe3's TCP and IPC POSIX "
          "links are not served."),
    issue(86, "JSON message nesting (Aerial)", "NOT-APPLICABLE", [], AERIAL_ONLY),
    issue(87, "Service-model identity", "PROPOSED",
          [server("completes_setup_and_advertises_ran_functions"), ROOT_PEER, codec("setup_additions_round_trip")],
          "Functions 10 and 11 carry ranFunctionName and ranFunctionVersion for peers that stated capabilities; a "
          "libe3 0.6.0 peer gets the entries without them. ranFunctionOid is carried by the codecs and not filled. "
          "The identifier registry is a proposal to libe3, not agreed."),
    issue(88, "Granted values", "ALIGNED", [GRANTED, GRANTED_RULE, SCTP, ZMQ],
          "The subscription response carries the lists, ranFunctionIdentifier and the interval the RAN applies, in "
          "microseconds; the real libe3 dApp reads function 10 and 20000 us."),
    issue(89, "Version acceptance", "ALIGNED",
          [server("accepts_any_version_of_major_one_and_refuses_others_before_allocating_an_id"),
           server("refused_setup_does_not_bind_the_encoding")],
          "Any version 1 or 1.x is accepted; features are selected by capabilities, never by the version text."),
    issue(90, "End of session: release", "ALIGNED",
          [server("tells_an_idle_dapp_that_the_session_ends_before_closing_it"),
           server("stop_releases_every_set_up_dapp_and_closes_the_others"),
           server("enforces_setup_before_procedures_and_takes_a_release_without_answering"), SCTP],
          "The agent sends E3-ReleaseMessage before a close it decides (idle without subscriptions, shutdown); the "
          "libe3 dApp reports released-by-RAN over SCTP. The ZMQ legs do not exercise a stopping RAN."),
    issue(91, "Release handling inside libe3 (Aerial)", "NOT-APPLICABLE", [], AERIAL_ONLY),
    issue(92, "ZMQ request retry (Aerial)", "NOT-APPLICABLE", [], AERIAL_ONLY),
    issue(93, "Idle rule and session cleanup", "PROPOSED",
          [server("quiet_subscription_survives_idle_until_expiry_or_peer_disconnect"),
           server("reclaims_the_slot_of_a_peer_that_vanishes_with_output_pending"),
           server("tells_an_idle_dapp_that_the_session_ends_before_closing_it")],
          "An SCTP association with a live subscription is never closed for idleness; one without is released "
          "after the idle timeout. libe3 releases a silent dApp even when subscribed; OCUDU proposes tying the idle "
          "rule to transport liveness. ZMQ vanished-peer detection is not proved."),
    issue(94, "JSON and ZMQ details (Aerial)", "NOT-APPLICABLE", [], AERIAL_ONLY),
    issue(95, "Subscription lifetime", "ALIGNED",
          [server("subscription_expiry_reclaims_shared_memory_and_admission_budget"),
           server("finite_subscription_expires_despite_continuous_store_lease_renewal"),
           server("modification_without_a_duration_keeps_the_deadline_of_the_subscription")],
          "subscriptionTime is enforced on a monotonic clock from admission; zero or absent is unlimited. Expiry "
          "sends nothing; a later delete gets notFound."),
    issue(96, "Unknown functions and identifiers", "ALIGNED",
          [REFUSALS, server("control_only_subscription_to_the_management_function_has_no_streams"), SCTP, ZMQ],
          "Unknown function, unadvertised telemetry or control identifier and an empty request are refused with "
          "libe3's causes; an advertised control identifier is accepted in a subscription. The libe3 dApp reads "
          "cause 6 and the detail text."),
    issue(97, "Repeated subscriptions", "PROPOSED",
          [server("repeated_request_returns_the_subscription_it_names_even_at_capacity"),
           server("request_differing_in_any_field_but_the_duration_is_a_new_subscription")],
          "A request equal to a live subscription in every parameter but its duration returns that subscription; "
          "one that differs is a new subscription. Without subscriptionData this is libe3's rule; with it, the "
          "parameter-aware rule is a proposal to libe3."),
    issue(98, "Periodicity unit and range", "ALIGNED",
          [GRANTED, server("hard_floor_and_millisecond_overrides_survive_store_lease_recovery"), SCTP, ZMQ],
          "Microseconds, 0..60000000, in requests and responses. minimumIntervalMs inside the telemetry service "
          "model's subscription data stays in milliseconds: it is service-model content, not E3AP."),
    issue(99, "Identifier range and reuse", "PROPOSED",
          [server("hands_out_fresh_identifiers_in_ascending_order_from_one_pool"),
           server("used_up_pool_reuses_the_identifier_freed_longest_ago_once_its_quarantine_is_over"), SCTP, ZMQ],
          "One pool 1..65535 for every peer, as libe3 asked. OCUDU reuses the identifier freed longest ago, after a "
          "quarantine, where libe3 reuses the lowest free one; the rule is proposed to libe3 and is not a wire "
          "change. Two libe3 dApps in a row get different identifiers."),
    issue(100, "Reasons on negative responses", "ALIGNED",
          [REFUSALS, server("control_refusals_state_their_cause"), APER, SCTP, ZMQ],
          "cause and detail at libe3's positions on every refusal, to every peer."),
    issue(101, "Interop documentation", "DOCUMENTED", [],
          "tests/interop/libe3/README.md, docs/dapp/e3_wire.md and docs/dapp/e3_alignment.md describe libe3 0.6.0, "
          "both variants, the proposed series and this report. Documentation review is not a runtime test."),
    issue(102, "Conformance fixtures", "ALIGNED", [APER, PROTOBUF, SCHEMA, ZMQ],
          "Twenty messages of libe3 0.6.0's own encoders are pinned in APER and in Protobuf and rechecked against "
          "the linked libe3. Three APER vectors that carry an addition differ by the wider presence bitmap of the "
          "shared grammar and are equal in content. A vector set shared by both CIs is proposed, not agreed."),
    issue(104, "SCTP association topology", "ALIGNED", [SCTP, SHARED_SCTP],
          "libe3 0.6.0's POSIX link uses one endpoint per dApp, as OCUDU does; the test runs it unpatched."),
    issue(105, "SCTP framing", "ALIGNED", [SCTP, SHARED_SCTP],
          "One PDU per SCTP message, no length prefix, on both sides. libe3's TCP link (length prefix) is not served."),
    issue(106, "SCTP PPID and streams", "ALIGNED", [SCTP, SHARED_SCTP],
          "PPID 0x00E3A001, procedures on stream 0, indications on stream 1, PPID 0 accepted. The value is not "
          "IANA-assigned; a joint request is proposed and not filed."),
    issue(107, "Socket tuning and admission", "PROPOSED",
          [SCTP, server("streams_multi_megabyte_indications_without_delayed_sack_stalls")],
          "OCUDU presets socket buffers before listen/connect and turns delayed SACK off, and proposes that both "
          "peers do. Loopback IPv4 only is exercised; IPv6, remote networks and libe3's own socket options are not "
          "checked here."),
    issue(108, "Text representation", "ALIGNED", [SCHEMA, APER],
          "Names, versions and text are OCTET STRING with libe3's bounds; plain asn1tools and asn1c agree."),
    issue(109, "ASN.1 compiler and runtime", "ALIGNED", [SCHEMA, SCTP, ZMQ],
          "Both projects generate with asn1c e4ee5e4; libe3 is built without an OCUDU patch for it and runs in a "
          "separate process. OCUDU's own asn1c build adds a fix so its decoder skips every unknown extension "
          "addition; libe3's decoder skips only the first."),
    issue(110, "Payload size and fragmentation", "PROPOSED",
          [server("streams_fragmented_telemetry_indications_to_subscribers"),
           server("drops_objects_above_one_message_for_peers_without_fragmentation"), SHARED_SCTP, SHARED_ZMQ],
          "With the fragmentation capability, payloads above 32 KiB travel in fragments; libe3 with the proposed "
          "series reassembles them. libe3 0.6.0 as it is states no capability and is sent whole payloads of at most "
          "32 KiB; larger objects are dropped and counted."),
    issue(111, "Control answer", "ALIGNED",
          [server("control_gets_one_response_when_it_asks_for_it_or_fails"),
           server("delete_is_always_answered_by_a_subscription_response"), SCTP, ZMQ],
          "One E3-ControlResponse when the control set requestAck, and on every refusal; no earlier acknowledgement; "
          "deletes confirmed by E3-SubscriptionResponse. The libe3 dApp sees no E3-MessageAck in a clean session."),
    issue(112, "Subscription data, by-reference delivery, instance identifiers", "PROPOSED",
          [codec("subscription_additions_round_trip"), codec("indication_and_control_additions_round_trip"),
           server("delivers_large_tensors_by_reference_through_a_shared_region"),
           server("returning_dapp_instance_takes_up_its_identifiers_within_the_grace"),
           "dapp_e3_shared_region.validation"],
          "Declared in the shared grammar and served to peers that state the capability. The proposed libe3 series "
          "declares them and does not act on them, so none is exercised with libe3."),
    issue(113, "Schema bounds", "ALIGNED", [SCHEMA, codec("refuses_values_outside_the_grammar"), APER],
          "The root is libe3 0.6.0's, bounds included. Boundary cases do not exhaust every possible value."),
    issue(114, "Envelope timestamp", "ALIGNED",
          [SCHEMA, APER, PROTOBUF, server("stamps_outbound_pdus_with_the_realtime_clock")],
          "The timestamp is in the root of the envelope on both sides; emitted stamps are checked against the "
          "realtime clock."),
    issue(115, "Response-code extensibility", "ALIGNED", [SCHEMA, APER, PROTOBUF],
          "E3-ResponseCode is closed (positive, negative) on both sides; reasons go in the extensible E3-Cause."),
    issue(116, "Sequence identifiers", "ALIGNED",
          [server("relays_xapp_control_actions_to_the_named_dapp"),
           server("xapp_control_that_asks_gets_the_dapps_control_response_to_the_handler"), SCTP, ZMQ],
          "sequenceId on report, xApp control and dApp control with libe3's optionality; the real session carries "
          "3000000000 end to end and the dApp's answer to an xApp control reaches the RAN side."),
    issue(119, "Granted periodicity and function identifier", "ALIGNED", [GRANTED, GRANTED_RULE, SCTP, ZMQ],
          "The response states the interval the RAN will run at, after stream floors, and the function identifier."),
    issue(121, "dApp re-registers after loss", "PROPOSED",
          [PYTHON, server("returning_dapp_instance_takes_up_its_identifiers_within_the_grace"),
           server("same_instance_on_a_second_association_supersedes_the_live_one")],
          "OCUDU's Python client reconnects by itself with backoff and presents a stable dAppInstance, which lets "
          "the RAN hand back the same identifiers within a grace period; the instance identifier is a proposal to "
          "libe3 and its dApp does not send one."),
]


def issue_coverage(tests):
    statuses = {test["name"]: test["status"] for test in tests}
    rows = []
    for item in ISSUES:
        evidence = [{"test": name, "status": statuses.get(name, "not-run")} for name in item["tests"]]
        states = [entry["status"] for entry in evidence]
        if not states:
            result = "NOT APPLICABLE" if item["disposition"] == "NOT-APPLICABLE" else "DOCUMENTATION"
        elif any(state in ("failed", "error") for state in states):
            result = "FAILED"
        elif all(state == "passed" for state in states):
            result = "TESTED"
        elif any(state == "passed" for state in states):
            result = "PARTIAL"
        else:
            result = "NOT RUN"
        rows.append({**item, "evidence": evidence, "evidence_result": result})
    return rows

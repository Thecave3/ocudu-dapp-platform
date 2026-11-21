# OCUDU Documentation

In this directory, we add documentation that does not belong next to the code of the project.

## Contents

- [agents/](agents/README.md): reference documentation aimed at AI coding agents.
- [dapp/](dapp/README.md): dApp Runtime and E3 management plane guides: quickstart, YAML configuration, E3
  management, wire format and system design. Matching Doxygen pages (`dapp_*`, `e3_*`) are built with the `doxygen`
  CMake target.
- [conformance.md](conformance.md): generated E2 and E3 conformance report: coverage of each specification and open
  divergences.
- [e2/](e2/conformance_tracking.md): E2 guides: conformance tracking and the E2SM-KPM measurement catalogue audit.
- [e2/e2ap_procedures.md](e2/e2ap_procedures.md): the E2AP procedures of the E2 agent, and the subscription lifecycle.
- [e2/multi_ric.md](e2/multi_ric.md): an E2 node of several Near-RT RICs, the arbitration of their controls,
  E2 Connection Update with several associations and the RIC Subscription Audit.
- [e2/e2_bulk_by_reference.md](e2/e2_bulk_by_reference.md): bulk data by reference to a co-located RIC.
- [e2/e2sm_dapp.md](e2/e2sm_dapp.md): E2SM-DAPP, the xApp-dApp relay of
  Northeastern University: architecture, decisions against the reference implementations, how to enable and test it.
- [doxygen/](doxygen/README.md): Doxygen project and the Docker Compose setup that builds the API documentation.
- [nvidia_cuda_build.md](nvidia_cuda_build.md): build prerequisites and CMake options for CUDA acceleration.

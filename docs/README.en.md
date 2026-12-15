# KernBridge Documentation

[中文](README.md) · **English**

Browse KernBridge from the first build through its protocol, architecture, and test records.

## Start here

| Document | What it covers |
| --- | --- |
| [Project home](../README.en.md) | Project overview, quick build, and the two supported paths |
| [Project scope](WORK-SCOPE.md) | Current capabilities, supported paths, and boundaries |
| [Contributing](../CONTRIBUTING.md) | Change conventions and validation |
| [Third-party notices](../THIRD_PARTY_NOTICES.md) | Dependencies, provenance, and license notes |

## Architecture and protocol

| Document | What it covers |
| --- | --- |
| [System architecture](architecture.md) | User-mode SDK, transport boundary, and kernel layers |
| [Dual-load architecture](DUAL-LOAD-ARCHITECTURE.md) | Shared design behind Service/IOCTL and kdmapper/Section |
| [Unified driver and embedded images](UNIFIED-DRIVER-AND-EMBED.md) | Driver entry, image generation, and embedding contract |
| [Protocol](protocol.md) | Wire ABI, request structures, and commands |
| [Primitive coverage](PRIMITIVE-COVERAGE.md) | Process, memory, and thread API scope |
| [Auto naming](AUTO-NAMING.md) | Device and session identity rules |

## Tests and reviews

| Document | What it covers |
| --- | --- |
| [Test coverage review](TEST-COVERAGE.md) | Covered areas, remaining risks, and completeness criteria |
| [Test plan](TEST-PLAN.md) | Unit, integration, mock E2E, and live E2E |
| [Live E2E record](LIVE-E2E-2026-12-15.md) | Live test scope, execution model, and pass criteria |
| [Audit record](AUDIT-2026-12-14.md) | Source review findings from 2026-12-14 |

# Developer Guide

> [简体中文](../../developer-guide/README.md) · **English**

This section is for **plugin authors** and **contributors**. If you just want to use Anomaly in game, head to the [User guide](../user-guide/README.md).

## Suggested reading order

1. [Building from source](building.md) — prerequisites, building with `build.cmd`, running checks, and release packaging.
2. [Architecture overview](architecture.md) — thread domains, service ownership, and hard module boundaries.
3. [Plugin development](plugin-development.md) — write a plugin from scratch with the pure-C ABI v1 SDK (Manifest, capabilities, lifecycle, Profiles, hot reload).
4. [Distributing third-party plugins](plugin-distribution.md) — build a valid ZIP package, host a `pluginmaster.json` catalog, and verify installation.
5. [Contributing guide](contributing.md) — workflow, architectural guardrails, and verification rules.

For exact structs, function signatures, and status codes, see the [API reference](../api-reference/README.md).

## Quick links

| What you want to do | Start here |
| --- | --- |
| Build a runnable package from source | [Building from source](building.md) |
| Understand module ownership and boundaries | [Architecture overview](architecture.md) · `.agents/architecture.md` |
| Write a new plugin | [Plugin development](plugin-development.md) · [Plugin Template](https://github.com/AnomalyNTE/Anomaly-Plugin-Template) · [5 SDK examples](../../../examples/README.md) |
| Publish your plugin to the **Available** tab | [Distributing third-party plugins](plugin-distribution.md) |
| Look up C ABI headers or JSON Schemas | [API reference](../api-reference/README.md) · `include/anomaly/sdk/` · `schemas/` |
| Contribute to the main repo | [Contributing guide](contributing.md) · [`AGENTS.md`](../../../AGENTS.md) |

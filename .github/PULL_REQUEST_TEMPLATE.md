## Summary

Briefly describe what changed, why, and which module owns the change.

## Validation

List the exact configure, build, test, or check commands you ran (or why a check was skipped):

- [ ] Built affected target(s)
- [ ] Ran unit / contract / i18n checks as applicable
- [ ] Checked `git diff --check`

## Public API / Contract Checklist

Complete when touching `include/anomaly/sdk/`, service behavior, Manifest/IPC/Profile schemas, capabilities, or documented plugin contracts. Otherwise mark `N/A`.

- [ ] ABI & layout: struct sizes/versions, enums, service IDs/versions, calling convention, and C/C++ contract tests updated
- [ ] Threading & lifetime: thread affinity, reentrancy, stop/unload ordering, and handle/buffer ownership verified
- [ ] Compatibility & failure modes: status codes, fail-closed checks, capability/schema negotiation, and old/new host–SDK compatibility checked
- [ ] Docs & examples: updated `docs/api-reference/README.md` (and relevant reference pages) and affected examples

See `AGENTS.md` and `docs/api-reference/README.md` for module boundaries and ABI v1 contract rules.

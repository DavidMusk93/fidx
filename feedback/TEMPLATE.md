---
id: "NNNN"
title: "Short descriptive title"
status: proposed
priority: P1
area: [lookup]
created: YYYY-MM-DD
updated: YYYY-MM-DD
target_gain: "e.g. 10x cold lookup latency"
compat: "v1/v2 compatible | introduces v3"
---

# NNNN: Short Descriptive Title

## Summary

One-paragraph statement of the problem, the target outcome, and why it matters
in production.

## First-Principles Root Cause

Cite exact files, functions, line numbers, complexity (`O(N)` vs `O(1)`), I/O
amplification, cache behavior, or hardware limits.

## Architecture / Flow

```text
BEFORE: ...
AFTER:  ...
```

## Proposed Final-Stage Implementation

Concrete, SOTA engineering design with no half-measures.

## Exact Code Targets

- `src/...` — what changes and why
- `include/...` — public API additions/changes
- `docs/...` — wire format or benchmark updates

## Staged Execution Plan & Verification Gates

| Stage | Scope | Target Gain | Acceptance Gate |
| --- | --- | --- | --- |
| 1 | ... | ... | `ctest` + benchmark parity |

## Decision & Verification Log

- **YYYY-MM-DD**: Proposed.

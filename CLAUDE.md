# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Commits

Commit after each meaningful task step, not just at the end. This keeps the history bisectable and lets either party revert to a known-good state if something goes wrong mid-task.

## Code review

After writing non-trivial C or Scheme code, spawn a fresh subagent (or use the `/code-review` skill) to review it before declaring the task done. The subagent should not share context with the writing session — the point is an independent read. Pay particular attention to: array bounds vs loop bounds, off-by-one errors in sexagesimal/numeric code, and cuneiform reader edge cases.

## Security review

After writing non-trivial C or Scheme code, spawn a fresh subagent (or use the `/security-review` skill) to review it before declaring the task done. The subagent should not share context with the writing session — the point is an independent read. Pay particular attention to: array bounds vs loop bounds, off-by-one errors in sexagesimal/numeric code, and cuneiform reader edge cases.

## Bug reports

When you find a real bug in existing code — whether stumbled on while working on something else, or surfaced by a review pass — file it as a GitHub issue (`gh issue create`) rather than only fixing it silently or only mentioning it in conversation. This keeps a durable, searchable record independent of any one session's chat history. Fixing it in the same session afterward, when small and in scope, is still fine and often the right call — the issue documents what was wrong and why, the fix closes it.

## Moved sections

- Build, dependencies, packaging: `docs/guides/building.md`
- Tests: `tests/README.md`
- Architecture, CLI, REPL, modules: `docs/reference/architecture.md`

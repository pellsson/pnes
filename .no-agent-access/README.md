# Agent Configuration Source of Truth

This directory holds the single, agent-agnostic source of truth for AI coding assistant
configurations used by `pnes-studio` (Claude Code, Antigravity, and OpenAI Codex).

Do not read or modify files in this directory during normal TAS or emulator sessions;
`pnes-studio` installs the active target's files into the repository root automatically.

## Layout

- `BASE.md` — Base project instructions installed as `CLAUDE.md` or `AGENTS.md`.
- `skills/<name>.md` — Agnostic skill definitions using `{{shared:<file>}}` and `{{agent}}`
  placeholders, expanded when installed into the active agent's skills folder.
- `skills/shared/` — Reference documents shared across multiple skills.
- `mcp/servers.json` — Agnostic MCP server descriptors converted to each agent's native
  MCP configuration format (`.mcp.json`, `.agents/plugins/pnes/mcp_config.json`, or
  `.codex/config.toml`).
- `claude/`, `agy/`, `codex/` — Optional per-agent overrides:
  - `BASE.append.md` is appended to the installed base instructions file.
  - `files/` (if present) is copied verbatim into the repository root.

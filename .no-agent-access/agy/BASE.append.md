## pnes-tas MCP server

The `pnes-tas` emulator and TAS tools are provided by the plugin MCP server `pnes_pnes-tas`.
Its tools are lazy-loaded under `<mcp_servers>`, not declared as top-level tools:

- Invoke any `pnes-tas` tool with `call_mcp_tool`: `ServerName: "pnes_pnes-tas"`,
  `ToolName: "<tool>"`, `Arguments: {...}`.
- Read a tool's schema from `<appDataDir>/mcp/pnes_pnes-tas/<tool>.json` (and the server
  instructions from `<appDataDir>/mcp/pnes_pnes-tas/instructions.md`) before calling it if
  you need its exact arguments.
- Never conclude that `pnes-tas` is unavailable just because its tools do not appear in your
  top-level tool declarations: look under `<mcp_servers>` for `pnes_pnes-tas` and invoke it
  through `call_mcp_tool`.

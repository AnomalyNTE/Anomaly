"""MCP stdio adapter for the host-owned Anomaly tool registry."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import struct
import time
import uuid
from typing import Any

import anyio
from mcp.server.lowlevel.server import Server
from mcp.server.stdio import stdio_server
import mcp_types as types

PREFIX = "Anomaly.Mcp."
MAX_REQUEST = 1024 * 1024
MAX_RESPONSE = 16 * 1024 * 1024


class OVERLAPPED(ctypes.Structure):
    _fields_ = [("Internal", ctypes.c_size_t), ("InternalHigh", ctypes.c_size_t),
                ("Offset", wintypes.DWORD), ("OffsetHigh", wintypes.DWORD),
                ("hEvent", wintypes.HANDLE)]


class PipeClient:
    def __init__(self) -> None:
        if os.name != "nt":
            raise RuntimeError("Anomaly host connections require Windows")
        self.api = ctypes.WinDLL("kernel32", use_last_error=True)
        signatures = {
            "CreateFileW": ([wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE], wintypes.HANDLE),
            "WaitNamedPipeW": ([wintypes.LPCWSTR, wintypes.DWORD], wintypes.BOOL),
            "CreateEventW": ([ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR], wintypes.HANDLE),
            "WaitForSingleObject": ([wintypes.HANDLE, wintypes.DWORD], wintypes.DWORD),
            "GetOverlappedResult": ([wintypes.HANDLE, ctypes.POINTER(OVERLAPPED), ctypes.POINTER(wintypes.DWORD), wintypes.BOOL], wintypes.BOOL),
            "CancelIoEx": ([wintypes.HANDLE, ctypes.POINTER(OVERLAPPED)], wintypes.BOOL),
            "CloseHandle": ([wintypes.HANDLE], wintypes.BOOL),
            "ResetEvent": ([wintypes.HANDLE], wintypes.BOOL),
            "ReadFile": ([wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(OVERLAPPED)], wintypes.BOOL),
            "WriteFile": ([wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(OVERLAPPED)], wintypes.BOOL),
        }
        for name, (arguments, result) in signatures.items():
            function = getattr(self.api, name)
            function.argtypes = arguments
            function.restype = result

    @staticmethod
    def targets() -> list[int]:
        try:
            return sorted({int(name[len(PREFIX):]) for name in os.listdir("\\\\.\\pipe\\")
                           if name.casefold().startswith(PREFIX.casefold()) and name[len(PREFIX):].isdigit()})
        except OSError:
            return []

    def _transfer(self, pipe: int, data: bytes | int, write: bool) -> bytes:
        length = len(data) if write else int(data)
        buffer = ctypes.create_string_buffer(data, length) if write else ctypes.create_string_buffer(length)
        position = 0
        event = self.api.CreateEventW(None, True, False, None)
        if not event:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            while position < length:
                # Each operation gets a fresh event state and retains its OVERLAPPED
                # and backing buffer until completion or confirmed cancellation.
                self.api.ResetEvent(event)
                operation = OVERLAPPED(hEvent=event)
                function = self.api.WriteFile if write else self.api.ReadFile
                started = function(pipe, ctypes.byref(buffer, position), length - position, None, ctypes.byref(operation))
                if not started and ctypes.get_last_error() != 997:
                    raise ctypes.WinError(ctypes.get_last_error())
                if not started and self.api.WaitForSingleObject(event, 20000) != 0:
                    self.api.CancelIoEx(pipe, ctypes.byref(operation))
                    count = wintypes.DWORD()
                    self.api.GetOverlappedResult(pipe, ctypes.byref(operation), ctypes.byref(count), True)
                    raise TimeoutError("The Anomaly host did not respond within 20 seconds")
                count = wintypes.DWORD()
                if not self.api.GetOverlappedResult(pipe, ctypes.byref(operation), ctypes.byref(count), False):
                    raise ctypes.WinError(ctypes.get_last_error())
                if not count.value:
                    raise ConnectionError("The Anomaly host closed the connection")
                position += count.value
            return buffer.raw
        finally:
            if event:
                self.api.CloseHandle(event)

    def call(self, pid: int, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        if pid <= 0:
            raise ValueError("pid must be a positive process ID")
        name = f"\\\\.\\pipe\\{PREFIX}{pid}"
        deadline = time.monotonic() + 3
        while True:
            pipe = self.api.CreateFileW(name, 0xC0000000, 0, None, 3, 0x40000000, None)
            if pipe != ctypes.c_void_p(-1).value:
                break
            error = ctypes.get_last_error()
            if error != 231 or time.monotonic() >= deadline:
                raise ConnectionError(f"Anomaly host {pid} is unavailable (Windows error {error}); start the updated host and enable the plugin")
            self.api.WaitNamedPipeW(name, 250)
        try:
            identifier = uuid.uuid4().hex
            payload = json.dumps({"id": identifier, "method": method, "params": params or {}}, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
            if len(payload) > MAX_REQUEST:
                raise ValueError("MCP request exceeds the 1 MiB limit")
            self._transfer(pipe, struct.pack("<I", len(payload)) + payload, True)
            size, = struct.unpack("<I", self._transfer(pipe, 4, False))
            if not 0 < size <= MAX_RESPONSE:
                raise ValueError("Anomaly returned an invalid response length")
            reply = json.loads(self._transfer(pipe, size, False).decode("utf-8"))
            self._transfer(pipe, b"\x01", True)
            if reply.get("id") != identifier:
                raise ValueError("Anomaly returned a mismatched request ID")
            if "error" in reply:
                raise RuntimeError(f"Anomaly host error: {reply['error'].get('code', 'unknown')}")
            return reply["result"]
        finally:
            self.api.CloseHandle(pipe)


def text_result(value: Any, error: bool = False) -> types.CallToolResult:
    return types.CallToolResult(content=[types.TextContent(text=json.dumps(value, ensure_ascii=False, separators=(",", ":")))],
                                structuredContent=value, isError=error)


class Adapter:
    def __init__(self, pid: int | None = None) -> None:
        self.pid = pid
        self.pipe = PipeClient()

    def target(self, pid: int | None = None) -> int:
        selected = pid or self.pid
        if selected is not None:
            if selected <= 0:
                raise ValueError("pid must be a positive process ID")
            return selected
        available = self.pipe.targets()
        if not available:
            raise ConnectionError("No Anomaly MCP host is running; start the updated host and enable a plugin that registers MCP tools")
        if len(available) != 1:
            raise ValueError(f"Multiple Anomaly hosts are running: {available}; use anomaly.call with pid or launch this server with --pid")
        return available[0]

    async def rpc(self, method: str, params: dict[str, Any] | None = None, pid: int | None = None) -> dict[str, Any]:
        return await anyio.to_thread.run_sync(self.pipe.call, self.target(pid), method, params)

    @staticmethod
    def builtins() -> list[types.Tool]:
        pid = {"type": "integer", "minimum": 1}
        return [
            types.Tool(name="anomaly.targets", title="Anomaly hosts", description="List local Anomaly MCP host process IDs", inputSchema={"type": "object", "properties": {}, "additionalProperties": False}, annotations=types.ToolAnnotations(readOnlyHint=True)),
            types.Tool(name="anomaly.tools", title="Registered plugin tools", description="Read the current host-owned plugin tool registry and input schemas; works after plugins are enabled or reloaded", inputSchema={"type": "object", "properties": {"pid": pid}, "additionalProperties": False}, annotations=types.ToolAnnotations(readOnlyHint=True)),
            types.Tool(name="anomaly.call", title="Call an Anomaly plugin tool", description="Call any registered plugin tool by its full name and arguments, optionally selecting a host PID; returns standard inline MCP text/image content", inputSchema={"type": "object", "properties": {"name": {"type": "string"}, "arguments": {"type": "object"}, "pid": pid}, "required": ["name"], "additionalProperties": False}),
        ]

    async def list_tools(self, _context: Any, _params: Any) -> types.ListToolsResult:
        tools = self.builtins()
        try:
            registered = await self.rpc("tools/list")
            known = {tool.name for tool in tools}
            tools.extend(types.Tool.model_validate(tool) for tool in registered["tools"] if tool["name"] not in known)
        except (OSError, RuntimeError, ValueError):
            # Discovery and the generic caller stay available when the game is
            # closed, or when the client connected before plugins were enabled.
            pass
        return types.ListToolsResult(tools=tools)

    async def call_tool(self, _context: Any, params: types.CallToolRequestParams) -> types.CallToolResult:
        try:
            arguments = params.arguments or {}
            if params.name == "anomaly.targets":
                return text_result({"targets": [{"pid": pid} for pid in self.pipe.targets()], "selected_pid": self.pid})
            if params.name == "anomaly.tools":
                return text_result(await self.rpc("tools/list", pid=arguments.get("pid")))
            if params.name == "anomaly.call":
                result = await self.rpc("tools/call", {"name": arguments["name"], "arguments": arguments.get("arguments", {})}, arguments.get("pid"))
            else:
                result = await self.rpc("tools/call", {"name": params.name, "arguments": arguments})
            # Preserve image/audio/resource content; never replace media by a path.
            return types.CallToolResult.model_validate(result)
        except (OSError, RuntimeError, ValueError, KeyError) as error:
            return text_result({"error": str(error)}, True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, help="Default Anomaly host process ID")
    options = parser.parse_args()
    adapter = Adapter(options.pid)
    server = Server("anomaly", version="1.0.0", title="Anomaly", instructions="Use anomaly.targets to discover local hosts and anomaly.tools to inspect registered schemas. Before editing, read anomaly.creative-mode.guide for the general workflow. Use independent scene.capture images and native collision reports together; deliberate structural intersections can be valid. Scene editing uses stable IDs and world centimeters. Poll asynchronous jobs. No game window automation is used.",
                    on_list_tools=adapter.list_tools, on_call_tool=adapter.call_tool)

    async def run() -> None:
        async with stdio_server() as (read, write):
            await server.run(read, write, server.create_initialization_options())

    anyio.run(run)


if __name__ == "__main__":
    main()

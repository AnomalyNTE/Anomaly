# Anomaly MCP

Anomaly 的 MCP stdio 桥接程序，用来把正在运行的 Anomaly 插件工具暴露给支持 MCP 的 AI 客户端。

它随 `Anomaly-<版本号>-tools.zip` 分发在解压目录的 `anomaly-mcp/` 下。**Runtime 需要另外下载并运行**，本工具包本身不包含 Runtime。

## 环境要求

运行环境需由用户自行准备：

- Windows
- Python 3.11 或更高版本
- `pyproject.toml` 中声明的 Python 依赖（安装时由 `pip` 自动拉取）

Tools 压缩包只包含桥接源码、项目配置和本说明，不内置 Python 解释器或第三方依赖。

## 安装

在 Tools 包解压目录下执行：

```powershell
python -m pip install .\anomaly-mcp
```

## 在 AI 客户端中配置

在支持 stdio MCP 的客户端配置文件中添加 `anomaly` 服务：

```json
{
  "mcpServers": {
    "anomaly": {
      "command": "anomaly-mcp",
      "args": []
    }
  }
}
```

如果客户端提示找不到 `anomaly-mcp`，把 `command` 改成对应 Python 环境中 `anomaly-mcp.exe` 的绝对路径。

## 使用

1. 启动游戏，并通过 Anomaly Launcher 附加 Runtime。
2. 在游戏内启用提供 MCP 工具的插件。
3. 在 AI 客户端中调用以下内置工具确认连接：
   - `anomaly.targets`：查看本机已连接的宿主目标。
   - `anomaly.tools`：查看当前已注册的插件工具列表。

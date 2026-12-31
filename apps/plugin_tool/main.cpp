#include <abc/cli/plugin_cli.hpp>

int wmain(int argc, wchar_t** argv) {
    abc::cli::PluginCliSpec spec;
    spec.tool_name = "anomaly-plugin";
    spec.bundle_extension = ".anomaly-package";
    spec.replace_existing_output = true;
    return abc::cli::RunPluginCli(argc, argv, spec);
}

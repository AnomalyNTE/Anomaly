#include <abc/cli/inspect_cli.hpp>

int wmain(int argc, wchar_t** argv) {
    abc::cli::InspectCliSpec spec;
    spec.tool_name = "anomaly-inspect";
    return abc::cli::RunInspectCli(argc, argv, spec);
}

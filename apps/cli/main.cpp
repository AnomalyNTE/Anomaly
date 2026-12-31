#include <abc/cli/diagnostic_cli.hpp>

int wmain(int argc, wchar_t** argv) {
    abc::cli::DiagnosticCliSpec spec;
    spec.tool_name = "anomaly-cli";
    spec.brand_name = "Anomaly";
    spec.pipe_prefix = L"Anomaly";
    spec.game_executable = "HT-Win64-Shipping.exe";
    spec.include_ue_commands = true;
    spec.include_pak_commands = true;
    return abc::cli::RunDiagnosticCli(argc, argv, spec);
}

#include <abc/cli/injector_cli.hpp>

int wmain(int argc, wchar_t** argv) {
    abc::cli::InjectorCliSpec spec;
    spec.tool_name = "anomaly-inject";
    spec.target_executable = L"HT-Win64-Shipping.exe";
    spec.runtime_directory_name = L"Anomaly";
    spec.core_dll_name = L"Anomaly.Core.dll";
    spec.default_delivery = abc::launcher::ManualMapDelivery::Automatic;
    return abc::cli::RunInjectorCli(argc, argv, spec);
}

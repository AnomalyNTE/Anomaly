#include <abc/ue5/profile_cli.hpp>

int wmain(int argc, wchar_t** argv) {
    abc::ue5::UeProfileCliSpec spec;
    spec.tool_name = "anomaly-profile";
    spec.default_game = "nte";
    return abc::ue5::RunUeProfileCli(argc, argv, spec);
}

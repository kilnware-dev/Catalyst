#include "driver/command_line.hpp"


int main(int argc, char* argv[]) {
    if (argc == 1) {
        char debug_input[] = R"(C:\Users\lefloysi\Documents\Projects\Catalyst\tests\compiler\parse_stress\main.cb)";
        char* debug_arguments[] = {argv[0], debug_input};
        return run_command_line(2, debug_arguments);
    }

    return run_command_line(argc, argv);
}

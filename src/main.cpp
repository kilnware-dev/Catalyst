#include "driver/command_line.hpp"

int main(int argc, char* argv[]) {
#if defined(_DEBUG)
    if (argc == 1) {
        char debug_input[] = R"(C:\Users\lefloysi\Documents\Projects\Catalyst\tests\bootstrap\string\main.cb)";
        char* debug_arguments[] = {argv[0], debug_input};
        return run_command_line(2, debug_arguments);
    }
#endif

    return run_command_line(argc, argv);
}

#include <iostream>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/personality.h>
#include <unistd.h>
#include <vector>
#include <string>
#include "debugger.hpp"

void execute_debugee (const std::string& prog_name) {
    personality(ADDR_NO_RANDOMIZE);
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    execl(prog_name.c_str(), prog_name.c_str(), nullptr);
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: minidbg <program_path> or minidbg -p <pid>\n";
        return -1;
    }

    std::string prog_name;
    pid_t pid = 0;

    std::string arg1 = argv[1];
    if (arg1 == "-p" || arg1 == "--pid") {
        if (argc < 3) {
            std::cerr << "PID not specified.\n";
            return -1;
        }
        pid = std::stoi(argv[2]);
        char path_buffer[1024];
        ssize_t len = readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), path_buffer, sizeof(path_buffer) - 1);
        if (len != -1) {
            path_buffer[len] = '\0';
            prog_name = path_buffer;
        } else {
            std::cerr << "Could not determine program path for PID " << pid << std::endl;
            return -1;
        }

        if (ptrace(PTRACE_ATTACH, pid, nullptr, nullptr) < 0) {
            perror("ptrace attach");
            return -1;
        }

    } else {
        prog_name = argv[1];
        pid = fork();

        if (pid == 0) {
            execute_debugee(prog_name);
        } else if (pid < 0) {
            std::cerr << "Fork failed.\n";
            return -1;
        }
    }

    std::cout << "Started debugging process " << pid << " (" << prog_name << ")\n";
    minidbg::debugger dbg{prog_name, pid};
    dbg.run();

    return 0;
}
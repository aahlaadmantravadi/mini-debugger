#ifndef MINIDBG_DEBUGGER_HPP
#define MINIDBG_DEBUGGER_HPP

#include <string>
#include <unordered_map>
#include <utility>
#include "breakpoint.hpp"

#include <elf/elf++.hh>
#include <dwarf/dwarf++.hh>

namespace minidbg {
    class debugger {
    public:
        debugger(std::string prog_name, pid_t pid);
        void run();

    private:
        void handle_command(const std::string& line);
        void continue_execution();
        void set_breakpoint_at_address(std::intptr_t addr);
        void set_breakpoint_at_function(const std::string& name);
        void set_breakpoint_at_source_line(const std::string& file, unsigned line);
        void remove_breakpoint(std::intptr_t addr);

        void stepi();
        void step_in();
        void step_over();
        void step_out();

        void dump_registers();
        uint64_t read_memory(uint64_t address);
        void write_memory(uint64_t address, uint64_t value);

        uint64_t get_pc();
        void set_pc(uint64_t pc);

        void wait_for_signal();
        void initialise_load_address();
        uint64_t offset_load_address(uint64_t addr);
        dwarf::die get_function_from_pc(uint64_t pc);
        dwarf::line_table::iterator get_line_entry_from_pc(uint64_t pc);
        void print_source(const std::string& file_name, unsigned line, unsigned n_lines_context = 2);

        void handle_sigtrap(siginfo_t info);
        void step_over_breakpoint();

        void print_backtrace();
        void read_variables();

    private:
        std::string m_prog_name;
        pid_t m_pid;
        uint64_t m_load_address = 0;
        std::unordered_map<std::intptr_t, breakpoint> m_breakpoints;

        dwarf::dwarf m_dwarf;
        elf::elf m_elf;
    };
}
#endif
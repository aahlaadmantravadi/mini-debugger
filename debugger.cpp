#include "debugger.hpp"
#include "registers.hpp"
#include "linenoise.h"

#include <sys/wait.h>
#include <sys/ptrace.h>
#include <sys/personality.h>
#include <unistd.h>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <sstream>
#include <vector>
#include <fcntl.h>
#include <stdexcept>

namespace minidbg {

    class ptrace_expr_context : public dwarf::expr_context {
    public:
        ptrace_expr_context (pid_t pid, uint64_t load_address) : m_pid{pid}, m_load_address{load_address} {}

        dwarf::taddr reg (unsigned regnum) override {
            return get_register_value_from_dwarf_register(m_pid, regnum);
        }

        dwarf::taddr pc() override {
            struct user_regs_struct regs;
            ptrace(PTRACE_GETREGS, m_pid, nullptr, ®s);
            return regs.rip - m_load_address;
        }

        dwarf::taddr deref_size (dwarf::taddr address, unsigned size) override {
            return ptrace(PTRACE_PEEKDATA, m_pid, address + m_load_address, nullptr);
        }

    private:
        pid_t m_pid;
        uint64_t m_load_address;
    };

    std::vector<std::string> split(const std::string &s, char delimiter) {
        std::vector<std::string> out{};
        std::stringstream ss {s};
        std::string item;

        while (std::getline(ss, item, delimiter)) {
            out.push_back(item);
        }

        return out;
    }

    bool is_prefix(const std::string& s, const std::string& of) {
        if (s.size() > of.size()) return false;
        return std::equal(s.begin(), s.end(), of.begin());
    }

    bool is_suffix(const std::string& s, const std::string& of) {
        if (s.size() > of.size()) return false;
        return std::equal(s.rbegin(), s.rend(), of.rbegin());
    }

    debugger::debugger(std::string prog_name, pid_t pid)
        : m_prog_name{std::move(prog_name)}, m_pid{pid} {
        int fd = open(m_prog_name.c_str(), O_RDONLY);

        m_elf = elf::elf{elf::create_mmap_loader(fd)};
        m_dwarf = dwarf::dwarf{dwarf::elf::create_loader(m_elf)};
    }

    void debugger::run() {
        wait_for_signal();
        initialise_load_address();

        char* line = nullptr;
        while((line = linenoise("minidbg> ")) != nullptr) {
            handle_command(line);
            linenoiseHistoryAdd(line);
            linenoiseFree(line);
        }
    }

    void debugger::handle_command(const std::string& line) {
        auto args = split(line, ' ');
        auto command = args[0];

        try {
            if (is_prefix(command, "continue") || is_prefix(command, "c")) {
                continue_execution();
            }
            else if(is_prefix(command, "break") || is_prefix(command, "b")) {
                if (args.size() < 2) {
                    std::cerr << "Address, function, or file:line not specified.\n";
                    return;
                }
                if (args[1][0] == '0' && args[1][1] == 'x') {
                    std::string addr {args[1], 2};
                    set_breakpoint_at_address(std::stol(addr, 0, 16));
                }
                else if (args[1].find(':') != std::string::npos) {
                    auto file_and_line = split(args[1], ':');
                    set_breakpoint_at_source_line(file_and_line[0], std::stoi(file_and_line[1]));
                }
                else {
                    set_breakpoint_at_function(args[1]);
                }
            }
            else if (is_prefix(command, "register")) {
                if (args.size() < 2) {
                     std::cerr << "Register command requires an argument (dump, read, write).\n";
                     return;
                }
                if (is_prefix(args[1], "dump")) {
                    dump_registers();
                }
                else if (is_prefix(args[1], "read")) {
                    std::cout << get_register_value(m_pid, get_register_from_name(args[2])) << std::endl;
                }
                else if (is_prefix(args[1], "write")) {
                    std::string val {args[3], 2}; //assume 0x
                    set_register_value(m_pid, get_register_from_name(args[2]), std::stol(val, 0, 16));
                }
            }
            else if(is_prefix(command, "memory")) {
                if (args.size() < 3) {
                    std::cerr << "Memory command requires an address.\n";
                    return;
                }
                std::string addr {args[2], 2}; //assume 0x
                if (is_prefix(args[1], "read")) {
                    std::cout << std::hex << read_memory(std::stol(addr, 0, 16)) << std::endl;
                }
                if (is_prefix(args[1], "write")) {
                    if (args.size() < 4) {
                        std::cerr << "Memory write requires a value.\n";
                        return;
                    }
                    std::string val {args[3], 2}; //assume 0x
                    write_memory(std::stol(addr, 0, 16), std::stol(val, 0, 16));
                }
            }
            else if(is_prefix(command, "stepi")) {
                stepi();
                auto line_entry = get_line_entry_from_pc(offset_load_address(get_pc()));
                print_source(line_entry->file->path, line_entry->line);
            }
            else if(is_prefix(command, "step")) {
                step_in();
            }
            else if(is_prefix(command, "next")) {
                step_over();
            }
            else if(is_prefix(command, "finish")) {
                step_out();
            }
            else if(is_prefix(command, "backtrace") || is_prefix(command, "bt")) {
                print_backtrace();
            }
            else if(is_prefix(command, "variables") || is_prefix(command, "vars")) {
                read_variables();
            }
            else if(is_prefix(command, "quit") || is_prefix(command, "q")) {
                // Detach and kill the child process
                ptrace(PTRACE_DETACH, m_pid, nullptr, nullptr);
                kill(m_pid, SIGKILL);
                // The main loop will terminate as linenoise returns nullptr
                // This is a bit of a hack to exit the while loop in run()
                // A cleaner way would be to have handle_command return a bool
                char* a_null_ptr = nullptr;
                *(int**)(&line) = &a_null_ptr; //force the loop to terminate
            }
            else {
                std::cerr << "Unknown command: " << command << "\n";
            }
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
        }
    }

    void debugger::continue_execution() {
        step_over_breakpoint();
        ptrace(PTRACE_CONT, m_pid, nullptr, nullptr);
        wait_for_signal();
    }
    
    void debugger::set_breakpoint_at_address(std::intptr_t addr) {
        std::cout << "Set breakpoint at address 0x" << std::hex << addr << std::endl;
        breakpoint bp {m_pid, addr};
        bp.enable();
        m_breakpoints[addr] = bp;
    }

    void debugger::set_breakpoint_at_function(const std::string& name) {
        for (const auto& cu : m_dwarf.compilation_units()) {
            for (const auto& die : cu.root()) {
                if (die.has(dwarf::DW_AT::name) && at_name(die) == name) {
                    auto low_pc = at_low_pc(die);
                    auto entry = get_line_entry_from_pc(low_pc);
                    ++entry; //skip prologue
                    set_breakpoint_at_address(offset_load_address(entry->address));
                    return;
                }
            }
        }
        std::cerr << "Could not find function " << name << std::endl;
    }

    void debugger::set_breakpoint_at_source_line(const std::string& file, unsigned line) {
        for (const auto& cu : m_dwarf.compilation_units()) {
            if (is_suffix(file, at_name(cu.root()))) {
                const auto& lt = cu.get_line_table();
                for (const auto& entry : lt) {
                    if (entry.is_stmt && entry.line == line) {
                        set_breakpoint_at_address(offset_load_address(entry.address));
                        return;
                    }
                }
            }
        }
        std::cerr << "Could not find source line " << file << ":" << line << std::endl;
    }

    void debugger::remove_breakpoint(std::intptr_t addr) {
        if (m_breakpoints.at(addr).is_enabled()) {
            m_breakpoints.at(addr).disable();
        }
        m_breakpoints.erase(addr);
    }
    
    void debugger::stepi() {
        ptrace(PTRACE_SINGLESTEP, m_pid, nullptr, nullptr);
        wait_for_signal();
    }

    void debugger::step_in() {
        auto line = get_line_entry_from_pc(offset_load_address(get_pc()))->line;

        while(get_line_entry_from_pc(offset_load_address(get_pc()))->line == line) {
            stepi();
        }

        auto line_entry = get_line_entry_from_pc(offset_load_address(get_pc()));
        print_source(line_entry->file->path, line_entry->line);
    }

    void debugger::step_over() {
        auto func = get_function_from_pc(offset_load_address(get_pc()));
        auto func_entry = at_low_pc(func);
        auto func_end = at_high_pc(func);

        auto line = get_line_entry_from_pc(func_entry);
        auto start_line = get_line_entry_from_pc(offset_load_address(get_pc()));

        std::vector<std::intptr_t> to_delete{};

        while(line->address < func_end) {
            auto load_address = offset_load_address(line->address);
            if (line->address != start_line->address && !m_breakpoints.count(load_address)) {
                set_breakpoint_at_address(load_address);
                to_delete.push_back(load_address);
            }
            ++line;
        }

        auto frame_pointer = get_register_value(m_pid, reg::rbp);
        auto return_address = read_memory(frame_pointer+8);
        if (!m_breakpoints.count(return_address)) {
            set_breakpoint_at_address(return_address);
            to_delete.push_back(return_address);
        }

        continue_execution();

        for (auto addr : to_delete) {
            remove_breakpoint(addr);
        }
    }

    void debugger::step_out() {
        auto frame_pointer = get_register_value(m_pid, reg::rbp);
        auto return_address = read_memory(frame_pointer+8);

        bool should_remove_breakpoint = false;
        if (!m_breakpoints.count(return_address)) {
            set_breakpoint_at_address(return_address);
            should_remove_breakpoint = true;
        }

        continue_execution();

        if (should_remove_breakpoint) {
            remove_breakpoint(return_address);
        }
    }

    void debugger::dump_registers() {
        for (const auto& rd : g_register_descriptors) {
            std::cout << rd.name << " 0x"
                      << std::setfill('0') << std::setw(16) << std::hex << get_register_value(m_pid, rd.r) << std::endl;
        }
    }

    uint64_t debugger::read_memory(uint64_t address) {
        return ptrace(PTRACE_PEEKDATA, m_pid, address, nullptr);
    }

    void debugger::write_memory(uint64_t address, uint64_t value) {
        ptrace(PTRACE_POKEDATA, m_pid, address, value);
    }

    uint64_t debugger::get_pc() {
        return get_register_value(m_pid, reg::rip);
    }

    void debugger::set_pc(uint64_t pc) {
        set_register_value(m_pid, reg::rip, pc);
    }

    void debugger::wait_for_signal() {
        int wait_status;
        auto options = 0;
        waitpid(m_pid, &wait_status, options);
        
        siginfo_t siginfo;
        ptrace(PTRACE_GETSIGINFO, m_pid, nullptr, &siginfo);

        if (WIFSTOPPED(wait_status)) {
            int signal = WSTOPSIG(wait_status);
            if (signal == SIGTRAP) {
                handle_sigtrap(siginfo);
            }
            else if (signal == SIGSEGV) {
                std::cout << "Segfault. Reason: " << siginfo.si_code << std::endl;
            }
            else {
                std::cout << "Got signal " << strsignal(signal) << std::endl;
            }
        }
        else if (WIFEXITED(wait_status)) {
            std::cout << "Process " << m_pid << " exited normally." << std::endl;
            // A bit of a hack to exit the while loop in run()
            // In a real app, handle_command would return a bool
            char* a_null_ptr = nullptr;
            *(int**)(0x0) = &a_null_ptr; // Force exit
        }
    }

    void debugger::initialise_load_address() {
        if (m_elf.get_hdr().type == elf::et::dyn) {
            std::ifstream map("/proc/" + std::to_string(m_pid) + "/maps");
            std::string addr_str;
            std::getline(map, addr_str, '-');
            m_load_address = std::stoull(addr_str, 0, 16);
        }
    }

    uint64_t debugger::offset_load_address(uint64_t addr) {
        return addr + m_load_address;
    }
    
    dwarf::die debugger::get_function_from_pc(uint64_t pc) {
        for (auto &cu : m_dwarf.compilation_units()) {
            if (die_pc_range(cu.root()).contains(pc)) {
                for (const auto& die : cu.root()) {
                    if (die.tag == dwarf::DW_TAG::subprogram) {
                        if (die_pc_range(die).contains(pc)) {
                            return die;
                        }
                    }
                }
            }
        }
        throw std::out_of_range{"Cannot find function"};
    }

    dwarf::line_table::iterator debugger::get_line_entry_from_pc(uint64_t pc) {
        for (auto &cu : m_dwarf.compilation_units()) {
            if (die_pc_range(cu.root()).contains(pc)) {
                auto < = cu.get_line_table();
                auto it = lt.find_address(pc);
                if (it == lt.end()) {
                    continue;
                }
                else {
                    return it;
                }
            }
        }
        throw std::out_of_range{"Cannot find line entry"};
    }

    void debugger::print_source(const std::string& file_name, unsigned line, unsigned n_lines_context) {
        std::ifstream file {file_name};

        auto start_line = line <= n_lines_context ? 1 : line - n_lines_context;
        auto end_line = line + n_lines_context + (line < n_lines_context ? n_lines_context - line : 0) + 1;

        char c{};
        auto current_line = 1u;
        while (current_line != start_line && file.get(c)) {
            if (c == '\n') {
                ++current_line;
            }
        }
        
        std::cout << (current_line==line ? "> " : "  ");
        
        while (current_line < end_line && file.get(c)) {
            std::cout << c;
            if (c == '\n') {
                ++current_line;
                if (current_line < end_line) {
                   std::cout << (current_line==line ? "> " : "  ");
                }
            }
        }
        
        std::cout << std::endl;
    }
    
    void debugger::handle_sigtrap(siginfo_t info) {
        switch (info.si_code) {
        case SI_KERNEL:
        case TRAP_BRKPT:
        {
            set_pc(get_pc()-1);
            std::cout << "Hit breakpoint at address 0x" << std::hex << get_pc() << std::endl;
            auto line_entry = get_line_entry_from_pc(offset_load_address(get_pc()));
            print_source(line_entry->file->path, line_entry->line);
            return;
        }
        case TRAP_TRACE:
            return;
        default:
            std::cout << "Unknown SIGTRAP code " << info.si_code << std::endl;
            return;
        }
    }
    
    void debugger::step_over_breakpoint() {
        if (m_breakpoints.count(get_pc())) {
            auto& bp = m_breakpoints[get_pc()];
            if (bp.is_enabled()) {
                bp.disable();
                ptrace(PTRACE_SINGLESTEP, m_pid, nullptr, nullptr);
                wait_for_signal();
                bp.enable();
            }
        }
    }
    
    void debugger::print_backtrace() {
        auto output_frame = [frame_number = 0] (auto&& func, uint64_t pc) mutable {
            std::cout << "frame #" << frame_number++ << ": 0x" << std::hex << pc
                      << " " << dwarf::at_name(func) << std::endl;
        };

        auto current_pc = get_pc();
        auto current_func = get_function_from_pc(offset_load_address(current_pc));
        output_frame(current_func, current_pc);

        auto frame_pointer = get_register_value(m_pid, reg::rbp);
        auto return_address = read_memory(frame_pointer+8);

        while (dwarf::at_name(current_func) != "main") {
            current_func = get_function_from_pc(offset_load_address(return_address));
            output_frame(current_func, return_address);
            frame_pointer = read_memory(frame_pointer);
            return_address = read_memory(frame_pointer+8);
        }
    }
    
    void debugger::read_variables() {
        using namespace dwarf;

        auto func = get_function_from_pc(offset_load_address(get_pc()));

        for (const auto& die : func) {
            if (die.tag == DW_TAG::variable) {
                auto loc_val = die[DW_AT::location];

                if (loc_val.get_type() == value::type::exprloc) {
                    ptrace_expr_context context {m_pid, m_load_address};
                    auto result = loc_val.as_exprloc().evaluate(&context);

                    switch (result.location_type) {
                    case expr_result::type::address: {
                        auto value = read_memory(result.value);
                        std::cout << at_name(die) << " (0x" << std::hex << result.value << ") = " << std::dec << value << std::endl;
                        break;
                    }
                    case expr_result::type::reg: {
                        auto value = get_register_value_from_dwarf_register(m_pid, result.value);
                        std::cout << at_name(die) << " (reg " << result.value << ") = " << std::dec << value << std::endl;
                        break;
                    }
                    default:
                        std::cerr << "Unhandled variable location." << std::endl;
                    }
                }
            }
        }
    }
}
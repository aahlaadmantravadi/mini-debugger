#include <iostream>

void a_function_to_call(int a) {
    long long_val = a * 100;
    std::cout << "Inside a_function_to_call with value: " << long_val << std::endl;
}

int main(int argc, char* argv[]) {
    int a = 42;
    int b = 24;
    std::cout << "Starting test debugee program" << std::endl;

    if (argc > 1) {
        std::cout << "Received " << argc << " arguments." << std::endl;
    }
    
    int c = a + b;
    a_function_to_call(c);

    std::cout << "Program finished successfully" << std::endl;
    return 0;
}
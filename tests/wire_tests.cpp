#include "selftest.h"

#include <iostream>

int main() {
    const int failures = kobuz::run_selftest();
    if (failures == 0) {
        std::cout << "Testy wire-formatow: OK\n";
        return 0;
    }
    std::cerr << "Testy wire-formatow: " << failures << " niepowodzen\n";
    return 1;
}

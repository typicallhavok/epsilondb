#include <cstddef>
#include <iostream>

#include "bepsilon.hpp"

int main() {
    BEpsilon tree;

    // 20 puts, keys 1..20 in a mixed order (7 and 20 share no factor, so each key appears once)
    for (int i = 0; i < 20; i++) {
        const int n = (i * 7) % 20 + 1;
        tree.put({std::byte(n)}, {std::byte(n)});
    }

    // read every key back
    int found = 0;
    for (int n = 1; n <= 20; n++) {
        const auto value = tree.get({std::byte(n)});
        if (value && *value == Bytes{std::byte(n)}) found++;
        else std::cout << "MISSING " << n << "\n";
    }
    std::cout << "found " << found << " of 20\n";

    return found == 20 ? 0 : 1;
}

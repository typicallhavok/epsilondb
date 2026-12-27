#include <cstddef>
#include <iostream>

#include "bepsilon.hpp"

int main() {
    const std::filesystem::path path = "/mnt/d/projs/epsilondb/testdata/tree.edb";
    std::filesystem::create_directories(path.parent_path());
    std::filesystem::remove(path); // every run starts from a new database
    BEpsilon tree(path);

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

    // delete the even keys, so some deletes are still waiting in buffers
    for (int n = 2; n <= 20; n += 2) {
        tree.del({std::byte(n)});
    }

    // even keys must be gone, odd keys must be untouched
    int correct = 0;
    for (int n = 1; n <= 20; n++) {
        const auto value = tree.get({std::byte(n)});
        if (n % 2 == 0) {
            if (!value) correct++;
            else std::cout << "STILL THERE " << n << "\n";
        } else {
            if (value && *value == Bytes{std::byte(n)}) correct++;
            else std::cout << "MISSING " << n << "\n";
        }
    }
    std::cout << "after delete: " << correct << " of 20 correct\n";

    return found == 20 && correct == 20 ? 0 : 1;
}

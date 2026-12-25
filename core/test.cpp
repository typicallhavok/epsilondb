#include "message.hpp"
#include "store.hpp"
#include <cstddef>
#include <iostream>
#include <vector>
#include "bepsilon.hpp"

int main() {
    BEpsilon tree = BEpsilon();
    tree.put({std::byte{0x01}}, {std::byte{0x01}});

    tree.put({std::byte{0x02}}, {std::byte{0x02}});

    tree.put({std::byte{0x03}}, {std::byte{0x03}});

    tree.put({std::byte{0x04}}, {std::byte{0x04}});

    tree.put({std::byte{0x05}}, {std::byte{0x05}});
    tree.put({std::byte{0x06}}, {std::byte{0x06}});
    tree.put({std::byte{0x07}}, {std::byte{0x07}});
    tree.put({std::byte{0x08}}, {std::byte{0x08}});
    std::vector<std::byte> key {std::byte{0x08}};
    auto value = *tree.get(key);
    for (std::byte byte: value) {
        std::cout<<std::to_integer<int>(byte);
    }


    return 0;
}

#include "db.hpp"
#include <iostream>
#include <optional>

int main() {
    DB db = DB("/mnt/d/projs/epsilondb/testdata/db");
    db.put("hi","value");
    // db.del("hi");
    std::optional<Bytes> bytes = db.get("hi");
    if (bytes!=std::nullopt) std::cout<<std::string(reinterpret_cast<const char*>(bytes->data()),bytes->size())<<"\n";
    else std::cout<<"doesnt exist\n";
}

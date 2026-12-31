#include "pocketscene/contracts/surface_anchor.hpp"

#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>

int main(int argc, char **argv) {
    if (argc != 2) {
        return 1;
    }
    std::ifstream input{argv[1]};
    std::string line;
    std::getline(input, line);
    int rows = 0;
    while (std::getline(input, line)) {
        pocketscene::contracts::SurfaceAnchor anchor{};
        std::istringstream row{line};
        bool valid{};
        auto &[a, b, c] = anchor.barycentric;
        if (!(row >> anchor.nodeIndex >> anchor.primitiveIndex >> anchor.triangleIndex >> a >> b >>
              c >> valid) ||
            anchor.IsValid() != valid) {
            std::cerr << "Unexpected anchor result for " << line << '\n';
            return 1;
        }
        ++rows;
    }
    const pocketscene::contracts::SurfaceAnchor invalid{
        0, 0, 0, {0, 1, std::numeric_limits<double>::quiet_NaN()}};
    return rows && input.eof() && !invalid.IsValid() ? 0 : 1;
}

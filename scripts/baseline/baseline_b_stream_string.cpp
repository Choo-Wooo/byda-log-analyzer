// 대조군 B — 64 KB 스트리밍 + 라인별 std::string
// 스트리밍은 하되 라인마다 std::string 을 생성한다. 대조군 C 와의 차이가 곧
// "라인별 힙 할당"의 순수 비용이다 (Doc/memory_and_corruption_strategy.md §0.4).
//
//   g++ -O2 -std=c++17 baseline_b_stream_string.cpp -o baseline_b
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr std::size_t CHUNK_SIZE = 64u * 1024u;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: " << argv[0] << " <logfile>\n"; return 2; }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::cerr << "cannot open " << argv[1] << "\n"; return 1; }

    std::vector<char> buf(CHUNK_SIZE);
    std::string carry;
    std::size_t lines = 0, sink = 0;

    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;

        std::size_t start = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (buf[i] != '\n') continue;
            const std::string line = carry + std::string(buf.data() + start, i - start);  // 할당
            carry.clear();
            start = i + 1;
            ++lines;
            sink += line.size();                 // 최적화로 제거되지 않도록 소비
        }
        carry.append(buf.data() + start, n - start);
    }
    std::cout << "lines=" << lines << " bytes=" << sink << "\n";
    return 0;
}

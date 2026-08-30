// 대조군 A — 전체 버퍼링 방식
// 파일 전체를 메모리에 올린 뒤 라인으로 분할한다. 스트리밍 설계의 효과를 재기 위한
// 비교 기준이며, 파싱/통계는 수행하지 않는다 (Doc/memory_and_corruption_strategy.md §0.4).
//
//   g++ -O2 -std=c++17 baseline_a_full_buffer.cpp -o baseline_a
//   /usr/bin/time -f "time=%e s peakRSS=%M kB" ./baseline_a <logfile>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: " << argv[0] << " <logfile>\n"; return 2; }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::cerr << "cannot open " << argv[1] << "\n"; return 1; }

    std::stringstream ss;
    ss << in.rdbuf();
    const std::string all = ss.str();          // 파일 전체 1회 복사

    std::vector<std::string> lines;            // 라인마다 std::string 할당
    std::size_t start = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i] == '\n') {
            lines.emplace_back(all, start, i - start);
            start = i + 1;
        }
    }
    std::cout << "lines=" << lines.size() << "\n";
    return 0;
}

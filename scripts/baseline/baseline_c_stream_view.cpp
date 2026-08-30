// 대조군 C — 64 KB 스트리밍 + string_view (무할당)
// 대조군 B 와 동일한 작업을 하되 라인을 std::string_view 로만 전달한다.
// 본 구현(LineSplitter)이 채택한 방식과 같은 원리다.
//
//   g++ -O2 -std=c++17 baseline_c_stream_view.cpp -o baseline_c
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr std::size_t CHUNK_SIZE = 64u * 1024u;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: " << argv[0] << " <logfile>\n"; return 2; }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::cerr << "cannot open " << argv[1] << "\n"; return 1; }

    std::vector<char> buf(CHUNK_SIZE);
    std::string carry;                           // 청크 경계에 걸린 라인만 임시 보관
    std::size_t lines = 0, sink = 0;

    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;

        std::size_t start = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (buf[i] != '\n') continue;
            std::string_view line;
            if (carry.empty()) {
                line = std::string_view(buf.data() + start, i - start);   // 수신 버퍼를 직접 가리킴
            } else {
                carry.append(buf.data() + start, i - start);
                line = carry;
            }
            ++lines;
            sink += line.size();
            carry.clear();
            start = i + 1;
        }
        carry.append(buf.data() + start, n - start);
    }
    std::cout << "lines=" << lines << " bytes=" << sink << "\n";
    return 0;
}

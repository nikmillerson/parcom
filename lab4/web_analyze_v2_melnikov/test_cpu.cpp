#include "detector.h"
#include <stdexcept>
#include <iostream>
#include <random>
#include <string>
int reference(const std::string& s) {
    int r=0;
    if (s.find("../") != std::string::npos) r=1;
    if (s.find("<script>") != std::string::npos) r=2;
    if (s.find("' OR '1'='1") != std::string::npos) r=3;
    return r;
}
static void check(const std::string& text) {
    if (classify(text.data(), text.size()) != reference(text))
        throw std::runtime_error("Classifier differs from std::string::find");
}
int main() {
    const std::string cases[]={"", "normal input", "../../etc/passwd", "<script>x</script>",
        "' OR '1'='1", std::string("ok\0<script>",11), std::string("<scr\0ipt>",9),
        std::string(4096,'a')+"../", "../<script>' OR '1'='1", "<script", "/etc/passwd", "' OR '1'='", "' OR '1'='2"};
    for (const auto& s: cases) check(s);
    std::mt19937 rng(42);
    const std::string patterns[]={"../","<script>","' OR '1'='1"};
    for (int i=0;i<10000;++i) {
        std::string s(rng()%1024,' ');
        for (char& c:s) c=static_cast<char>(rng()%128);
        if (i%2) s.insert(rng()%(s.size()+1),patterns[i%3]);
        check(s);
    }
    std::cout << "CPU: edge cases and 10000 randomized comparisons PASS\n";
}

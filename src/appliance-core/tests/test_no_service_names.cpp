// Build check (greybeard-ale #18, section 4, "Services, not worlds"): the
// core's code names no service. A service's name and rules live in its table
// (docs/api.md, "Services"); valid means "has a table".
//
// What is scanned: every .cpp and .h under src/, with comments taken out. What
// it looks for is a service's name in the form a table writes it, lower case
// ("mars", "amateur", "shares", "cfars"), in code or in a string. Three names
// stay: `mars_import` (the call that reads the MARS member files, its API name),
// `marsio` (that reader's namespace) and `mars_fl3` (the FL3 line of the MARS
// edition of ACP 127, a format's field). The upper-case text of the ACP 127
// and ACP 126 procedures (MARS STATION, ARMY MARS) is format content, not a
// service name, and is not looked for.
#include "check.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

#ifndef PNA_SOURCE_DIR
#error "PNA_SOURCE_DIR is set by CMakeLists.txt for every test"
#endif

namespace fs = std::filesystem;

namespace {

// The text with // and /* */ comments taken out; strings and characters kept.
std::string code_only(const std::string& t) {
    std::string out;
    size_t i = 0;
    while (i < t.size()) {
        if (t.compare(i, 2, "//") == 0) {
            while (i < t.size() && t[i] != '\n') ++i;
        } else if (t.compare(i, 2, "/*") == 0) {
            size_t e = t.find("*/", i + 2);
            size_t stop = e == std::string::npos ? t.size() : e + 2;
            out.append(static_cast<size_t>(std::count(t.begin() + i, t.begin() + stop, '\n')), '\n');  // lines kept
            i = stop;
        } else if (t.compare(i, 2, "R\"") == 0 && (i == 0 || !std::isalnum(static_cast<unsigned char>(t[i - 1])))) {
            // A raw string: R"delim( ... )delim"
            size_t open = t.find('(', i + 2);
            if (open == std::string::npos) break;
            const std::string end = ")" + t.substr(i + 2, open - i - 2) + "\"";
            size_t e = t.find(end, open + 1);
            size_t stop = e == std::string::npos ? t.size() : e + end.size();
            out += t.substr(i, stop - i);
            i = stop;
        } else if (t[i] == '"' || t[i] == '\'') {
            const char q = t[i];
            out += t[i++];
            while (i < t.size() && t[i] != q) {
                if (t[i] == '\\' && i + 1 < t.size()) out += t[i++];
                out += t[i++];
            }
            if (i < t.size()) out += t[i++];
        } else {
            out += t[i++];
        }
    }
    return out;
}

}  // namespace

int main() {
    static const std::regex name("(^|[^A-Za-z_])(mars|amateur|shares|cfars)(?![A-Za-z])");
    static const std::regex allowed("mars_import|marsio|mars_fl3");
    int files = 0;
    for (auto& e : fs::recursive_directory_iterator(std::string(PNA_SOURCE_DIR) + "/src")) {
        const auto ext = e.path().extension();
        if (ext != ".cpp" && ext != ".h") continue;
        ++files;
        std::ifstream f(e.path());
        std::stringstream ss;
        ss << f.rdbuf();
        std::istringstream code(code_only(ss.str()));
        std::string line;
        int n = 0;
        while (std::getline(code, line)) {
            ++n;
            const std::string rest = std::regex_replace(line, allowed, "");
            if (std::regex_search(rest, name)) {
                std::printf("%s:%d names a service: put the rule in the table (docs/api.md, Services)\n",
                            e.path().filename().c_str(), n);
                CHECK(false);
            }
        }
    }
    CHECK(files > 50);
    // The check itself finds a name, and passes over a comment.
    CHECK(std::regex_search(std::regex_replace(code_only("x = \"mars\"; // amateur\n"), allowed, ""), name));
    CHECK(!std::regex_search(std::regex_replace(code_only("// mars\n/* amateur */ mars_import(x);\n"), allowed, ""), name));
    return check::report("test_no_service_names");
}

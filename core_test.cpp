// Evaluates one sheet, comparing every answer, and edits another, checking that
// references follow their lines. Run with `make check`.
#include "core.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <numeric>
#include <thread>
#include <unistd.h>

// Applies one edit the way the apps do and returns the sheet afterwards.
static std::string edit(std::string text, size_t start, size_t end, const std::string &inserted) {
	engine_evaluate(text);
	auto newlines = [](const std::string &s) { return (size_t)std::count(s.begin(), s.end(), '\n'); };
	std::vector<int> origins(newlines(text) + 1);
	std::iota(origins.begin(), origins.end(), 0);
	track_edit(origins, newlines(text.substr(0, start)), newlines(text.substr(0, end)), start == 0 || text[start - 1] == '\n', end == text.size() || text[end] == '\n', newlines(inserted));
	text.replace(start, end - start, inserted);
	auto moved = moved_references(text, origins);
	for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
		size_t at = 0;
		for (size_t line = 0; line < it->first.line; line++) at = text.find('\n', at) + 1;
		text.replace(at + it->first.start, it->first.length, it->second);
	}
	return text;
}

static int check_references() {
	const std::string sheet = "5\n5\nline1 + line2 * 2";
	const std::pair<std::string, std::string> cases[] = {
	    {edit(sheet, 0, 0, "\n"), "\n5\n5\nline2 + line3 * 2"},       // Enter before line 1
	    {edit(sheet, 1, 1, "\n"), "5\n\n5\nline1 + line3 * 2"},       // Enter after line 1
	    {edit(sheet, 4, 4, "\n"), "5\n5\n\nline1 + line2 * 2"},       // Enter above the references
	    {edit(sheet, 0, 2, ""), "5\n5 + line1 * 2"},                 // delete line 1, not its twin
	    {edit(sheet, 2, 4, ""), "5\nline1 + 5 * 2"},                 // delete line 2
	    {edit(sheet, 1, 2, ""), "55\nline1 + 5 * 2"},                // join lines 1 and 2
	    {edit(sheet, 2, 3, "80"), "5\n80\nline1 + line2 * 2"},       // retype line 2
	    {edit(sheet, 0, sheet.size(), "1\n2\nline2"), "1\n2\nline2"}, // paste over everything
	    {edit("-7\nline1^2", 0, 3, ""), "(-7)^2"},
	    {edit("42 km\n100 / line1 + line1^2", 0, 6, ""), "100 / (42 km) + (42 km)^2"},
	    {edit("255 to hex\nline1 + 1", 0, 11, ""), "255 + 1"},
	    {edit("2\nline1 // line1\nsee line1\n# line1\n\"line1\"", 0, 0, "\n"), "\n2\nline2 // line1\nsee line1\n# line1\n\"line1\""},
	    {edit("2\ncost = sqrt(line1)\nline1 + cost", 0, 0, "\n"), "\n2\ncost = sqrt(line2)\nline2 + cost"},
	    {edit("1\n2\nline9 + aline1 + line1x", 0, 0, "\n"), "\n1\n2\nline9 + aline1 + line1x"},
	};
	int failures = 0;
	for (auto &test : cases)
		if (test.first != test.second) failures++, printf("references:\n%s\n  expected\n%s\n", test.first.c_str(), test.second.c_str());
	return failures;
}

int main(int, char **argv) {
	const std::pair<const char *, const char *> lines[] = {
	    {"1/3", "0.333333333"},
	    {"ans * 3", "1"}, // from the exact answer, not the rounded one
	    {"0 - 5", "-5"},
	    {"ans^2", "25"},
	    {"Have fun", ""}, // libqalculate would answer in J·kg
	    {"Rent for 2 people", ""},
	    {"line4 + 1  // comment", "26"},
	    {"line99 + 1", ""},
	    {"$1,250 * 3", "$3,750.00"},
	    {"max(100,200)", "200"},
	    {"rent = $1,000.50", "$1,000.50"},
	    {"rent * 10%", "$100.05"},
	    {"rent + 1", "$1,001.50"},
	    {"5 - $2", "$3.00"},
	    {"($10 + 5) * 2 - 1", "$29.00"},
	    {"10% of 250", "25"},
	    {"72 F to C", "22.222222222 °C"},
	    {"2 miles in km", "3.218688 km"},
	    {"5 in to cm", "12.7 cm"},
	    {"12 kWh * $0.15/kWh", "$1.80"},
	    {"c = 3", "3"}, // hides the speed of light
	    {"c * 2", "6"},
	    {"255 to hex", "FF"},
	    {"255 to HEX", "FF"},
	    {"72 F to K", "295.372222222 K"},
	    {"sqrt(1,000)", "31.622776602"},
	    {"2(1,000 + 5)", "2,010"},
	    {"max(2(1,000 + 5), 3)", "2,010"},
	    {"[100,200]", "[100  200]"},
	    {"100 / $5", "20.00 $^-1"},
	    {"_foo = 5", "5"},
	    {"_foo + 1", "6"},
	    {"5 cm", "5 cm"},
	    {"cm = 5", "5"}, // hides centimeters
	    {"cm + 1", "6"},
	    {"kWh = 7", "7"},
	    {"kWh + 1", "8"},
	};
	if (!setlocale(LC_ALL, "en_US.UTF-8")) return puts("skipped: no en_US.UTF-8 locale"), 0;
	std::string sheet;
	for (auto &line : lines) sheet += std::string(line.first) + "\n";
	engine_start(argv, [] {});
	engine_evaluate(sheet);
	for (int i = 0; i < 1000 && engine_results()[std::size(lines) - 1].empty(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));

	int failures = 0;
	auto results = engine_results();
	for (size_t i = 0; i < std::size(lines); i++)
		if (results[i] != lines[i].second) failures++, printf("%s\n  expected %s\n  got      %s\n", lines[i].first, lines[i].second, results[i].c_str());
	for (auto &test : {std::array<std::string, 2>{"2 + r", "ent"}, {"ren", "t"}, {"rent", ""}, {"2 + x", ""}, {"R", ""}, {"5 // r", ""}, {"rent r", "ent"}})
		if (std::string got = suggest_variable(sheet, std::size(lines), test[0]); got != test[1]) failures++, printf("suggesting after \"%s\"\n  expected %s\n  got      %s\n", test[0].c_str(), test[1].c_str(), got.c_str());
	if (!suggest_variable(sheet, 5, "r").empty()) failures++, puts("suggested a name from a line below");
	failures += check_references();
	if (sheet_clean_name(std::string(199, 'a') + "é") != std::string(199, 'a')) failures++, puts("split a UTF-8 sheet name");
	printf("%zu lines, %d wrong\n", std::size(lines), failures);
	fflush(stdout);
	_exit(failures != 0);
}

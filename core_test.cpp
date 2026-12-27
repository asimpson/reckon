// Evaluates one sheet and compares every answer. Run with `make check`.
#include "core.h"

#include <chrono>
#include <clocale>
#include <cstdio>
#include <thread>
#include <unistd.h>

int main() {
	const std::pair<const char *, const char *> lines[] = {
	    {"1/3", "0.333333333"},
	    {"ans * 3", "1"}, // from the exact answer, not the rounded one
	    {"0 - 5", "-5"},
	    {"ans^2", "25"},
	    {"Have fun", ""}, // libqalculate would answer in J·kg
	    {"Rent for 2 people", ""},
	    {"ans4 + 1  // comment", "26"},
	    {"ans99 + 1", ""},
	    {"$1,250 * 3", "$3,750.00"},
	    {"max(100,200)", "200"},
	    {"rent = $1,000.50", "$1,000.50"},
	    {"rent * 10%", "$100.05"},
	    {"10% of 250", "25"},
	    {"72 F to C", "22.222222222 °C"},
	    {"2 miles in km", "3.218688 km"},
	    {"5 in to cm", "12.7 cm"},
	    {"12 kWh * $0.15/kWh", "$1.80"},
	    {"c = 3", "3"}, // hides the speed of light
	    {"c * 2", "6"},
	    {"255 to hex", "FF"},
	};
	if (!setlocale(LC_ALL, "en_US.UTF-8")) return puts("skipped: no en_US.UTF-8 locale"), 0;
	std::string sheet;
	for (auto &line : lines) sheet += std::string(line.first) + "\n";
	engine_start([] {});
	engine_evaluate(sheet);
	for (int i = 0; i < 1000 && engine_results()[std::size(lines) - 1].empty(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));

	int failures = 0;
	auto results = engine_results();
	for (size_t i = 0; i < std::size(lines); i++)
		if (results[i] != lines[i].second) failures++, printf("%s\n  expected %s\n  got      %s\n", lines[i].first, lines[i].second, results[i].c_str());
	printf("%zu lines, %d wrong\n", std::size(lines), failures);
	fflush(stdout);
	_exit(failures != 0);
}

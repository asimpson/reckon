// Everything that is not UI: evaluating a sheet and storing sheets on disk.
// linux.cpp and macos.mm call this directly.
#pragma once
#include <functional>
#include <string>
#include <vector>

// Starts the calculator on its own thread, so the window never waits for it.
// `changed` runs on that thread whenever engine_results() has something new.
void engine_start(std::function<void()> changed);
void engine_evaluate(std::string text);
// One entry per line of the sheet; empty when the line is not math.
std::vector<std::string> engine_results();
// Functions, variables and units starting with `prefix`, best matches first.
std::vector<std::string> engine_completions(const std::string &prefix);

extern const char *const example_sheet;

// A sheet is a plain text file, <data dir>/<name>.txt.
void sheets_init(const std::string &dir);
std::vector<std::string> sheet_list(); // most recently edited first
std::string sheet_load(const std::string &name);
bool sheet_save(const std::string &name, const std::string &text);
bool sheet_rename(const std::string &from, const std::string &to);
std::string sheet_path(const std::string &name);
std::string sheet_unique_name(const std::string &base);
std::string sheet_new_name(); // today's date
std::string sheet_clean_name(std::string name);

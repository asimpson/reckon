// Everything that is not UI: evaluating a sheet and storing sheets on disk.
// linux.cpp and macos.mm call this directly.
#pragma once
#include <functional>
#include <string>
#include <vector>

// Starts the calculator on its own thread, so the window never waits for it.
// `changed` runs on that thread whenever engine_results() has something new.
// `argv` is the program's own: the engine runs it again to download exchange
// rates, and in that process engine_start() does so and exits.
void engine_start(char **argv, std::function<void()> changed);
void engine_evaluate(std::string text);
// One entry per line of the sheet; empty when the line is not math.
std::vector<std::string> engine_results();
// Functions, variables and units starting with `prefix`, best matches first.
std::vector<std::string> engine_completions(const std::string &prefix);

// "line3" in a sheet is the answer on line 3, for any line below it. The apps
// draw it as a token showing that answer, and renumber it as lines come and go.
struct Reference {
	size_t line, start, length; // where it is written, in bytes within its line
	size_t target;              // the line it refers to, counting from 0
};
std::vector<Reference> find_references(const std::string &text);
// What to write on line `from` for the answer on `target`: its name, or "line3".
std::string reference_to(const std::string &text, size_t target, size_t from);
// What a line becomes when `typed` starts it with an operator, which continues
// from the answer above, or "" to type as usual.
std::string continue_answer(const std::string &line_text, size_t line, const std::string &typed);
// The rest of the name being typed at the end of `before`, the text in front of
// the cursor on `line`, when a line above assigns one that starts that way.
std::string suggest_variable(const std::string &text, size_t line, const std::string &before);

// Following lines through edits: start with origins {0, 1, 2, ...}, call
// track_edit() for each replacement of text from line `first` to line `last`,
// then apply moved_references() to the edited text from last to first, before
// calling engine_evaluate() so deleted lines still have their old values.
void track_edit(std::vector<int> &origins, size_t first, size_t last, bool from_line_start, bool to_line_end, size_t newlines);
std::vector<std::pair<Reference, std::string>> moved_references(const std::string &text, const std::vector<int> &origins);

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

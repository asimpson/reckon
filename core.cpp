#include "core.h"

#include <libqalculate/qalculate.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using std::string;
using std::vector;
namespace fs = std::filesystem;

const char *const example_sheet =
    "2 + 2  // comment\n"
    "line1 * 3  // click an answer to use it\n"
    "line1 + line2\n"
    "sqrt(16) + 3^2\n"
    "\n"
    "Dinner\n"
    "bill = $86.40\n"
    "tip = 20%\n"
    "(bill + bill * tip) / 3\n"
    "\n"
    "Units\n"
    "26.2 miles in km\n"
    "72 F to C\n"
    "$50 to EUR\n"
    "today + 90 days\n"
    "255 to hex\n"
    "solve(2x + 4 = 10)\n";

// ---- Evaluating ----

static std::mutex mutex; // guards everything down to `sheet_names`
static std::condition_variable wake, answered;
static string pending_text;
static bool has_pending = false, rates_fetched = false;
static vector<string> results; // as shown
static vector<string> values;  // completed lines, as written into a sheet: 255 rather than FF
static std::set<string> math_words, unit_prefixes; // for spotting prose without calling Calculator on the UI thread
static vector<string> names;      // of functions, variables and units, for completion
static vector<string> sheet_names; // assigned in the sheet itself

static string decimal_point, group_separator; // from the locale, set before the engine thread starts

static bool is_letter(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }

static void replace_all(string &s, const string &from, const string &to) {
	for (size_t i = 0; (i = s.find(from, i)) != string::npos; i += to.size()) s.replace(i, from.size(), to);
}

static string without_comment(const string &s) { return s.substr(0, std::min(s.find("//"), s.find('#'))); }

static string lowercase(string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return tolower(c); });
	return s;
}

static bool takes_several(const string &s, size_t end) {
	while (end && isspace((unsigned char)s[end - 1])) end--;
	size_t start = end;
	while (start && (is_letter(s[start - 1]) || isdigit((unsigned char)s[start - 1]))) start--;
	while (start < end && isdigit((unsigned char)s[start])) start++; // 2max(
	if (start == end) return false;
	MathFunction *function = CALCULATOR->getActiveFunction(s.substr(start, end - start));
	if (!function) return false;
	if (function->maxargs() != 1) return true;
	Argument *argument = function->getArgumentDefinition(1); // max(1,2) takes one vector
	return argument && (argument->type() == ARGUMENT_TYPE_VECTOR || argument->type() == ARGUMENT_TYPE_MATRIX);
}

// "1,250.50" -> "1250.50" (or "1.250,50" -> "1250,50"), but leaves commas that
// separate items alone, as in max(100,200) and [100,200].
static string strip_thousands(const string &s) {
	string out;
	vector<bool> in_list;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] == '(' || s[i] == '[') in_list.push_back(group_separator == "," && (s[i] == '[' || takes_several(s, i)));
		if ((s[i] == ')' || s[i] == ']') && !in_list.empty()) in_list.pop_back();
		auto digit = [&](size_t j) { return j < s.size() && isdigit((unsigned char)s[j]); };
		bool grouped = s.compare(i, group_separator.size(), group_separator) == 0 && i > 0 && digit(i - 1) && digit(i + 1) && digit(i + 2) && digit(i + 3) && !digit(i + 4);
		if (grouped && (in_list.empty() || !in_list.back())) continue;
		out += s[i];
	}
	return out;
}

// Rewrites what people type into what libqalculate reads.
static string normalize(string s) {
	s = without_comment(s);
	if (group_separator.size() == 1 && s.find(group_separator) != string::npos) s = strip_thousands(s);
	replace_all(s, "$", " USD ");
	replace_all(s, "€", " EUR ");
	replace_all(s, "£", " GBP ");
	replace_all(s, "¥", " JPY ");
	static const std::regex of(R"(%\s*of\b)");
	s = std::regex_replace(s, of, "% *");
	// "in" is a conversion before a word ("miles in km") and inches elsewhere ("5 in to cm").
	static const std::regex in(R"(\s+in\s+(?!(?:to|in)\b)(?=[A-Za-z]))");
	s = std::regex_replace(s, in, " to ");
	// Bare F and C are farads and coulombs unless one converts to another temperature.
	static const std::regex degrees(R"(([\d.])\s*(?:°\s*)?([FCK])\s+to\s+(?:°\s*)?([FCK])\s*$)");
	if (std::smatch match; std::regex_search(s, match, degrees)) {
		auto unit = [&](int i) { return match[i] == "K" ? "K" : "o" + match.str(i); };
		s = match.prefix().str() + match.str(1) + " " + unit(2) + " to " + unit(3);
	}
	size_t start = s.find_first_not_of(" \t\r"), end = s.find_last_not_of(" \t\r");
	return start == string::npos ? "" : s.substr(start, end - start + 1);
}

static bool is_known(const string &word, size_t) {
	if (CALCULATOR->getActiveExpressionItem(word)) return true;
	for (Prefix *prefix : CALCULATOR->prefixes)
		for (size_t i = 1; i <= prefix->countNames(); i++) {
			const string &name = prefix->getName(i).name;
			if (word.size() > name.size() && word.compare(0, name.size(), name) == 0 && CALCULATOR->getActiveUnit(word.substr(name.size()))) return true;
		}
	return false;
}

// libqalculate reads any text as a product of one-letter units, so "Have fun"
// has an answer. A line counts as math only when every word in it means something.
static bool is_math(const string &s, const auto &known) {
	static const std::set<string> extra = {"to", "and", "or", "xor", "not", "mod", "rem", "per", "plus", "minus", "times",
	                                       "Wh", "kWh", "MWh", "GWh"};
	for (size_t i = 0; i < s.size();) {
		if (s[i] == '"' && s.find('"', i + 1) != string::npos) {
			i = s.find('"', i + 1) + 1;
		} else if (s[i] == '0' && i + 1 < s.size() && strchr("xXbBoO", s[i + 1])) {
			for (i += 2; i < s.size() && isalnum((unsigned char)s[i]);) i++;
		} else if (isdigit((unsigned char)s[i])) {
			while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '.')) i++;
			size_t e = i + 1;
			if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
				if (e < s.size() && (s[e] == '+' || s[e] == '-')) e++;
				if (e < s.size() && isdigit((unsigned char)s[e]))
					for (i = e; i < s.size() && isdigit((unsigned char)s[i]);) i++;
			}
		} else if (isalpha((unsigned char)s[i]) || s[i] == '_') {
			size_t start = i;
			while (i < s.size() && (is_letter(s[i]) || isdigit((unsigned char)s[i]))) i++;
			string word = s.substr(start, i - start);
			if (extra.count(word) || known(word, start)) continue;
			if (!isdigit((unsigned char)word.back())) return false;
			while (isdigit((unsigned char)word.back())) word.pop_back(); // m2
			if (word == "line" || word == "ans" || !known(word, start)) return false;
		} else {
			i++;
		}
	}
	return !s.empty();
}

static bool has_currency(const MathStructure &m) {
	if (m.isUnit() && m.unit()->isCurrency()) return true;
	for (size_t i = 0; i < m.size(); i++)
		if (has_currency(m[i])) return true;
	return false;
}

// "$925 + 1" is $926: a plain number added to money is money too.
static void add_to_money(MathStructure &sum, const EvaluationOptions &eo) {
	if (!sum.isAddition() || sum.size() != 2) return;
	for (size_t i = 0; i < 2; i++) {
		const MathStructure &money = sum[i];
		MathStructure unit = money.isMultiplication() && money.size() == 2 && money[0].isNumber() ? money[1] : money;
		if (!sum[1 - i].isNumber() || !unit.isUnit() || !unit.unit()->isCurrency()) continue;
		sum[1 - i].multiply(unit);
		sum.eval(eo);
		return;
	}
}

static bool failed() {
	bool error = false;
	for (; CALCULATOR->message(); CALCULATOR->nextMessage()) error |= CALCULATOR->message()->type() == MESSAGE_ERROR;
	return error;
}

static void define(std::map<string, KnownVariable *> &defined, const string &name, const MathStructure &value) {
	if (defined.count(name)) return defined[name]->set(value);
	CALCULATOR->addVariable(defined[name] = new KnownVariable("Temporary", name, value));
	CALCULATOR->clearMessages();
}

static const std::regex format(R"(\s*(hex\w*|bin\w*|oct\w*|dec\w*|duo\w*|roman|sexa\w*|time|unicode|utc|gmt|cet|fp\d+|fraction|factors|base\s.*|sci\w*)\s*)", std::regex::icase);

// Strip display instructions without changing the offsets of references.
static string without_format(string s) {
	for (const char *separator : {" to ", " in "}) {
		size_t at = s.rfind(separator);
		if (at != string::npos && std::regex_match(s.substr(at + 4), format)) s.resize(at);
	}
	return s;
}

// Returns the text to show for one line. `answer` receives the exact value, so
// later lines do not work from a rounded one, and `written` the text that means
// the same in a sheet.
static string evaluate_line(const string &expression, const EvaluationOptions &eo, MathStructure &answer, string &written) {
	string target, value = expression;
	size_t to = expression.rfind(" to ");
	if (to != string::npos) {
		value = expression.substr(0, to);
		target = expression.substr(to + 4);
	}
	if (!is_math(value, is_known)) return "";

	CALCULATOR->startControl(1000);
	answer = CALCULATOR->calculate(CALCULATOR->unlocalizeExpression(value, eo.parse_options), eo);
	add_to_money(answer, eo);
	bool timed_out = CALCULATOR->aborted();
	CALCULATOR->stopControl();
	if (failed() || timed_out || answer.isAborted()) return "";

	// Targets such as "hex" change how a number is written, not its value.
	static const std::regex kept(R"((?:^|[^A-Za-z_])(cm|kWh)\b)");
	bool is_format = std::regex_match(target, format);
	if (!target.empty() && !is_format) {
		if (!is_math(target, is_known)) return "";
		EvaluationOptions single = eo; // 11.02 lb, not 11 lb + 0.37 oz
		single.mixed_units_conversion = MIXED_UNITS_CONVERSION_NONE;
		answer = CALCULATOR->convert(answer, target, single);
		if (failed()) return "";
	} else if (std::smatch unit; !has_currency(answer) && value.find('/') == string::npos && std::regex_search(value, unit, kept) && !CALCULATOR->getActiveVariable(unit[1])) {
		// libqalculate would show 5 cm as 50 mm and 12 kWh as 43.2 MJ.
		answer = CALCULATOR->convert(answer, unit[1], eo);
		CALCULATOR->clearMessages();
	}

	PrintOptions po;
	po.number_fraction_format = FRACTION_DECIMAL;
	po.max_decimals = 9;
	po.use_max_decimals = true;
	if (has_currency(answer)) {
		po.max_decimals = po.min_decimals = 2;
		po.use_min_decimals = true;
	}
	po.use_unicode_signs = true;
	po.division_sign = DIVISION_SIGN_SLASH;
	po.use_unit_prefixes = target.empty();
	po.digit_grouping = DIGIT_GROUPING_LOCALE;
	po.exp_display = EXP_POWER_OF_10;
	po.decimalpoint_sign = decimal_point;

	MathStructure shown(answer);
	shown.format(po);
	shown.removeDefaultAngleUnit(eo);
	auto plain = [&](string s) { // copied results should paste as plain text anywhere
		replace_all(s, "−", "-");
		replace_all(s, "\u00a0", " ");
		if (!po.use_min_decimals || s.find('^') == string::npos) return s;
		static const std::regex exponent(R"((\^-?\d+)[.,]00\b)"); // the cents of $^-1.00
		return std::regex_replace(s, exponent, "$1");
	};
	written = plain(shown.print(po));
	string text = written;
	if (is_format) {
		std::map<string, KnownVariable *> scratch;
		define(scratch, "reckon_value", answer);
		text = plain(CALCULATOR->calculateAndPrint("reckon_value to " + lowercase(target), 1000, eo, po));
		scratch["reckon_value"]->destroy();
	}
	if (failed()) return "";
	if (text.size() > 1 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2); // dates
	return text;
}

static void load_names() {
	vector<string> found;
	std::set<string> words, prefixes;
	auto add = [&](ExpressionItem *item) {
		if (!item->isActive()) return;
		if (!item->isHidden()) found.push_back(item->referenceName());
		for (size_t i = 1; i <= item->countNames(); i++) {
			const auto &name = item->getName(i);
			words.insert(name.case_sensitive ? name.name : lowercase(name.name));
		}
	};
	for (auto *f : CALCULATOR->functions) add(f);
	for (auto *v : CALCULATOR->variables) add(v);
	for (auto *u : CALCULATOR->units) add(u);
	for (auto *prefix : CALCULATOR->prefixes)
		for (size_t i = 1; i <= prefix->countNames(); i++) prefixes.insert(prefix->getName(i).name);
	std::sort(found.begin(), found.end(), [](const string &a, const string &b) {
		return a.size() != b.size() ? a.size() < b.size() : a < b;
	});
	found.erase(std::unique(found.begin(), found.end()), found.end());
	std::lock_guard lock(mutex);
	names = std::move(found);
	math_words = std::move(words);
	unit_prefixes = std::move(prefixes);
}

static const std::regex assignment(R"(\s*([A-Za-z_]\w*)\s*:?=(?!=)\s*(\S.*))");

extern char **environ;
static char fetch_rates[] = "--fetch-exchange-rates";

// Read the name without normalizing the expression on each keystroke.
static string assigned_name(const string &line) {
	if (line.find('=') == string::npos) return "";
	string expression = without_comment(line);
	std::smatch match;
	return std::regex_match(expression, match, assignment) ? match.str(1) : "";
}

static void run(std::function<void()> changed, string program, string grouping) {
	CALCULATOR->local_digit_group_separator = group_separator; // it reads these too late on macOS
	CALCULATOR->local_digit_group_format = grouping;
	CALCULATOR->loadExchangeRates();
	CALCULATOR->loadGlobalDefinitions();
	CALCULATOR->useIntervalArithmetic(false);
	CALCULATOR->setPrecision(12);
	if (decimal_point == ".") CALCULATOR->useDecimalPoint();
	else CALCULATOR->useDecimalComma();
	CALCULATOR->clearMessages();
	load_names();

	EvaluationOptions eo;
	eo.parse_options.unknowns_enabled = false;
	eo.allow_complex = false;
	eo.structuring = STRUCTURING_SIMPLIFY;
	eo.keep_zero_units = false;
	eo.local_currency_conversion = false; // $5 stays in dollars, whatever the locale

	std::map<string, KnownVariable *> defined;
	string text;
	bool checked_rates = false;
	for (;;) {
		{
			std::unique_lock lock(mutex);
			wake.wait(lock, [] { return has_pending || rates_fetched; });
			if (has_pending) text = pending_text;
			if (rates_fetched) CALCULATOR->loadExchangeRates();
			has_pending = rates_fetched = false;
		}
		// Destroying them brings back any built-in they replaced, so start clean each time.
		for (auto &item : defined) item.second->destroy();
		defined.clear();

		std::istringstream lines(text);
		string line;
		for (size_t i = 0; std::getline(lines, line); i++) {
			string expression = normalize(line), name, shown, written;
			std::smatch match;
			if (std::regex_match(expression, match, assignment) && CALCULATOR->variableNameIsValid(match.str(1))) {
				name = match[1];
				expression = match.str(2);
			}
			MathStructure answer;
			if (!expression.empty()) shown = evaluate_line(expression, eo, answer, written);
			if (!shown.empty()) {
				define(defined, "line" + std::to_string(i + 1), answer);
				define(defined, "ans", answer); // the answer above, as in nascTUI
				if (!name.empty()) define(defined, name, answer);
			}
			bool notify;
			{
				std::lock_guard lock(mutex);
				if (has_pending) break; // never publish a line from the previous sheet
				notify = results[i] != shown;
				results[i] = shown;
				if (i == values.size()) values.emplace_back();
				values[i] = shown.empty() ? "" : written;
				answered.notify_one();
			}
			if (notify) changed();
		}

		{
			std::lock_guard lock(mutex);
			sheet_names.clear();
			for (auto &item : defined) sheet_names.push_back(item.first);
		}
		if (!checked_rates && CALCULATOR->exchangeRatesUsed()) {
			checked_rates = true;
			if (!CALCULATOR->checkExchangeRatesDate(1, true, false, CALCULATOR->exchangeRatesUsed()))
				std::thread([program]() mutable {
					// In its own process, because a Calculator cannot fetch and calculate at once.
					char *argv[] = {program.data(), fetch_rates, nullptr};
					pid_t child;
					int status;
					if (posix_spawnp(&child, argv[0], nullptr, nullptr, argv, environ) != 0) return;
					while (waitpid(child, &status, 0) < 0)
						if (errno != EINTR) return;
					if (status != 0) return;
					std::lock_guard lock(mutex);
					rates_fetched = true;
					wake.notify_one();
				}).detach();
			CALCULATOR->clearMessages();
		}
	}
}

void engine_start(char **argv, std::function<void()> changed) {
	lconv *locale = localeconv();
	decimal_point = locale->decimal_point;
	group_separator = locale->thousands_sep;
	string grouping = locale->grouping;
	new Calculator(); // resets LC_NUMERIC, so do this before the UI and engine run concurrently
	if (argv[1] && !strcmp(argv[1], fetch_rates)) _exit(!CALCULATOR->fetchExchangeRates(15));
	std::thread(run, changed, string(argv[0]), grouping).detach();
}

void engine_evaluate(string text) {
	std::lock_guard lock(mutex);
	text += '\n';
	// Earlier answers are still safe to insert if their entire input is unchanged.
	auto same = std::mismatch(text.begin(), text.end(), pending_text.begin(), pending_text.end()).first;
	values.resize(std::min(values.size(), (size_t)std::count(text.begin(), same, '\n')));
	results.resize(std::count(text.begin(), text.end(), '\n'));
	pending_text = std::move(text);
	has_pending = true;
	wake.notify_one();
}

vector<string> engine_results() {
	std::lock_guard lock(mutex);
	return results;
}

vector<string> engine_completions(const string &prefix) {
	std::lock_guard lock(mutex);
	vector<string> found;
	if (prefix.empty()) return found;
	for (auto *list : {&sheet_names, &names})
		for (const string &name : *list)
			if (name.size() > prefix.size() && strncasecmp(name.c_str(), prefix.c_str(), prefix.size()) == 0) found.push_back(name);
	return found;
}

// ---- References ----

static vector<string> split_lines(const string &text) {
	vector<string> lines;
	size_t start = 0, end;
	while ((end = text.find('\n', start)) != string::npos) {
		lines.push_back(text.substr(start, end - start));
		start = end + 1;
	}
	lines.push_back(text.substr(start));
	return lines;
}

vector<Reference> find_references(const string &text) {
	vector<Reference> found;
	if (text.find("line") == string::npos) return found;
	vector<string> lines = split_lines(text);
	std::set<string> assigned;
	for (size_t line = 0; line < lines.size(); line++) {
		if (string name = assigned_name(lines[line]); !name.empty()) assigned.insert(name);
		if (lines[line].find("line") == string::npos) continue;
		const string s = without_format(without_comment(lines[line]));
		size_t before = found.size();
		auto known = [&](const string &word, size_t at) {
			if (word.starts_with("line") && word.size() > 4 && word.size() <= 10 && word[4] != '0' && word.find_first_not_of("0123456789", 4) == string::npos) {
				if (!at || !isdigit((unsigned char)s[at - 1])) found.push_back({line, at, word.size(), std::stoul(word.substr(4)) - 1});
				return true;
			}
			if (assigned.count(word) || word == "ans" || word == "in" || word == "of") return true;
			std::lock_guard lock(mutex);
			if (math_words.count(word) || math_words.count(lowercase(word))) return true;
			for (const string &prefix : unit_prefixes)
				if (word.starts_with(prefix) && math_words.count(word.substr(prefix.size()))) return true;
			return false;
		};
		if (!is_math(s, known)) found.resize(before); // leave mentions in prose alone
	}
	return found;
}

string reference_to(const string &text, size_t target, size_t from) {
	vector<string> lines = split_lines(text);
	string name;
	for (size_t line = target; line < from && line < lines.size(); line++) {
		string assigned = assigned_name(lines[line]);
		if (line == target) name = assigned;
		else if (assigned == name) name.clear(); // it means something else by now
	}
	return name.empty() ? "line" + std::to_string(target + 1) : name;
}

string suggest_variable(const string &text, size_t line, const string &before) {
	static const std::regex typing(R"((?:.*[^\w])?([A-Za-z_]\w*))");
	std::smatch match;
	if (before.find("//") != string::npos || before.find('#') != string::npos || !std::regex_match(before, match, typing)) return "";
	string prefix = match[1];
	vector<string> lines = split_lines(text), answers = engine_results();
	for (size_t i = std::min({line, lines.size(), answers.size()}); i-- > 0;) { // the nearest one first
		if (answers[i].empty()) continue;
		string name = assigned_name(lines[i]);
		if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0) return name.substr(prefix.size());
	}
	return "";
}

string continue_answer(const string &line_text, size_t line, const string &typed) {
	static const std::set<string> operators = {"+", "-", "*", "/", "^", "×", "÷", "−"};
	string above = "line" + std::to_string(line);
	if (typed == "/" && line_text == above + " /") return "//"; // a comment after all
	std::lock_guard lock(mutex);
	bool answered = line > 0 && line <= results.size() && !results[line - 1].empty();
	return answered && line_text.empty() && operators.count(typed) ? above + " " + typed : "";
}

void track_edit(vector<int> &origins, size_t first, size_t last, bool from_line_start, bool to_line_end, size_t newlines) {
	vector<int> lines(newlines + 1, -1);
	if (first == last) lines[from_line_start && !to_line_end ? newlines : 0] = origins[first];
	else if (!from_line_start) lines.front() = origins[first];
	else if (!to_line_end) lines.back() = origins[last];
	origins.erase(origins.begin() + first, origins.begin() + last + 1);
	origins.insert(origins.begin() + first, lines.begin(), lines.end());
}

vector<std::pair<Reference, string>> moved_references(const string &text, const vector<int> &origins) {
	vector<std::pair<Reference, string>> moved;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
	vector<string> previous;
	for (const Reference &reference : find_references(text)) {
		int target = reference.target, line = reference.line < origins.size() ? origins[reference.line] : -1;
		if (target >= line) continue; // the line is new, or this never referred to anything
		auto now = std::find(origins.begin(), origins.end(), target);
		string replacement;
		if (now != origins.end()) {
			replacement = "line" + std::to_string(now - origins.begin() + 1);
		} else {
			std::unique_lock lock(mutex);
			if (answered.wait_until(lock, deadline, [&] { return reference.target < values.size(); })) {
				replacement = values[target];
			} else {
				// Don't stall editing on a slow calculation. Keep the input rather than
				// an old answer, or a reference to whoever now has that line number.
				if (previous.empty()) previous = split_lines(pending_text);
				if (reference.target >= previous.size()) continue;
				lock.unlock();
				replacement = without_format(without_comment(previous[target]));
				if (std::smatch match; std::regex_match(replacement, match, assignment)) replacement = match.str(2);
				replacement.erase(0, replacement.find_first_not_of(" \t\r"));
				replacement.resize(replacement.find_last_not_of(" \t\r") + 1);
			}
			if (replacement.empty()) replacement = "undefined";
			if (replacement.find_first_not_of("0123456789.") != string::npos) replacement = "(" + replacement + ")";
		}
		if (now == origins.end() || now - origins.begin() != target) moved.emplace_back(reference, replacement);
	}
	return moved;
}

// ---- Sheets ----

static string sheets_dir;

void sheets_init(const string &dir) {
	sheets_dir = dir;
	std::error_code error;
	fs::create_directories(dir, error);
}

string sheet_path(const string &name) { return sheets_dir + "/" + name + ".txt"; }

vector<string> sheet_list() {
	vector<std::pair<fs::file_time_type, string>> found;
	std::error_code error;
	for (const auto &entry : fs::directory_iterator(sheets_dir, error))
		if (entry.path().extension() == ".txt") found.emplace_back(entry.last_write_time(error), entry.path().stem().string());
	std::sort(found.rbegin(), found.rend());
	vector<string> sheets;
	for (auto &item : found) sheets.push_back(item.second);
	return sheets;
}

string sheet_load(const string &name) {
	std::ifstream file(sheet_path(name), std::ios::binary);
	string text(std::istreambuf_iterator<char>(file), {});
	static const std::regex nasc(R"(\bans(\d+)\b)"); // from sheets written in nascTUI
	return std::regex_replace(text, nasc, "line$1");
}

bool sheet_save(const string &name, const string &text) {
	std::error_code error;
	// A sheet nobody typed into leaves no file behind.
	if (text.find_first_not_of(" \t\n") == string::npos && !fs::exists(sheet_path(name), error)) return true;
	string temporary = sheets_dir + "/." + name + ".tmp";
	std::ofstream file(temporary, std::ios::binary);
	file << text;
	file.close();
	if (!file) return false;
	fs::rename(temporary, sheet_path(name), error); // atomic, so a crash cannot truncate a sheet
	return !error;
}

bool sheet_rename(const string &from, const string &to) {
	std::error_code error;
	if (to.empty()) return false;
	// On a Mac "Budget" exists when "budget" does, but only as the same file.
	if (fs::exists(sheet_path(to), error) && !fs::equivalent(sheet_path(from), sheet_path(to), error)) return false;
	if (!fs::exists(sheet_path(from), error)) return true; // not saved yet
	fs::rename(sheet_path(from), sheet_path(to), error);
	return !error;
}

string sheet_unique_name(const string &base) {
	string start = sheet_clean_name(base), name = start; // " copy" may have made it too long
	std::error_code error;
	for (int i = 2; fs::exists(sheet_path(name), error); i++) name = start + " " + std::to_string(i);
	return name;
}

string sheet_new_name() {
	char date[16];
	time_t now = time(nullptr);
	strftime(date, sizeof date, "%Y-%m-%d", localtime(&now));
	return sheet_unique_name(date);
}

string sheet_clean_name(string name) {
	name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char c) { return c < ' ' || c == '/' || c == ':'; }), name.end());
	name.erase(0, name.find_first_not_of(" ."));
	if (name.size() > 200) {
		size_t end = 200;
		while ((name[end] & 0xC0) == 0x80) end--; // not in the middle of a character
		name.resize(end);
	}
	name.resize(name.find_last_not_of(' ') + 1);
	return name;
}

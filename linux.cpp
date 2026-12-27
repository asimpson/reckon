#include "core.h"

#include <gtk/gtk.h>

#include <algorithm>
#include <atomic>
#include <clocale>
#include <numeric>
#include <unistd.h>

using std::string;

static const int GUTTER = 54, PADDING = 16;

static GtkWidget *window, *box, *view, *completions, *completion_list;
static GtkTextBuffer *buffer;
static string sheet; // name of the open sheet
static guint save_timer = 0;
static std::atomic<bool> redraw_queued = false;

static string buffer_text() {
	GtkTextIter start, end;
	gtk_text_buffer_get_bounds(buffer, &start, &end);
	char *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
	string result = text;
	g_free(text);
	return result;
}

static GtkTextIter cursor() {
	GtkTextIter iter;
	gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
	return iter;
}

// ---- The sheet: a GtkTextView that draws line numbers and results in its margins ----

G_DECLARE_FINAL_TYPE(SheetView, sheet_view, RECKON, SHEET_VIEW, GtkTextView)
struct _SheetView {
	GtkTextView parent;
};
G_DEFINE_FINAL_TYPE(SheetView, sheet_view, GTK_TYPE_TEXT_VIEW)

static int results_width(GtkWidget *widget) { return CLAMP(gtk_widget_get_width(widget) * 2 / 5, 120, 420); }

static void draw_text(GtkWidget *widget, GtkSnapshot *snapshot, const string &text, float x, float y, int width, PangoAlignment align, GdkRGBA color) {
	PangoLayout *layout = gtk_widget_create_pango_layout(widget, text.c_str());
	pango_layout_set_width(layout, width * PANGO_SCALE);
	pango_layout_set_alignment(layout, align);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	graphene_point_t origin = {x, y};
	gtk_snapshot_save(snapshot);
	gtk_snapshot_translate(snapshot, &origin);
	gtk_snapshot_append_layout(snapshot, layout, &color);
	gtk_snapshot_restore(snapshot);
	g_object_unref(layout);
}

// ---- References: "line3" is drawn as a token that shows the answer on line 3 ----

struct Token {
	int start, end; // character offsets
	int width, spacing;
	string answer;
	GtkTextTag *tag; // hides the text and stretches it to the width of the token
	bool operator==(const Token &other) const { return start == other.start && end == other.end && width == other.width && answer == other.answer; }
};
static std::vector<Token> tokens;
static string suggestion; // the rest of the name being typed, drawn after the cursor
static int last_insert, last_bound; // where the cursor was, to tell which way it moves

static int text_width(const string &text) {
	int width;
	PangoLayout *layout = gtk_widget_create_pango_layout(view, text.c_str());
	pango_layout_get_pixel_size(layout, &width, nullptr);
	g_object_unref(layout);
	return width;
}

static void update_suggestion() {
	GtkTextIter start = cursor(), end = start;
	suggestion.clear();
	if (gtk_text_iter_ends_line(&end) && !gtk_text_buffer_get_has_selection(buffer)) {
		gtk_text_iter_set_line_offset(&start, 0);
		char *before = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
		suggestion = suggest_variable(buffer_text(), gtk_text_iter_get_line(&start), before);
		g_free(before);
	}
	gtk_widget_queue_draw(view);
}

// Whether the tag still covers its token; text that was replaced has lost it.
static bool is_tagged(const Token &token) {
	GtkTextIter start, end;
	gtk_text_buffer_get_iter_at_offset(buffer, &start, token.start);
	gtk_text_buffer_get_iter_at_offset(buffer, &end, token.end);
	if (!gtk_text_iter_starts_tag(&start, token.tag)) return false;
	gtk_text_iter_forward_to_tag_toggle(&start, token.tag); // returns false at the end of the buffer
	return gtk_text_iter_equal(&start, &end);
}

static void update_tokens() {
	std::vector<Token> found;
	std::vector<string> results = engine_results();
	for (const Reference &reference : find_references(buffer_text())) {
		if (reference.target >= reference.line || reference.target >= results.size() || results[reference.target].empty()) continue;
		GtkTextIter start, end;
		gtk_text_buffer_get_iter_at_line_index(buffer, &start, reference.line, reference.start);
		end = start;
		gtk_text_iter_forward_chars(&end, reference.length);
		Token token = {gtk_text_iter_get_offset(&start), gtk_text_iter_get_offset(&end), 0, 0, results[reference.target], nullptr};
		int hidden_width = text_width(string(reference.length, '0')); // letter spacing cannot be negative
		int length = reference.length, wanted = MIN(text_width(token.answer) + 14, 220);
		token.spacing = (MAX(0, wanted - hidden_width) + length - 1) / length; // whole pixels, as Pango rounds to them
		token.width = hidden_width + token.spacing * length;
		found.push_back(token);
	}
	if (found != tokens || !std::all_of(tokens.begin(), tokens.end(), is_tagged)) {
		GtkTextTagTable *tags = gtk_text_buffer_get_tag_table(buffer);
		for (Token &token : tokens) gtk_text_tag_table_remove(tags, token.tag);
		tokens = std::move(found);
		for (Token &token : tokens) {
			GtkTextIter start, end;
			gtk_text_buffer_get_iter_at_offset(buffer, &start, token.start);
			gtk_text_buffer_get_iter_at_offset(buffer, &end, token.end);
			GdkRGBA hidden = {0, 0, 0, 0.0001}; // GTK ignores an alpha of exactly 0
			token.tag = gtk_text_buffer_create_tag(buffer, nullptr, "letter-spacing", token.spacing * PANGO_SCALE, "foreground-rgba", &hidden, nullptr);
			gtk_text_buffer_apply_tag(buffer, token.tag, &start, &end);
		}
	}
	GtkTextIter insert, bound;
	gtk_text_buffer_get_iter_at_mark(buffer, &insert, gtk_text_buffer_get_insert(buffer));
	gtk_text_buffer_get_iter_at_mark(buffer, &bound, gtk_text_buffer_get_selection_bound(buffer));
	last_insert = gtk_text_iter_get_offset(&insert);
	last_bound = gtk_text_iter_get_offset(&bound);
	update_suggestion();
}

static void draw_tokens(GtkWidget *widget, GtkSnapshot *snapshot, GdkRGBA accent) {
	GdkRGBA light = accent, on_accent;
	light.alpha = 0.18;
	gdk_rgba_parse(&on_accent, accent.red > 0.5 ? "#1e1e1e" : "#ffffff");
	GtkTextIter selection_start, selection_end;
	gtk_text_buffer_get_selection_bounds(buffer, &selection_start, &selection_end);
	for (const Token &token : tokens) {
		// Solid when selected, to cover the hidden text, which GTK recolors.
		bool selected = gtk_text_iter_get_offset(&selection_start) <= token.start && gtk_text_iter_get_offset(&selection_end) >= token.end;
		GtkTextIter start;
		GdkRectangle at;
		gtk_text_buffer_get_iter_at_offset(buffer, &start, token.start);
		gtk_text_view_get_iter_location(GTK_TEXT_VIEW(widget), &start, &at);
		graphene_rect_t rect = GRAPHENE_RECT_INIT((float)at.x + 1, (float)at.y, (float)token.width - 2, (float)at.height);
		GskRoundedRect rounded;
		gsk_rounded_rect_init_from_rect(&rounded, &rect, 5);
		gtk_snapshot_push_rounded_clip(snapshot, &rounded);
		gtk_snapshot_append_color(snapshot, selected ? &accent : &light, &rect);
		gtk_snapshot_pop(snapshot);
		draw_text(widget, snapshot, token.answer, at.x + 6, at.y, token.width - 12, PANGO_ALIGN_CENTER, selected ? on_accent : accent);
	}
}

// The cursor steps over a token instead of into its hidden text.
static void on_mark_set(GtkTextBuffer *, GtkTextIter *, GtkTextMark *mark, gpointer) {
	bool is_insert = mark == gtk_text_buffer_get_insert(buffer);
	if (!is_insert && mark != gtk_text_buffer_get_selection_bound(buffer)) return;
	GtkTextIter iter;
	gtk_text_buffer_get_iter_at_mark(buffer, &iter, mark);
	int at = gtk_text_iter_get_offset(&iter), &last = is_insert ? last_insert : last_bound;
	for (const Token &token : tokens) {
		if (at <= token.start || at >= token.end) continue;
		gtk_text_iter_set_offset(&iter, last <= token.start ? token.end : token.start);
		gtk_text_buffer_move_mark(buffer, mark, &iter); // comes back here
		return;
	}
	last = at;
	update_suggestion();
}

// Selects the token beside the cursor, so that deleting removes all of it.
static void select_token(bool before) {
	if (gtk_text_buffer_get_has_selection(buffer)) return;
	GtkTextIter start = cursor(), end = start;
	int at = gtk_text_iter_get_offset(&start);
	for (const Token &token : tokens) {
		if (at != (before ? token.end : token.start)) continue;
		gtk_text_iter_set_offset(&start, token.start);
		gtk_text_iter_set_offset(&end, token.end);
		gtk_text_buffer_select_range(buffer, &end, &start);
		return;
	}
}

static void sheet_view_snapshot_layer(GtkTextView *text_view, GtkTextViewLayer layer, GtkSnapshot *snapshot) {
	GtkWidget *widget = GTK_WIDGET(text_view);
	GdkRectangle visible;
	gtk_text_view_get_visible_rect(text_view, &visible);
	int column = results_width(widget), column_x = gtk_widget_get_width(widget) - column;

	GdkRGBA text, dim, accent;
	gtk_widget_get_color(widget, &text);
	dim = text;
	dim.alpha = 0.4;
	gdk_rgba_parse(&accent, text.red > 0.5 ? "#8ab4f8" : "#1a5fb4");
	if (layer != GTK_TEXT_VIEW_LAYER_BELOW_TEXT) {
		draw_tokens(widget, snapshot, accent);
		GtkTextIter iter = cursor();
		GdkRectangle at;
		gtk_text_view_get_iter_location(text_view, &iter, &at);
		if (!suggestion.empty() && at.x < column_x) draw_text(widget, snapshot, suggestion, at.x, at.y, column_x - at.x, PANGO_ALIGN_LEFT, dim);
		return;
	}
	GdkRGBA tint = text;
	tint.alpha = 0.04;
	graphene_rect_t background = GRAPHENE_RECT_INIT((float)column_x, (float)visible.y - 100, (float)column, (float)visible.height + 200);
	gtk_snapshot_append_color(snapshot, &tint, &background);

	if (gtk_text_buffer_get_char_count(buffer) == 0) {
		draw_text(widget, snapshot, "Type some math", GUTTER, gtk_text_view_get_pixels_above_lines(text_view), column_x - GUTTER, PANGO_ALIGN_LEFT, dim);
		draw_text(widget, snapshot, "Right-click for sheets", GUTTER, 60, column_x - GUTTER, PANGO_ALIGN_LEFT, dim);
	}

	std::vector<string> results = engine_results();
	GtkTextIter iter;
	gtk_text_view_get_line_at_y(text_view, &iter, visible.y, nullptr);
	for (int line = gtk_text_iter_get_line(&iter); line < gtk_text_buffer_get_line_count(buffer); line++) {
		int y, height;
		gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
		gtk_text_view_get_line_yrange(text_view, &iter, &y, &height);
		if (y > visible.y + visible.height) break;
		y += gtk_text_view_get_pixels_above_lines(text_view);
		draw_text(widget, snapshot, std::to_string(line + 1), 0, y, GUTTER - 14, PANGO_ALIGN_RIGHT, dim);
		if (line < (int)results.size()) draw_text(widget, snapshot, results[line], column_x + PADDING, y, column - 2 * PADDING, PANGO_ALIGN_RIGHT, accent);
	}
}

static void sheet_view_size_allocate(GtkWidget *widget, int width, int height, int baseline) {
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(widget), results_width(widget) + PADDING);
	GTK_WIDGET_CLASS(sheet_view_parent_class)->size_allocate(widget, width, height, baseline);
}

static void sheet_view_class_init(SheetViewClass *klass) {
	GTK_TEXT_VIEW_CLASS(klass)->snapshot_layer = sheet_view_snapshot_layer;
	GTK_WIDGET_CLASS(klass)->size_allocate = sheet_view_size_allocate;
}
static void sheet_view_init(SheetView *) {}

// The line whose result is at (x, y), or -1.
static int result_at(double x, double y) {
	if (x < gtk_widget_get_width(view) - results_width(view)) return -1;
	int buffer_y, top, height;
	gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, x, y, nullptr, &buffer_y);
	GtkTextIter iter;
	gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(view), &iter, buffer_y, nullptr);
	gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(view), &iter, &top, &height);
	size_t line = gtk_text_iter_get_line(&iter);
	std::vector<string> results = engine_results();
	return buffer_y < top + height && line < results.size() && !results[line].empty() ? (int)line : -1;
}

static void insert(const string &text) {
	gtk_text_buffer_begin_user_action(buffer);
	gtk_text_buffer_delete_selection(buffer, TRUE, TRUE);
	gtk_text_buffer_insert_at_cursor(buffer, text.c_str(), -1);
	gtk_text_buffer_end_user_action(buffer);
}

static void insert_reference(int line) {
	GtkTextIter start, before;
	gtk_text_buffer_get_selection_bounds(buffer, &start, nullptr);
	before = start;
	gunichar previous = !gtk_text_iter_starts_line(&start) && gtk_text_iter_backward_char(&before) ? gtk_text_iter_get_char(&before) : 0;
	bool joins = g_unichar_isalnum(previous) || previous == '_';
	insert((joins ? " " : "") + reference_to(buffer_text(), line, gtk_text_iter_get_line(&start)));
}

// Clicking a result refers to it from the current line. Right-clicking moves
// there first, so the menu's Copy Result copies the one under the pointer.
static void on_press(GtkGestureClick *gesture, int, double x, double y, gpointer) {
	if (x < gtk_widget_get_width(view) - results_width(view)) return;
	int line = result_at(x, y);
	if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture)) == GDK_BUTTON_SECONDARY) {
		GtkTextIter iter;
		if (line >= 0 && gtk_text_buffer_get_iter_at_line(buffer, &iter, line)) gtk_text_buffer_place_cursor(buffer, &iter);
		return;
	}
	gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
	GtkTextIter start; // where the reference goes, replacing any selection
	gtk_text_buffer_get_selection_bounds(buffer, &start, nullptr);
	if (line >= 0 && line < gtk_text_iter_get_line(&start)) insert_reference(line);
}

static void on_motion(GtkEventControllerMotion *, double x, double y, gpointer) {
	if (x >= gtk_widget_get_width(view) - results_width(view)) gtk_widget_set_cursor_from_name(view, result_at(x, y) >= 0 ? "pointer" : "default");
	else gtk_widget_set_cursor_from_name(view, "text");
}

// ---- Completion ----

static GtkTextIter word_start() {
	GtkTextIter start = cursor();
	while (!gtk_text_iter_starts_line(&start)) {
		GtkTextIter previous = start;
		gtk_text_iter_backward_char(&previous);
		gunichar c = gtk_text_iter_get_char(&previous);
		if (!g_unichar_isalnum(c) && c != '_') break;
		start = previous;
	}
	return start;
}

static void accept_completion(const char *name) {
	GtkTextIter start = word_start(), end = cursor();
	gtk_widget_set_visible(completions, FALSE);
	gtk_text_buffer_begin_user_action(buffer);
	gtk_text_buffer_delete(buffer, &start, &end);
	gtk_text_buffer_insert_at_cursor(buffer, name, -1);
	gtk_text_buffer_end_user_action(buffer);
}

static const char *row_text(GtkListBoxRow *row) { return gtk_label_get_text(GTK_LABEL(gtk_list_box_row_get_child(row))); }

static GtkWidget *row_label(const string &text) {
	GtkWidget *label = gtk_label_new(text.c_str());
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	return label;
}

// Returns false when there is nothing to complete.
static bool show_completions(bool accept_only_match) {
	GtkTextIter start = word_start(), end = cursor();
	char *prefix = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
	std::vector<string> found = engine_completions(prefix);
	g_free(prefix);
	gtk_widget_set_visible(completions, FALSE);
	if (found.empty()) return false;
	if (accept_only_match && found.size() == 1) {
		accept_completion(found[0].c_str());
		return true;
	}
	if (found.size() > 8) found.resize(8);
	gtk_list_box_remove_all(GTK_LIST_BOX(completion_list));
	for (const string &name : found) gtk_list_box_append(GTK_LIST_BOX(completion_list), row_label(name));
	gtk_list_box_select_row(GTK_LIST_BOX(completion_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(completion_list), 0));

	GdkRectangle rect;
	gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &start, &rect);
	gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, rect.x, rect.y, &rect.x, &rect.y);
	rect.width = 1;
	gtk_popover_set_pointing_to(GTK_POPOVER(completions), &rect);
	gtk_popover_popup(GTK_POPOVER(completions));
	return true;
}

// Starting a line with an operator continues from the answer above it.
static bool continue_from_above(gunichar typed) {
	GtkTextIter start = cursor(), end = start;
	if (!gtk_text_iter_ends_line(&end) || gtk_text_buffer_get_has_selection(buffer)) return false;
	gtk_text_iter_set_line_offset(&start, 0);
	char utf8[7] = {}, *line = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
	g_unichar_to_utf8(typed, utf8);
	string text = continue_answer(line, gtk_text_iter_get_line(&start), utf8);
	g_free(line);
	if (text.empty()) return false;
	gtk_text_buffer_select_range(buffer, &end, &start);
	insert(text);
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer));
	return true;
}

static gboolean on_key(GtkEventControllerKey *, guint key, guint, GdkModifierType state, gpointer) {
	bool open = gtk_widget_get_visible(completions);
	if (key == GDK_KEY_BackSpace || key == GDK_KEY_Delete) select_token(key == GDK_KEY_BackSpace);
	gunichar typed = state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK) ? 0 : gdk_keyval_to_unicode(key);
	if (g_unichar_isprint(typed) && continue_from_above(typed)) return TRUE;
	if (key == GDK_KEY_Tab && !open && !suggestion.empty()) {
		insert(suggestion);
		return TRUE;
	}
	if ((key == GDK_KEY_Tab && !open) || (key == GDK_KEY_space && (state & GDK_CONTROL_MASK))) return show_completions(true);
	if (!open) return FALSE;
	GtkListBox *list = GTK_LIST_BOX(completion_list);
	GtkListBoxRow *row = gtk_list_box_get_selected_row(list);
	if (!row) {
		gtk_widget_set_visible(completions, FALSE);
		return key == GDK_KEY_Escape;
	}
	switch (key) {
	case GDK_KEY_Tab:
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter: {
		string name = row_text(row);
		accept_completion(name.c_str());
		return TRUE;
	}
	case GDK_KEY_Up:
	case GDK_KEY_Down:
		row = gtk_list_box_get_row_at_index(list, gtk_list_box_row_get_index(row) + (key == GDK_KEY_Up ? -1 : 1));
		if (row) gtk_list_box_select_row(list, row);
		return TRUE;
	case GDK_KEY_Escape:
	case GDK_KEY_Left:
	case GDK_KEY_Right:
		gtk_widget_set_visible(completions, FALSE);
		return key == GDK_KEY_Escape;
	}
	return FALSE;
}

// ---- Sheets ----

static gboolean save(gpointer = nullptr) {
	if (save_timer) g_source_remove(save_timer);
	save_timer = 0;
	bool saved = sheet_save(sheet, buffer_text());
	gtk_window_set_title(GTK_WINDOW(window), (sheet + (saved ? "" : " (could not save)")).c_str());
	return G_SOURCE_REMOVE;
}

static void open_sheet(const string &name) {
	if (save_timer) save();
	sheet = name;
	string text = sheet_load(name);
	while (!text.empty() && text.back() == '\n') text.pop_back();
	gtk_text_buffer_begin_irreversible_action(buffer);
	gtk_text_buffer_set_text(buffer, text.c_str(), text.size());
	gtk_text_buffer_end_irreversible_action(buffer);
	if (save_timer) g_source_remove(save_timer); // loading is not an edit
	save_timer = 0;
	gtk_window_set_title(GTK_WINDOW(window), name.c_str());
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer));
}


static void text_changed() {
	engine_evaluate(buffer_text());
	update_tokens();
	if (save_timer) g_source_remove(save_timer);
	save_timer = g_timeout_add(500, [](gpointer) -> gboolean {
		save_timer = 0;
		return save();
	}, nullptr);
	if (gtk_widget_get_visible(completions)) g_idle_add_once([](gpointer) { show_completions(false); }, nullptr);
}

// References follow their lines through each edit. Undo and redo are not user
// actions here: they restore the references together with the text.
static bool editing = false, edited, rewriting;
static std::vector<int> origins;

static void on_begin_action(GtkTextBuffer *, gpointer) {
	editing = true;
	edited = false;
	origins.resize(gtk_text_buffer_get_line_count(buffer));
	std::iota(origins.begin(), origins.end(), 0);
}

static void on_insert(GtkTextBuffer *, GtkTextIter *at, char *text, int length, gpointer) {
	int line = gtk_text_iter_get_line(at);
	if (editing) track_edit(origins, line, line, gtk_text_iter_starts_line(at), gtk_text_iter_ends_line(at), std::count(text, text + (length < 0 ? strlen(text) : length), '\n'));
}

static void on_delete(GtkTextBuffer *, GtkTextIter *start, GtkTextIter *end, gpointer) {
	if (editing) track_edit(origins, gtk_text_iter_get_line(start), gtk_text_iter_get_line(end), gtk_text_iter_starts_line(start), gtk_text_iter_ends_line(end), 0);
}

static void on_changed(GtkTextBuffer *, gpointer) {
	if (rewriting) return;
	edited = true;
	if (!editing) text_changed();
}

static void on_end_action(GtkTextBuffer *, gpointer) {
	editing = false;
	if (!edited) return;
	auto moved = moved_references(buffer_text(), origins);
	rewriting = true;
	for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
		GtkTextIter start, end;
		gtk_text_buffer_get_iter_at_line_index(buffer, &start, it->first.line, it->first.start);
		end = start;
		gtk_text_iter_forward_chars(&end, it->first.length);
		gtk_text_buffer_delete(buffer, &start, &end);
		gtk_text_buffer_insert(buffer, &start, it->second.c_str(), -1);
	}
	rewriting = false;
	text_changed();
}

static GtkWidget *open_popover(GtkWidget *child) {
	GtkWidget *popover = gtk_popover_new();
	gtk_widget_set_parent(popover, box);
	gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
	gtk_popover_set_child(GTK_POPOVER(popover), child);
	GdkRectangle top = {gtk_widget_get_width(box) / 2, 0, 1, 1};
	gtk_popover_set_pointing_to(GTK_POPOVER(popover), &top);
	g_signal_connect(popover, "closed", G_CALLBACK(+[](GtkPopover *closed, gpointer) {
		g_idle_add_once([](gpointer widget) { gtk_widget_unparent(GTK_WIDGET(widget)); }, closed);
		gtk_widget_grab_focus(view);
	}), nullptr);
	gtk_popover_popup(GTK_POPOVER(popover));
	return popover;
}

static void open_row(GtkListBoxRow *row) {
	if (!row) return;
	string name = row_text(row);
	gtk_popover_popdown(GTK_POPOVER(gtk_widget_get_ancestor(GTK_WIDGET(row), GTK_TYPE_POPOVER)));
	open_sheet(name);
}

static void action_open(GSimpleAction *, GVariant *, gpointer) {
	save();
	GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *search = gtk_search_entry_new(), *scroller = gtk_scrolled_window_new(), *list = gtk_list_box_new();
	gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Open sheet");
	for (const string &name : sheet_list()) gtk_list_box_append(GTK_LIST_BOX(list), row_label(name));
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), list);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroller), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroller), 280);
	gtk_widget_set_size_request(content, 300, -1);
	gtk_box_append(GTK_BOX(content), search);
	gtk_box_append(GTK_BOX(content), scroller);

	gtk_list_box_set_filter_func(GTK_LIST_BOX(list), [](GtkListBoxRow *row, gpointer entry) -> gboolean {
		char *query = g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(entry)), -1), *name = g_utf8_casefold(row_text(row), -1);
		bool matches = strstr(name, query);
		g_free(query);
		g_free(name);
		return matches;
	}, search, nullptr);
	g_signal_connect_swapped(search, "changed", G_CALLBACK(gtk_list_box_invalidate_filter), list);
	g_signal_connect(search, "activate", G_CALLBACK(+[](GtkSearchEntry *, gpointer list) { open_row(gtk_list_box_get_row_at_y(GTK_LIST_BOX(list), 0)); }), list);
	g_signal_connect(list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer) { open_row(row); }), nullptr);
	GtkWidget *popover = open_popover(content);
	g_signal_connect_swapped(search, "stop-search", G_CALLBACK(gtk_popover_popdown), popover);
	gtk_widget_grab_focus(search);
}

static void action_rename(GSimpleAction *, GVariant *, gpointer) {
	save();
	GtkWidget *entry = gtk_entry_new();
	gtk_widget_set_size_request(entry, 300, -1);
	gtk_editable_set_text(GTK_EDITABLE(entry), sheet.c_str());
	g_signal_connect(entry, "activate", G_CALLBACK(+[](GtkEntry *entry, gpointer) {
		string name = sheet_clean_name(gtk_editable_get_text(GTK_EDITABLE(entry)));
		if (name != sheet && !sheet_rename(sheet, name)) {
			gtk_widget_add_css_class(GTK_WIDGET(entry), "error"); // empty or taken
			return;
		}
		sheet = name;
		gtk_window_set_title(GTK_WINDOW(window), name.c_str());
		gtk_popover_popdown(GTK_POPOVER(gtk_widget_get_ancestor(GTK_WIDGET(entry), GTK_TYPE_POPOVER)));
	}), nullptr);
	open_popover(entry);
	gtk_widget_grab_focus(entry);
}

static void action_new(GSimpleAction *, GVariant *, gpointer) {
	save();
	open_sheet(sheet_new_name());
}

static void action_duplicate(GSimpleAction *, GVariant *, gpointer) {
	save();
	string copy = sheet_unique_name(sheet + " copy");
	sheet_save(copy, buffer_text());
	open_sheet(copy);
}

static void action_trash(GSimpleAction *, GVariant *, gpointer) {
	save();
	GFile *file = g_file_new_for_path(sheet_path(sheet).c_str());
	GError *error = nullptr;
	if (g_file_query_exists(file, nullptr) && !g_file_trash(file, nullptr, &error)) {
		GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", error->message);
		gtk_alert_dialog_show(dialog, GTK_WINDOW(window));
		g_object_unref(dialog);
		g_error_free(error);
	} else {
		std::vector<string> rest = sheet_list();
		open_sheet(rest.empty() ? sheet_new_name() : rest[0]);
	}
	g_object_unref(file);
}

static void action_copy_result(GSimpleAction *, GVariant *, gpointer) {
	GtkTextIter start, end;
	gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
	std::vector<string> results = engine_results();
	string text;
	for (size_t line = gtk_text_iter_get_line(&start); line <= (size_t)gtk_text_iter_get_line(&end) && line < results.size(); line++)
		if (!results[line].empty()) text += (text.empty() ? "" : "\n") + results[line];
	if (!text.empty()) gdk_clipboard_set_text(gtk_widget_get_clipboard(view), text.c_str());
}

static void action_insert_answer(GSimpleAction *, GVariant *, gpointer) {
	GtkTextIter start;
	gtk_text_buffer_get_selection_bounds(buffer, &start, nullptr);
	std::vector<string> results = engine_results();
	int line = MIN(gtk_text_iter_get_line(&start), (int)results.size()) - 1;
	while (line >= 0 && results[line].empty()) line--;
	if (line >= 0) insert_reference(line);
}

static void action_example(GSimpleAction *, GVariant *, gpointer) {
	save();
	string name = sheet_unique_name("Example");
	sheet_save(name, example_sheet);
	open_sheet(name);
}

static void activate(GtkApplication *app, gpointer) {
	if (window) return gtk_window_present(GTK_WINDOW(window));

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, "textview.sheet { font-size: 1.25em; }");
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	window = gtk_application_window_new(app);
	gtk_window_set_default_size(GTK_WINDOW(window), 680, 480);
	view = GTK_WIDGET(g_object_new(sheet_view_get_type(), "monospace", TRUE, "wrap-mode", GTK_WRAP_WORD_CHAR, "left-margin", GUTTER, "top-margin", 12, "bottom-margin", 12, "pixels-above-lines", 3, "pixels-below-lines", 3, nullptr));
	gtk_widget_add_css_class(view, "sheet");
	buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
	GtkWidget *scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), view);
	gtk_widget_set_hexpand(scroller, TRUE);
	gtk_widget_set_vexpand(scroller, TRUE);
	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(box), scroller);
	gtk_window_set_child(GTK_WINDOW(window), box);

	completions = gtk_popover_new();
	completion_list = gtk_list_box_new();
	gtk_widget_set_parent(completions, box);
	gtk_popover_set_autohide(GTK_POPOVER(completions), FALSE); // keep typing while it is open
	gtk_popover_set_has_arrow(GTK_POPOVER(completions), FALSE);
	gtk_popover_set_child(GTK_POPOVER(completions), completion_list);
	gtk_widget_set_can_focus(completions, FALSE);
	gtk_widget_set_halign(completions, GTK_ALIGN_START);
	g_signal_connect(completion_list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer) {
		string name = row_text(row);
		accept_completion(name.c_str());
	}), nullptr);

	struct {
		const char *label, *name, *key;
		void (*run)(GSimpleAction *, GVariant *, gpointer);
	} actions[] = {
		{"Copy Result", "copy-result", "<Control><Shift>c", action_copy_result},
		{"Insert Previous Answer", "insert-answer", "<Control>backslash", action_insert_answer},
		{"New Sheet", "new", "<Control>n", action_new},
		{"Open Sheet…", "open", "<Control>o", action_open},
		{"Rename Sheet…", "rename", "F2", action_rename},
		{"Duplicate Sheet", "duplicate", "<Control><Shift>d", action_duplicate},
		{"Move Sheet to Trash", "trash", nullptr, action_trash},
		{"Example Sheet", "example", nullptr, action_example},
		{nullptr, "close", "<Control>w", [](GSimpleAction *, GVariant *, gpointer) { gtk_window_close(GTK_WINDOW(window)); }},
		{nullptr, "quit", "<Control>q", [](GSimpleAction *, GVariant *, gpointer) { gtk_window_close(GTK_WINDOW(window)); }},
	};
	GMenu *menu = g_menu_new(), *sheets = g_menu_new();
	for (auto &item : actions) {
		GSimpleAction *action = g_simple_action_new(item.name, nullptr);
		g_signal_connect(action, "activate", G_CALLBACK(item.run), nullptr);
		g_action_map_add_action(G_ACTION_MAP(window), G_ACTION(action));
		string detailed = string("win.") + item.name;
		const char *keys[] = {item.key, nullptr};
		if (item.key) gtk_application_set_accels_for_action(app, detailed.c_str(), keys);
		if (item.label) g_menu_append(item.run == action_copy_result || item.run == action_insert_answer ? menu : sheets, item.label, detailed.c_str());
	}
	g_menu_append_section(menu, nullptr, G_MENU_MODEL(sheets));
	gtk_text_view_set_extra_menu(GTK_TEXT_VIEW(view), G_MENU_MODEL(menu));

	GtkGesture *click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
	g_signal_connect(click, "pressed", G_CALLBACK(on_press), nullptr);
	gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(click));
	GtkEventController *motion = gtk_event_controller_motion_new();
	g_signal_connect(motion, "motion", G_CALLBACK(on_motion), nullptr);
	gtk_widget_add_controller(view, motion);
	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), nullptr);
	gtk_widget_add_controller(view, keys);
	g_signal_connect(buffer, "changed", G_CALLBACK(on_changed), nullptr);
	g_signal_connect(buffer, "begin-user-action", G_CALLBACK(on_begin_action), nullptr);
	g_signal_connect(buffer, "insert-text", G_CALLBACK(on_insert), nullptr);
	g_signal_connect(buffer, "delete-range", G_CALLBACK(on_delete), nullptr);
	g_signal_connect(buffer, "end-user-action", G_CALLBACK(on_end_action), nullptr); // still inside the undo step
	g_signal_connect(buffer, "mark-set", G_CALLBACK(on_mark_set), nullptr);
	g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow *, gpointer) -> gboolean {
		save();
		return FALSE;
	}), nullptr);

	std::vector<string> recent = sheet_list();
	open_sheet(recent.empty() ? sheet_new_name() : recent[0]);
	gtk_window_present(GTK_WINDOW(window));
}

int main(int argc, char **argv) {
	setlocale(LC_ALL, "");
	gtk_disable_setlocale(); // keep GTK from changing the calculator's locale
	setenv("GSK_RENDERER", "cairo", 0); // a page of text needs no GPU context
	sheets_init(string(g_get_user_data_dir()) + "/reckon");
	engine_start(argv, [] {
		if (!redraw_queued.exchange(true)) g_idle_add_once([](gpointer) {
			redraw_queued = false;
			if (view) update_tokens();
		}, nullptr);
	});
	GtkApplication *app = gtk_application_new("dev.asimpson.reckon", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), nullptr);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	_exit(status); // the engine thread is still running, so skip static destructors
}

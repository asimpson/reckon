#include "core.h"

#import <Cocoa/Cocoa.h>

#include <atomic>
#include <clocale>
#include <numeric>
#include <unistd.h>

using std::string;

static const CGFloat GUTTER = 54, PADDING = 16;

static NSString *ns(const string &s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

// ---- The sheet: an NSTextView that draws line numbers and results in its margins ----

// "line3" is drawn as a token that shows the answer on line 3.
struct Token {
	NSRange range;
	string answer;
	CGFloat width;
	bool operator==(const Token &other) const { return NSEqualRanges(range, other.range) && answer == other.answer; }
};

@interface SheetView : NSTextView <NSLayoutManagerDelegate>
- (void)updateTokens;
@end

@implementation SheetView {
	std::vector<Token> tokens;
	string suggestion; // the rest of the name being typed, drawn after the cursor
	BOOL editing; // the text is changing, so tokens are out of date
	BOOL skippedGlyphs;
	std::vector<int> origins;
}

- (CGFloat)resultsWidth { return MAX(120, MIN(420, NSWidth(self.bounds) * 0.4)); }

- (NSPoint)textContainerOrigin { return NSMakePoint(GUTTER - self.textContainer.lineFragmentPadding, 12); }

- (void)setFrameSize:(NSSize)size {
	[super setFrameSize:size];
	self.textContainer.size = NSMakeSize(MAX(50, size.width - GUTTER - self.resultsWidth - PADDING), CGFLOAT_MAX);
}

// Calls `visit` with each line's number and the rectangle of its first row.
- (void)eachLine:(void (^)(size_t line, NSRect rect, BOOL *stop))visit {
	NSLayoutManager *layout = self.layoutManager;
	[layout ensureLayoutForTextContainer:self.textContainer];
	NSString *text = self.string;
	size_t line = 0;
	BOOL stop = NO;
	CGFloat top = self.textContainerOrigin.y;
	for (NSUInteger at = 0; at < text.length && !stop; line++) {
		NSRect rect = [layout lineFragmentRectForGlyphAtIndex:[layout glyphIndexForCharacterAtIndex:at] effectiveRange:nil];
		visit(line, NSOffsetRect(rect, 0, top), &stop);
		at = NSMaxRange([text lineRangeForRange:NSMakeRange(at, 0)]);
	}
	if (stop) return;
	NSRect last = layout.extraLineFragmentRect; // an empty last line
	if (text.length == 0 || NSHeight(last) > 0) visit(line, NSOffsetRect(last, 0, top), &stop);
}

- (void)drawText:(NSString *)text in:(NSRect)rect align:(NSTextAlignment)align color:(NSColor *)color {
	NSMutableParagraphStyle *style = [self.defaultParagraphStyle mutableCopy];
	style.alignment = align;
	style.lineBreakMode = NSLineBreakByTruncatingTail;
	[text drawInRect:rect withAttributes:@{NSFontAttributeName : self.font, NSForegroundColorAttributeName : color, NSParagraphStyleAttributeName : style}];
}

- (void)drawViewBackgroundInRect:(NSRect)dirty {
	[super drawViewBackgroundInRect:dirty];
	CGFloat column = self.resultsWidth, x = NSWidth(self.bounds) - column;
	[[NSColor.labelColor colorWithAlphaComponent:0.04] setFill];
	NSRectFillUsingOperation(NSIntersectionRect(dirty, NSMakeRect(x, NSMinY(dirty), column, NSHeight(dirty))), NSCompositingOperationSourceOver);

	std::vector<string> results = engine_results();
	[self eachLine:^(size_t line, NSRect rect, BOOL *stop) {
		if (NSMinY(rect) > NSMaxY(dirty)) *stop = YES;
		if (*stop || NSMaxY(rect) < NSMinY(dirty)) return;
		CGFloat y = NSMinY(rect), height = NSHeight(rect);
		[self drawText:[NSString stringWithFormat:@"%zu", line + 1] in:NSMakeRect(0, y, GUTTER - 14, height) align:NSTextAlignmentRight color:NSColor.tertiaryLabelColor];
		if (line < results.size() && !results[line].empty()) [self drawText:ns(results[line]) in:NSMakeRect(x + PADDING, y, column - 2 * PADDING, height) align:NSTextAlignmentRight color:NSColor.controlAccentColor];
		if (self.string.length == 0) [self drawText:@"Type some math" in:NSMakeRect(GUTTER, y, x - GUTTER, height) align:NSTextAlignmentLeft color:NSColor.tertiaryLabelColor];
	}];
}

// ---- References ----

- (NSRange)rangeOf:(const Reference &)reference in:(const string &)text {
	size_t at = 0;
	for (size_t line = 0; line < reference.line; line++) at = text.find('\n', at) + 1;
	NSString *before = [[NSString alloc] initWithBytes:text.data() length:at + reference.start encoding:NSUTF8StringEncoding];
	return NSMakeRange(before.length, reference.length);
}

- (void)updateSuggestion {
	NSRange at = self.selectedRange;
	NSString *text = self.string;
	suggestion.clear();
	if (at.length == 0 && at.location <= text.length && !self.hasMarkedText && (at.location == text.length || [text characterAtIndex:at.location] == '\n')) {
		NSUInteger start = [text lineRangeForRange:at].location;
		suggestion = suggest_variable(text.UTF8String, [self lineOf:start], [text substringWithRange:NSMakeRange(start, at.location - start)].UTF8String);
	}
	self.needsDisplay = YES;
}

- (void)updateTokens {
	if (editing) return;
	string text = self.string.UTF8String;
	std::vector<string> results = engine_results();
	std::vector<Token> found;
	for (const Reference &reference : find_references(text)) {
		if (reference.target >= reference.line || reference.target >= results.size() || results[reference.target].empty()) continue;
		const string &answer = results[reference.target];
		CGFloat width = [ns(answer) sizeWithAttributes:@{NSFontAttributeName : self.font}].width;
		found.push_back({[self rangeOf:reference in:text], answer, MIN(ceil(width) + 14, 220)});
	}
	[self updateSuggestion];
	if (!skippedGlyphs && found == tokens) return;
	skippedGlyphs = NO;
	tokens = found;
	NSRange all = NSMakeRange(0, self.string.length);
	[self.layoutManager invalidateGlyphsForCharacterRange:all changeInLength:0 actualCharacterRange:nil];
	[self.layoutManager invalidateLayoutForCharacterRange:all actualCharacterRange:nil];
}

- (const Token *)tokenAt:(NSUInteger)character {
	if (editing) return nullptr;
	for (const Token &token : tokens)
		if (NSLocationInRange(character, token.range) && NSMaxRange(token.range) <= self.string.length) return &token;
	return nullptr;
}

// A token's first character becomes a space as wide as the token; the rest take no room.
- (NSUInteger)layoutManager:(NSLayoutManager *)layout shouldGenerateGlyphs:(const CGGlyph *)glyphs properties:(const NSGlyphProperty *)properties characterIndexes:(const NSUInteger *)characters font:(NSFont *)font forGlyphRange:(NSRange)range {
	if (tokens.empty()) return 0;
	if (editing) {
		skippedGlyphs = YES; // regenerate even if the same token ends up at the same offset
		return 0;
	}
	std::vector<NSGlyphProperty> changed(properties, properties + range.length);
	for (NSUInteger i = 0; i < range.length; i++)
		if (const Token *token = [self tokenAt:characters[i]]) changed[i] = characters[i] == token->range.location ? NSGlyphPropertyControlCharacter : NSGlyphPropertyNull;
	[layout setGlyphs:glyphs properties:changed.data() characterIndexes:characters font:font forGlyphRange:range];
	return range.length;
}

- (NSControlCharacterAction)layoutManager:(NSLayoutManager *)layout shouldUseAction:(NSControlCharacterAction)action forControlCharacterAtIndex:(NSUInteger)character {
	return [self tokenAt:character] ? NSControlCharacterActionWhitespace : action;
}

- (NSRect)layoutManager:(NSLayoutManager *)layout boundingBoxForControlGlyphAtIndex:(NSUInteger)glyph forTextContainer:(NSTextContainer *)container proposedLineFragment:(NSRect)line glyphPosition:(NSPoint)position characterIndex:(NSUInteger)character {
	const Token *token = [self tokenAt:character];
	return NSMakeRect(position.x, position.y, token ? token->width : 0, NSHeight(line));
}

- (void)drawRect:(NSRect)dirty {
	[super drawRect:dirty];
	if (editing) return; // updateTokens draws again once they match the text
	NSLayoutManager *layout = self.layoutManager;
	NSUInteger at = self.selectedRange.location, length = self.string.length;
	if (!suggestion.empty() && at > 0 && at <= length) {
		NSUInteger glyph = [layout glyphIndexForCharacterAtIndex:at - 1];
		NSRect typed = [layout boundingRectForGlyphRange:NSMakeRange(glyph, 1) inTextContainer:self.textContainer];
		CGFloat x = self.textContainerOrigin.x + NSMaxX(typed);
		[self drawText:ns(suggestion) in:NSMakeRect(x, self.textContainerOrigin.y + NSMinY(typed), NSWidth(self.bounds) - self.resultsWidth - x, NSHeight(typed)) align:NSTextAlignmentLeft color:NSColor.tertiaryLabelColor];
	}
	CGFloat height = ceil([layout defaultLineHeightForFont:self.font]);
	for (const Token &token : tokens) {
		if (NSMaxRange(token.range) > length) continue;
		NSUInteger glyph = [layout glyphIndexForCharacterAtIndex:token.range.location];
		NSRect line = [layout lineFragmentRectForGlyphAtIndex:glyph effectiveRange:nil];
		CGFloat x = self.textContainerOrigin.x + NSMinX(line) + [layout locationForGlyphAtIndex:glyph].x;
		line = NSOffsetRect(line, 0, self.textContainerOrigin.y);
		BOOL selected = NSIntersectionRange(self.selectedRange, token.range).length > 0;
		[[NSColor.controlAccentColor colorWithAlphaComponent:selected ? 1 : 0.18] setFill];
		[[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 1, NSMaxY(line) - height, token.width - 2, height) xRadius:5 yRadius:5] fill];
		[self drawText:ns(token.answer) in:NSMakeRect(x + 6, NSMinY(line), token.width - 12, NSHeight(line)) align:NSTextAlignmentCenter color:selected ? NSColor.alternateSelectedControlTextColor : NSColor.controlAccentColor];
	}
}

// The cursor steps over a token instead of into its hidden text.
- (NSUInteger)besideToken:(NSUInteger)at from:(NSUInteger)last {
	const Token *token = [self tokenAt:at];
	if (!token || at == token->range.location) return at;
	return last <= token->range.location ? NSMaxRange(token->range) : token->range.location;
}

- (void)setSelectedRanges:(NSArray<NSValue *> *)ranges affinity:(NSSelectionAffinity)affinity stillSelecting:(BOOL)selecting {
	if (!editing && !tokens.empty() && ranges.count == 1) {
		NSRange from = self.selectedRange, to = ranges[0].rangeValue;
		NSUInteger start = [self besideToken:to.location from:from.location];
		NSUInteger end = to.length ? [self besideToken:NSMaxRange(to) from:NSMaxRange(from)] : start;
		ranges = @[ [NSValue valueWithRange:NSMakeRange(start, MAX(start, end) - start)] ];
	}
	[super setSelectedRanges:ranges affinity:affinity stillSelecting:selecting];
	if (!editing) [self updateSuggestion];
}

- (void)deleteBackward:(id)sender {
	NSRange selected = self.selectedRange;
	const Token *token = selected.length || !selected.location ? nullptr : [self tokenAt:selected.location - 1];
	if (token) self.selectedRange = token->range;
	[super deleteBackward:sender];
}

- (void)deleteForward:(id)sender {
	const Token *token = self.selectedRange.length ? nullptr : [self tokenAt:self.selectedRange.location];
	if (token) self.selectedRange = token->range;
	[super deleteForward:sender];
}

- (void)setString:(NSString *)string {
	editing = YES;
	tokens.clear();
	[super setString:string];
	editing = NO;
	[self updateTokens];
}

// References follow their lines through each edit. Undo and redo restore the
// references together with the text.
- (BOOL)isUndoing { return self.undoManager.isUndoing || self.undoManager.isRedoing; }

- (BOOL)shouldChangeTextInRanges:(NSArray<NSValue *> *)ranges replacementStrings:(NSArray<NSString *> *)strings {
	if (![super shouldChangeTextInRanges:ranges replacementStrings:strings]) return NO;
	if (!strings) return YES; // only attributes change
	editing = YES;
	if (self.isUndoing) return YES;
	NSString *text = self.string;
	size_t lines = [self lineOf:text.length] + 1;
	if (origins.size() != lines) {
		origins.resize(lines);
		std::iota(origins.begin(), origins.end(), 0);
	}
	for (NSUInteger i = ranges.count; i-- > 0;) {
		NSUInteger start = ranges[i].rangeValue.location, end = NSMaxRange(ranges[i].rangeValue);
		BOOL fromLineStart = start == 0 || [text characterAtIndex:start - 1] == '\n', toLineEnd = end == text.length || [text characterAtIndex:end] == '\n';
		track_edit(origins, [self lineOf:start], [self lineOf:end], fromLineStart, toLineEnd, [strings[i] componentsSeparatedByString:@"\n"].count - 1);
	}
	return YES;
}

- (void)didChangeText {
	if (!self.isUndoing && origins.size() == (size_t)[self lineOf:self.string.length] + 1) {
		string text = self.string.UTF8String;
		auto moved = moved_references(text, origins);
		for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
			NSRange range = [self rangeOf:it->first in:text];
			NSString *replacement = ns(it->second);
			if ([super shouldChangeTextInRanges:@[ [NSValue valueWithRange:range] ] replacementStrings:@[ replacement ]]) [self.textStorage replaceCharactersInRange:range withString:replacement];
		}
	}
	origins.clear();
	[super didChangeText];
	editing = NO;
	[self updateTokens];
}

// Starting a line with an operator continues from the answer above it.
- (void)insertText:(id)typed replacementRange:(NSRange)range {
	NSUInteger at = self.selectedRange.location;
	if ([typed isKindOfClass:NSString.class] && range.location == NSNotFound && self.selectedRange.length == 0 && !self.hasMarkedText && (at == self.string.length || [self.string characterAtIndex:at] == '\n')) {
		NSUInteger start = [self.string lineRangeForRange:NSMakeRange(at, 0)].location;
		string text = continue_answer([self.string substringWithRange:NSMakeRange(start, at - start)].UTF8String, [self lineOf:at], [typed UTF8String]);
		if (!text.empty()) return [super insertText:ns(text) replacementRange:NSMakeRange(start, at - start)];
	}
	[super insertText:typed replacementRange:range];
}

- (void)insertReference:(NSInteger)line {
	NSUInteger at = self.selectedRange.location;
	unichar previous = at > 0 ? [self.string characterAtIndex:at - 1] : 0;
	BOOL joins = previous == '_' || [NSCharacterSet.alphanumericCharacterSet characterIsMember:previous];
	string text = (joins ? " " : "") + reference_to(self.string.UTF8String, line, [self lineOf:at]);
	[self insertText:ns(text) replacementRange:self.selectedRange];
}

- (void)insertPreviousAnswer:(id)sender {
	std::vector<string> results = engine_results();
	NSInteger line = MIN([self lineOf:self.selectedRange.location], (NSInteger)results.size()) - 1;
	while (line >= 0 && results[line].empty()) line--;
	if (line >= 0) [self insertReference:line];
}

// ---- Results ----

- (BOOL)isOverResults:(NSEvent *)event { return [self convertPoint:event.locationInWindow fromView:nil].x >= NSWidth(self.bounds) - self.resultsWidth; }

// The line whose result is under the pointer, or -1.
- (NSInteger)resultAt:(NSEvent *)event {
	if (![self isOverResults:event]) return -1;
	NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
	std::vector<string> results = engine_results();
	__block NSInteger found = -1;
	[self eachLine:^(size_t line, NSRect rect, BOOL *stop) {
		if (point.y < NSMinY(rect) || point.y >= NSMaxY(rect)) return;
		if (line < results.size() && !results[line].empty()) found = line;
		*stop = YES;
	}];
	return found;
}

- (NSInteger)lineOf:(NSUInteger)character {
	NSString *before = [self.string substringToIndex:character];
	return [before componentsSeparatedByString:@"\n"].count - 1;
}

// NSTextView ignores the mouse outside its text container, where the results are.
- (NSView *)hitTest:(NSPoint)point { return [super hitTest:point] ?: (NSPointInRect(point, self.frame) ? self : nil); }

// Clicking a result refers to it from the current line.
- (void)mouseDown:(NSEvent *)event {
	if (![self isOverResults:event]) return [super mouseDown:event];
	NSInteger line = [self resultAt:event];
	if (line >= 0 && line < [self lineOf:self.selectedRange.location]) [self insertReference:line];
}

- (void)mouseMoved:(NSEvent *)event {
	if (![self isOverResults:event]) return [super mouseMoved:event];
	[([self resultAt:event] >= 0 ? NSCursor.pointingHandCursor : NSCursor.arrowCursor) set];
}

// Right-clicking a result moves to its line first, so Copy Result copies that one.
- (NSMenu *)menuForEvent:(NSEvent *)event {
	if (![self isOverResults:event]) {
		NSMenu *menu = [super menuForEvent:event];
		[menu insertItemWithTitle:@"Copy Result" action:@selector(copyResult:) keyEquivalent:@"" atIndex:0];
		return menu;
	}
	NSInteger clicked = [self resultAt:event];
	if (clicked < 0) return nil;
	NSUInteger at = 0;
	for (NSInteger line = 0; line < clicked; line++) at = NSMaxRange([self.string lineRangeForRange:NSMakeRange(at, 0)]);
	self.selectedRange = NSMakeRange(at, 0);
	NSMenu *menu = [NSMenu new];
	[menu addItemWithTitle:@"Copy Result" action:@selector(copyResult:) keyEquivalent:@""];
	return menu;
}

- (void)copyResult:(id)sender {
	std::vector<string> results = engine_results();
	NSMutableArray *found = [NSMutableArray new];
	for (NSInteger line = [self lineOf:self.selectedRange.location]; line <= [self lineOf:NSMaxRange(self.selectedRange)]; line++)
		if (line < (NSInteger)results.size() && !results[line].empty()) [found addObject:ns(results[line])];
	if (found.count == 0) return NSBeep();
	[NSPasteboard.generalPasteboard clearContents];
	[NSPasteboard.generalPasteboard setString:[found componentsJoinedByString:@"\n"] forType:NSPasteboardTypeString];
}

- (NSRange)rangeForUserCompletion {
	NSUInteger end = self.selectedRange.location, start = end;
	NSMutableCharacterSet *word = [NSCharacterSet.alphanumericCharacterSet mutableCopy];
	[word addCharactersInString:@"_"];
	while (start > 0 && [word characterIsMember:[self.string characterAtIndex:start - 1]]) start--;
	return start == end ? NSMakeRange(NSNotFound, 0) : NSMakeRange(start, end - start);
}

- (NSArray<NSString *> *)completionsForPartialWordRange:(NSRange)range indexOfSelectedItem:(NSInteger *)index {
	NSMutableArray *found = [NSMutableArray new];
	for (const string &name : engine_completions([self.string substringWithRange:range].UTF8String)) [found addObject:ns(name)];
	return found;
}

- (void)insertTab:(id)sender {
	if (!suggestion.empty()) [self insertText:ns(suggestion) replacementRange:self.selectedRange];
	else if (self.rangeForUserCompletion.location == NSNotFound) [super insertTab:sender];
	else [self complete:sender];
}

@end

// ---- Sheets ----

// The parts of Sparkle used here. It is loaded while running, because only
// released copies contain it.
@interface NSObject (Sparkle)
- (instancetype)initWithStartingUpdater:(BOOL)start updaterDelegate:(id)updaterDelegate userDriverDelegate:(id)userDriverDelegate;
- (void)checkForUpdates:(id)sender;
@end

@interface AppDelegate : NSObject <NSApplicationDelegate, NSTextViewDelegate, NSMenuDelegate>
@end

@implementation AppDelegate {
	NSWindow *window;
	SheetView *view;
	NSMenu *sheetsMenu;
	string sheet; // name of the open sheet
	NSTimer *saveTimer;
	id updater;
}

- (void)showName {
	window.title = ns(sheet);
	NSString *path = ns(sheet_path(sheet));
	window.representedURL = [NSFileManager.defaultManager fileExistsAtPath:path] ? [NSURL fileURLWithPath:path] : nil;
}

- (void)save {
	[saveTimer invalidate];
	saveTimer = nil;
	if (sheet_save(sheet, view.string.UTF8String)) [self showName];
	else window.title = [ns(sheet) stringByAppendingString:@" (could not save)"];
}

- (void)openSheet:(const string &)name {
	if (saveTimer) [self save];
	sheet = name;
	string text = sheet_load(name);
	while (!text.empty() && text.back() == '\n') text.pop_back();
	view.string = ns(text);
	[view.undoManager removeAllActions];
	engine_evaluate(text);
	[self showName];
}

- (void)textDidChange:(NSNotification *)notification {
	engine_evaluate(view.string.UTF8String);
	[saveTimer invalidate];
	saveTimer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(save) userInfo:nil repeats:NO];
}

- (void)newSheet:(id)sender {
	[self save];
	[self openSheet:sheet_new_name()];
}

- (void)openSheetItem:(NSMenuItem *)item {
	[self save];
	[self openSheet:item.title.UTF8String];
}

// Native menus select by typing, so the sheet list needs no search field.
- (void)showSheets:(id)sender {
	[self save];
	NSMenu *menu = [NSMenu new];
	menu.delegate = self;
	[menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(GUTTER, 12) inView:window.contentView];
}

- (void)menuNeedsUpdate:(NSMenu *)menu {
	[menu removeAllItems];
	int number = 0;
	for (const string &name : sheet_list()) {
		NSString *key = menu == sheetsMenu && ++number <= 9 ? @(number).stringValue : @"";
		NSMenuItem *item = [menu addItemWithTitle:ns(name) action:@selector(openSheetItem:) keyEquivalent:key];
		item.target = self;
		item.state = name == sheet ? NSControlStateValueOn : NSControlStateValueOff;
	}
}

- (void)renameSheet:(id)sender {
	[self save];
	NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 230, 24)];
	field.stringValue = ns(sheet);
	NSAlert *alert = [NSAlert new];
	alert.messageText = @"Rename Sheet";
	alert.accessoryView = field;
	[alert addButtonWithTitle:@"Rename"];
	[alert addButtonWithTitle:@"Cancel"];
	alert.window.initialFirstResponder = field;
	[alert beginSheetModalForWindow:window completionHandler:^(NSModalResponse response) {
		if (response != NSAlertFirstButtonReturn) return;
		string name = sheet_clean_name(field.stringValue.UTF8String);
		if (name == self->sheet) return;
		if (sheet_rename(self->sheet, name)) {
			self->sheet = name;
			[self showName];
			return;
		}
		NSAlert *taken = [NSAlert new];
		taken.messageText = name.empty() ? @"A sheet needs a name." : [NSString stringWithFormat:@"“%@” already exists.", ns(name)];
		[taken runModal];
	}];
}

- (void)duplicateSheet:(id)sender {
	string copy = sheet_unique_name(sheet + " copy");
	[self save];
	sheet_save(copy, view.string.UTF8String);
	[self openSheet:copy];
}

- (void)trashSheet:(id)sender {
	[self save];
	NSURL *url = [NSURL fileURLWithPath:ns(sheet_path(sheet))];
	NSError *error;
	if ([url checkResourceIsReachableAndReturnError:nil] && ![NSFileManager.defaultManager trashItemAtURL:url resultingItemURL:nil error:&error]) {
		[NSApp presentError:error];
		return;
	}
	std::vector<string> rest = sheet_list();
	[self openSheet:rest.empty() ? sheet_new_name() : rest[0]];
}

- (void)showExample:(id)sender {
	[self save];
	string name = sheet_unique_name("Example");
	sheet_save(name, example_sheet);
	[self openSheet:name];
}

- (void)buildMenus {
	NSMenu *bar = [NSMenu new];
	NSMenu * (^menu)(NSString *) = ^(NSString *title) {
		NSMenu *submenu = [[NSMenu alloc] initWithTitle:title];
		[bar addItemWithTitle:title action:nil keyEquivalent:@""].submenu = submenu;
		return submenu;
	};
	NSMenu *app = menu(@"Reckon");
	[app addItemWithTitle:@"About Reckon" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
	[app addItem:NSMenuItem.separatorItem];
	[app addItemWithTitle:@"Hide Reckon" action:@selector(hide:) keyEquivalent:@"h"];
	[app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
	[app addItem:NSMenuItem.separatorItem];
	[app addItemWithTitle:@"Quit Reckon" action:@selector(terminate:) keyEquivalent:@"q"];

	NSMenu *file = menu(@"File");
	[file addItemWithTitle:@"New Sheet" action:@selector(newSheet:) keyEquivalent:@"n"];
	[file addItemWithTitle:@"Open Sheet…" action:@selector(showSheets:) keyEquivalent:@"o"];
	[file addItem:NSMenuItem.separatorItem];
	[file addItemWithTitle:@"Rename Sheet…" action:@selector(renameSheet:) keyEquivalent:@"r"];
	[file addItemWithTitle:@"Duplicate Sheet" action:@selector(duplicateSheet:) keyEquivalent:@"D"];
	[file addItemWithTitle:@"Move Sheet to Trash" action:@selector(trashSheet:) keyEquivalent:@""];
	[file addItem:NSMenuItem.separatorItem];
	[file addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];

	NSMenu *edit = menu(@"Edit");
	[edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
	[edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
	[edit addItem:NSMenuItem.separatorItem];
	[edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
	[edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
	[edit addItemWithTitle:@"Copy Result" action:@selector(copyResult:) keyEquivalent:@"C"];
	[edit addItemWithTitle:@"Insert Previous Answer" action:@selector(insertPreviousAnswer:) keyEquivalent:@"\\"];
	[edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
	[edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
	[edit addItem:NSMenuItem.separatorItem];
	[edit addItemWithTitle:@"Complete" action:@selector(complete:) keyEquivalent:@""];
	[edit addItemWithTitle:@"Find…" action:@selector(performTextFinderAction:) keyEquivalent:@"f"].tag = NSTextFinderActionShowFindInterface;

	sheetsMenu = menu(@"Sheets");
	sheetsMenu.delegate = self;

	NSMenu *windows = menu(@"Window");
	[windows addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
	[windows addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
	NSApp.windowsMenu = windows;

	NSMenu *help = menu(@"Help");
	[help addItemWithTitle:@"Example Sheet" action:@selector(showExample:) keyEquivalent:@""];
	NSApp.helpMenu = help;
	NSApp.mainMenu = bar;
}

- (void)applicationWillFinishLaunching:(NSNotification *)notification {
	[self buildMenus];
	window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 680, 480) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
	window.releasedWhenClosed = NO;
	window.minSize = NSMakeSize(360, 200);
	window.tabbingMode = NSWindowTabbingModeDisallowed;

	NSScrollView *scroller = [[NSScrollView alloc] initWithFrame:window.contentView.bounds];
	scroller.hasVerticalScroller = YES;
	NSTextStorage *storage = [NSTextStorage new];
	NSLayoutManager *layout = [NSLayoutManager new];
	NSTextContainer *container = [[NSTextContainer alloc] initWithSize:NSMakeSize(100, CGFLOAT_MAX)];
	[storage addLayoutManager:layout];
	[layout addTextContainer:container];
	view = [[SheetView alloc] initWithFrame:scroller.bounds textContainer:container];
	layout.delegate = view;
	container.widthTracksTextView = NO;
	view.autoresizingMask = NSViewWidthSizable;
	view.verticallyResizable = YES;
	view.minSize = NSMakeSize(0, NSHeight(scroller.bounds));
	view.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
	view.textContainerInset = NSMakeSize(0, 12);
	view.font = [NSFont monospacedSystemFontOfSize:15 weight:NSFontWeightRegular];
	NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
	style.lineHeightMultiple = 1.25;
	view.defaultParagraphStyle = style;
	view.typingAttributes = @{NSFontAttributeName : view.font, NSParagraphStyleAttributeName : style, NSForegroundColorAttributeName : NSColor.textColor};
	view.richText = NO;
	view.allowsUndo = YES;
	view.usesFindBar = YES;
	// These would rewrite math: "--" into a dash, quotes (feet and inches) into curly ones.
	view.automaticQuoteSubstitutionEnabled = NO;
	view.automaticDashSubstitutionEnabled = NO;
	view.automaticTextReplacementEnabled = NO;
	view.automaticSpellingCorrectionEnabled = NO;
	view.automaticTextCompletionEnabled = NO;
	view.continuousSpellCheckingEnabled = NO;
	view.delegate = self;
	scroller.documentView = view;
	window.contentView = scroller;
	[window center];
	window.frameAutosaveName = @"Reckon";

	std::vector<string> recent = sheet_list();
	[self openSheet:recent.empty() ? sheet_new_name() : recent[0]];
	view.selectedRange = NSMakeRange(view.string.length, 0);
	[window makeFirstResponder:view];
	[window makeKeyAndOrderFront:nil];
	[NSApp activateIgnoringOtherApps:YES];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification { [self performSelector:@selector(startUpdater) withObject:nil afterDelay:1]; }

// Checks for a new version once a day.
- (void)startUpdater {
	NSBundle *sparkle = [NSBundle bundleWithPath:[NSBundle.mainBundle.privateFrameworksPath stringByAppendingPathComponent:@"Sparkle.framework"]];
	if (![sparkle load]) return;
	updater = [[sparkle classNamed:@"SPUStandardUpdaterController"] alloc];
	updater = [updater initWithStartingUpdater:YES updaterDelegate:nil userDriverDelegate:nil];
	[[NSApp.mainMenu itemAtIndex:0].submenu insertItemWithTitle:@"Check for Updates…" action:@selector(checkForUpdates:) keyEquivalent:@"" atIndex:1].target = updater;
}

- (void)resultsChanged { [view updateTokens]; }

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app { return YES; }
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app { return YES; }

- (void)applicationWillTerminate:(NSNotification *)notification {
	[self save];
	[NSUserDefaults.standardUserDefaults synchronize];
	_exit(0); // the engine thread is still running, so skip static destructors
}

@end

int main(int, char **argv) {
	@autoreleasepool {
		// Apps opened from Finder get no LANG, and libqalculate reads the C locale.
		NSLocale *locale = NSLocale.currentLocale;
		NSString *name = [NSString stringWithFormat:@"%@_%@.UTF-8", locale.languageCode, locale.countryCode];
		if (!setlocale(LC_ALL, name.UTF8String)) setlocale(LC_ALL, "en_US.UTF-8");
		NSString *support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0];
		sheets_init([support stringByAppendingPathComponent:@"Reckon"].UTF8String);

		static AppDelegate *delegate = [AppDelegate new];
		static std::atomic<bool> redraw_queued = false;
		engine_start(argv, [] {
			if (!redraw_queued.exchange(true)) dispatch_async(dispatch_get_main_queue(), ^{
				redraw_queued = false;
				[delegate resultsChanged];
			});
		});
		NSApplication *app = NSApplication.sharedApplication;
		app.activationPolicy = NSApplicationActivationPolicyRegular;
		app.delegate = delegate;
		[app run];
	}
}

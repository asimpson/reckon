# Reckon

A notepad that does math. Type on the left, answers appear on the right, and later lines can use earlier answers. It does what [nascTUI](https://github.com/parnoldx/nascTUI) does, as a native app instead of a TUI.

```
bill = $86.40                 $86.40
tip = 20%                        0.2
(bill + bill * tip) / 3       $34.56
26.2 miles in km       42.1648128 km
```

`core.cpp` holds the calculator, built on [libqalculate](https://github.com/Qalculate/libqalculate), and sheet storage. `linux.cpp` is the GTK 4 app and `macos.mm` is the AppKit app. Both call the core directly.

## Install

With Nix, on NixOS or macOS:

```sh
nix-env -i -f .   # on macOS the app lands in ~/.nix-profile/Applications
```

On NixOS you can instead add `(import /path/to/reckon { inherit pkgs; })` to `environment.systemPackages`.

With Homebrew on macOS:

```sh
brew install libqalculate librsvg libicns pkgconf
make && cp -R Reckon.app /Applications/
```

## Use

- `ans` is the answer above and `ans3` is the answer on line 3. Clicking a result inserts its reference. References are line numbers, so name a value (`rent = 1,850`) if you plan to insert lines above it.
- `//` and `#` start comments. Lines that are not math are left alone.
- `to` or `in` converts: `72 F to C`, `$50 to EUR`, `255 to hex`.
- Tab completes functions, units and your own names.
- Copy Result copies the current line's answer, or every answer in the selection.

| | Linux | macOS |
| --- | --- | --- |
| Copy Result | Ctrl+Shift+C | ⇧⌘C |
| New sheet | Ctrl+N | ⌘N |
| Open sheet | Ctrl+O | ⌘O, or ⌘1 to ⌘9 |
| Rename sheet | F2 | ⌘R |
| Duplicate sheet | Ctrl+Shift+D | ⇧⌘D |

Sheets save themselves as plain text in `~/.local/share/reckon` on Linux and `~/Library/Application Support/Reckon` on macOS. To bring over nascTUI sessions, copy them there and change `.nasc` to `.txt`.

Exchange rates are downloaded when a sheet uses a currency and the saved rates are more than a day old. Nothing else touches the network.

## License

GPL-2.0-or-later, as libqalculate requires.

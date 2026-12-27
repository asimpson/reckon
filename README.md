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

On an Apple silicon Mac with macOS 14 or later, download `reckon-macos-arm64.zip` from [Releases](https://github.com/asimpson/reckon/releases) and move Reckon to Applications.

On NixOS, add a release to `environment.systemPackages`:

```nix
(import (builtins.fetchGit {
  url = "git@github.com:asimpson/reckon.git";
  ref = "refs/tags/v0.1.0";
}) { inherit pkgs; })
```

From a checkout, `nix-env -i -f .` works on both. On macOS the app lands in `~/.nix-profile/Applications`. To build on macOS with Homebrew instead:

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

## Release

Set the version in `Info.plist` (Nix reads it from there too), commit, then push a matching tag:

```sh
git tag v0.1.0 && git push origin v0.1.0
```

GitHub Actions tests both platforms, signs and notarizes the Mac app, and publishes the release. It needs the repository secrets `DEVELOPER_ID_P12`, `DEVELOPER_ID_P12_PASSWORD`, `ASC_KEY_ID`, `ASC_ISSUER_ID`, and `ASC_KEY_P8`. The `.p12` and `.p8` are base64.

## License

GPL-2.0-or-later, as libqalculate requires.

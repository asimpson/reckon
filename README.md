# Reckon

A notepad that does math. Type on the left, answers appear on the right, and later lines can use earlier answers. It does what [nascTUI](https://github.com/parnoldx/nascTUI) does, as a native app instead of a TUI.

<img src="screenshot.png" width="792" alt="Reckon on macOS. A sheet named Weekend in Montreal adds up flights, hotel and food, splits the total three ways and converts it to Canadian dollars, with each answer to the right of its line.">

`core.cpp` holds the calculator, built on [libqalculate](https://github.com/Qalculate/libqalculate), and sheet storage. `linux.cpp` is the GTK 4 app and `macos.mm` is the AppKit app. Both call the core directly.

## Install

On an Apple silicon Mac with macOS 14 or later, download `reckon-macos-arm64.zip` from [Releases](https://github.com/asimpson/reckon/releases) and move Reckon to Applications. It looks for a new version once a day and offers to install it. Reckon > Check for Updates… looks right away.

On NixOS, add this to `configuration.nix`.

```nix
environment.systemPackages = [
  (import (builtins.fetchGit {
    url = "https://github.com/asimpson/reckon.git";
    ref = "refs/tags/v0.1.3";
  }) { inherit pkgs; })
];
```

From a checkout, `nix-env -i -f .` works on both. On macOS the app lands in `~/.nix-profile/Applications`. To build on macOS with Homebrew instead:

```sh
brew install libqalculate librsvg pkgconf
make && cp -R Reckon.app /Applications/
```

Copies you build yourself do not check for updates.

## Use

- Click an answer to use it in the line you are on. It appears as a token that shows the answer and updates when the answer changes. Clicking the answer of `rent = 1,850` inserts `rent`.
- Start a line with `+`, `-`, `*`, `/` or `^` to continue from the answer above.
- A token is stored as `line3`, the answer on line 3, and you can type that too. Tokens keep pointing at the same line when you add or delete lines above it. If you delete or cut that line, its answer stays behind as a plain number, even if you paste the line back elsewhere. A line can only use answers above it.
- `ans` is always the answer above.
- `//` and `#` start comments. Lines that are not math are left alone.
- `to` or `in` converts: `72 F to C`, `$50 to EUR`, `255 to hex`.
- Names from the lines above are suggested as you type: after `foo = 5`, typing `2 + f` shows the rest of `foo` in gray, and Tab accepts it. Tab also completes functions and units.
- Copy Result copies the current line's answer, or every answer in the selection.

| | Linux | macOS |
| --- | --- | --- |
| Copy Result | Ctrl+Shift+C | ⇧⌘C |
| Insert Previous Answer | Ctrl+\\ | ⌘\\ |
| New sheet | Ctrl+N | ⌘N |
| Open sheet | Ctrl+O | ⌘O, or ⌘1 to ⌘9 |
| Rename sheet | F2 | ⌘R |
| Duplicate sheet | Ctrl+Shift+D | ⇧⌘D |

Sheets save themselves as plain text in `~/.local/share/reckon` on Linux and `~/Library/Application Support/Reckon` on macOS. To bring over nascTUI sessions, copy them there and change `.nasc` to `.txt`. Their `ans3` references become `line3`.

Exchange rates are downloaded when a sheet uses a currency and the saved rates are more than a day old. The Mac download also checks GitHub for a new version once a day. Nothing else touches the network.

## Release

Set the version in `Info.plist` (Nix reads it from there too), commit, then push a matching tag:

```sh
git tag v0.1.3 && git push origin v0.1.3
```

GitHub Actions tests both platforms, signs and notarizes the Mac app, and publishes the release. It needs the repository secrets `DEVELOPER_ID_P12`, `DEVELOPER_ID_P12_PASSWORD`, `ASC_KEY_ID`, `ASC_ISSUER_ID`, `ASC_KEY_P8`, and `SPARKLE_PRIVATE_KEY`. The `.p12` and `.p8` are base64. The Sparkle key signs updates and must match `SUPublicEDKey` in `Info.plist`; it is also in the login keychain of the Mac that made it, under the account `reckon`.

## License

GPL-2.0-or-later, as libqalculate requires.

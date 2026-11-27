# Farx VS Code Extension

Syntax highlighting, snippets and editor behavior for `.fx` files.

## Install (local)

```sh
# easiest: copy into your extensions folder
cp -r tools/vscode-extension ~/.vscode/extensions/farx-lang
# then restart VS Code
```

Or from the repository root:

```sh
code --install-extension tools/vscode-extension
```

## Features

- Full TextMate grammar: keywords, types, numbers, comments, and
  **interpolation-aware strings** (`"{name}"` highlights the inner
  expression as code)
- Language configuration: auto-closing brackets/quotes, comment
  toggling, indent-on-brace
- 16 snippets: `main`, `fn`, `class`, `struct`, `match`, `try`, `afn`,
  `for`, and more (type a prefix, press Tab)

## Recommended companion settings

```json
{
  "[farx]": { "editor.tabSize": 2 }
}
```

Format on save with `farx fmt` can be wired up with a task or the
"Run on Save" extension: command `farx fmt ${file}`.

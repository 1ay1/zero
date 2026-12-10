---
title: Configuration
description: Settings, the zero.vibe file, live reload, themes and the prefix key.
section: Guide
order: 88
---

# Configuration

You don't need a config file. Every setting is in ◆ Settings, and applies at once.

## Settings

<kbd>⌃B</kbd> <kbd>o</kbd>, or ◆ Settings in the menu.

- A page per section: General, Look, Tab bar, Mouse & scrolling, Tabs, Notifications. <kbd>⇥</kbd> or a click moves between them.
- Click a choice, or <kbd>←</kbd> <kbd>→</kbd> / <kbd>1</kbd>–<kbd>9</kbd>. It applies and is saved.
- A changed setting is marked ●. ↺ (or <kbd>⌫</kbd>) puts the default back.
- <kbd>/</kbd> finds a setting: "accent pink", "clock on", "theme nord".
- ✎ Edit zero.vibe (<kbd>e</kbd>) opens the file in your `$EDITOR` in a new tab.

## The file

Settings live in `~/.config/zero/zero.vibe` (or `$XDG_CONFIG_HOME/zero/zero.vibe`). The format is [VIBE](https://github.com/1ay1/vibe): named blocks, plain words, no quoting, comments anywhere. zero writes it with every choice explained.

```vibe
general {
  mode inline
  prefix a
}

look {
  # Theme: zero | catppuccin-latte | dracula | gruvbox-dark | nord | ...
  theme gruvbox-dark
  accent teal
  motion on
}

bar {
  position bottom
  clock on
}

mouse {
  owner auto
  wheel terminal
}

tabs {
  start_in here
  tab_pill folder
  shell zsh
  confirm_close busy
}

notify {
  desktop on
}
```

Every key and its choices: [reference](reference.md#settings).

## Live reload

Edit the file anywhere: your editor, another machine's dotfiles. Every running zero applies it the moment you save, and says what changed.

A mistake is named, and the rest still applies:

```
bar.colck: no such setting
look.accent: 'pinkk' isn't one of mauve | blue | ...
```

A file that doesn't parse at all keeps the last good settings and says which line.

## Themes

![⌃B o opens settings; the theme opens a gallery, and zero wears each theme as the selection passes it; tokyo filters, ↵ keeps one](../site/demos/themes.gif)

zero's own theme is Catppuccin Mocha. There are 615 more: Gruvbox, Nord, Dracula, Tokyo Night, Rosé Pine, Solarized, every Catppuccin, light ones too.

Settings → Theme, <kbd>↵</kbd> opens the gallery. Type to filter. As you move through it, zero wears each theme, and a specimen shows a shell session in that scheme's colours. <kbd>↵</kbd> keeps it, <kbd>esc</kbd> puts yours back.

## The prefix key

The default is <kbd>⌃B</kbd>. Choices are `b`, `a`, `g`, `t` and `]`.

```sh
zero --prefix a          # for this attach
ZERO_PREFIX=a zero       # same, from the environment
```

Or set `general.prefix` to make it stick.

---
title: Configuration
seo_title: zero configuration: settings, zero.vibe file and prefix key
description: "Configure zero from the settings menu or the plain-text zero.vibe file: theme, accent, mode, prefix key and tabs. Changes apply live, with no restart."
section: Guide
order: 88
---

# Configuration

You don't need a config file. Every setting is in ◆ Settings, and applies at once.

## Settings

<kbd>⌃A</kbd> <kbd>o</kbd>, or ◆ Settings in the menu.

- A page per section: General, Look, Tab bar, Mouse & scrolling, Tabs, Notifications. <kbd>⇥</kbd> or a click moves between them.
- Click a choice, or <kbd>←</kbd> <kbd>→</kbd> / <kbd>1</kbd>–<kbd>9</kbd>. It applies and is saved.
- A changed setting is marked ●. ↺ (or <kbd>⌫</kbd>) puts the default back.
- <kbd>/</kbd> finds a setting: "accent pink", "position bottom".
- ✎ Edit zero.vibe (<kbd>e</kbd>) opens the file in your `$EDITOR` in a new tab.

## The file

Settings live in `~/.config/zero/zero.vibe` (or `$XDG_CONFIG_HOME/zero/zero.vibe`). The format is [VIBE](https://github.com/1ay1/vibe): named blocks, plain words, no quoting, comments anywhere. zero writes it with every choice explained.

```vibe
general {
  mode inline
  prefix a
}

look {
  accent teal
}

bar {
  position bottom
}

mouse {
  owner auto
  wheel terminal
  live_view off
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

A file that doesn't parse at all keeps the last good settings and says which line. Change a setting in the menu while the file has any mistake in it and your file is kept beside the new one, as `zero.vibe.broken`. If `zero.vibe` is a link into a dotfiles folder, it stays one: zero writes the file it leads to.

## Colours

zero has one look: Catppuccin Mocha. The one colour you pick is the accent (`look.accent`: mauve, blue, teal, green, peach, pink, red, lavender). Older files that still say `theme`, `motion` or `clock` are read without complaint; those keys are ignored.

## The prefix key

The default is <kbd>⌃A</kbd>. Choices are `a`, `b`, `g`, `t` and `]`. Press it twice to send it to the program (in a shell, <kbd>⌃A</kbd> goes to the start of the line).

```sh
zero --prefix b          # for this attach
ZERO_PREFIX=b zero       # same, from the environment
```

Or set `general.prefix` to make it stick.

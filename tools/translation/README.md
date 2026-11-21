# Translation tools

`translation/english.txt` is the translation the game loads: each entry is `@` and a 64-bit FNV-1a hash of an
original string's bytes, then the English. No Japanese text is kept in this repository; these tools read it from your
own copy of the game when you want to work on the translation.

Work in a folder outside the repository:

```
work/
  disc/      SLPM_871.78 and D_SCE.BIN, copied from your disc (the launcher's Setup can show you where they are)
  tools/     the files in this folder
```

1. `python -I tools/extract_strings.py disc strings2.json` finds every string in the executable and the scenario file.
   Copy it to `strings_kept.json`, dropping entries whose text has `{XXX}` (unknown glyph codes); those are data,
   not text.
2. `python -I tools/batches.py` splits them into `batches/NNN.ja.txt` (index, text) with `NNN.map.json` (index to hash).
3. Write English as `batches/NNN.en.txt`: `index<TAB>English`. `|` is a forced line break, `|--|` a new page,
   `{FC xxxx}` keeps an insertion from the original (a name or number), `{X n}` moves to n pixels from the start of
   the line (menu columns), `{PAD n}` is n pixels of spaces (kept at the start of a line too). `{LEAD}` puts back
   what the original has before its first character, which the hash leaves out and the extractor does not show: a
   number or name the game inserts (`{LEAD} points` for a points count, `{LEAD}-Person Room` for a room size, where
   the same string serves both the 2- and 4-person rooms). Check the bytes before a string that starts mid-phrase ("'s level rose"):
   without `{LEAD}` its insertions are lost and every later value on the screen shifts by one.
   `tools/add.py file` merges a file of such lines into the right batches; `tools/todo.py NNN` lists what is left.
4. `python -I tools/fit.py <repo>` wraps the English like the game does and lists text with more lines than the
   original box holds.
5. `python -I tools/merge.py <repo>` writes `translation/english.txt`.

Character codes: bytes F0-FA lead two-byte codes (`((lead << 8 | next) + 0x1100) & 0xFFFF`), 0x200 hiragana,
0x250 katakana, 0x2A0 symbols, 0x300-0x84B kanji (`kanji_rows.txt`). One-byte codes are text too: 00 a space,
01-1A A-Z, 1B-34 a-z, 36-3F 0-9, 40 '.', 45 '/', 46 '=', 47 '+', 48 '-', 4A '%'. FC xx yy inserts something, FD is a
new line, FE a new page, FF the end. The game adds FC 00 3E (a typing pause) between characters at run time; the
hash leaves those out, and leaves out one-byte codes at the start of a string.

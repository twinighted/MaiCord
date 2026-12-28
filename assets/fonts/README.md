# Bundled UI font

Fredoka One is the only bundled font. It is MaiCord's interface font for every text face (body, headings, chat,
code spans and profile names); the code maps the other face names to it. Its glyphs cover Latin text; characters it
lacks (emoji, symbols and other scripts) come from the platform's system fonts through the native fallback.

| File | Family / style | Bytes | License |
| --- | --- | ---: | --- |
| [FredokaOne-Regular.ttf](FredokaOne-Regular.ttf) | Fredoka One / Regular | 43,500 | [OFL-FredokaOne.txt](OFL-FredokaOne.txt) |

The file is unmodified from the Google Fonts repository (the `ofl/fredokaone` directory, from a pinned commit because
the directory is no longer on `main`), with its complete SIL Open Font License 1.1 text. Source URL, retrieval date
and SHA-256 digest are in [sources.json](sources.json).

The build (the `copy` statements of `rules/client.txt`) copies the font and its OFL text into `fonts/` beside the
client. Keep them next to the executable: without them, or in the Android APK, the client uses the platform's
interface font.

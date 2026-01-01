# Inter (font of the Silma OSD text tiles)

Copyright (c) 2016 The Inter Project Authors (https://github.com/rsms/inter). Licensed under the SIL Open Font
License 1.1, text in `OFL.txt` next to this file.

- Font: Inter 4.1 release (Inter-4.1.zip), file `Inter-Regular.ttf`,
  sha256 `40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82`. The font file is not in this tree:
  `tools/osd_mockup.py` reads it from `$SILMA_INTER_TTF` (or the workspace copy) and refuses a file with another hash.
- Derived Font Software in this tree: `spec/osd/font_inter_metrics.tsv` (advances and ink boxes in font units),
  `spec/osd/tiles_*.txt` (glyph strips rendered with FreeType and cut into 2-bit cell tiles), `spec/osd/glyphs_*.txt`
  (the single letters of those strips), `spec/osd/letters_inter.txt` (single letters at every text size, for panels
  without drawn pages) and the same tiles and letters in the firmware image. They carry the copyright line above and are distributed under OFL-1.1 together with
  `OFL.txt`; no Reserved Font Name is used, and the tiles are not sold by themselves.
- Redistribution (OFL condition 2): every release package or image set that carries the OSD tiles ships
  `third_party/inter/OFL.txt` next to the flash files. Checked by `tests/host/test_osd_design.py` (this file, the
  licence text and the tile file header name it); tools/pack.py copies it as `OFL.txt` next to the flash files of
  every image with a code bank 2 or bank 3 (the OSD data banks) and lists it under `licences` in manifest.json.
- How a panel profile gets its tiles: `tools/osd_mockup.py tiles PROFILE A spec/osd/tiles_PROFILE_A.txt` and
  `tools/osd_mockup.py glyphs PROFILE A spec/osd/glyphs_PROFILE_A.txt` (host step,
  FreeType venv), committed per profile; spec/osd/STYLE.md "Font". A panel without a profile takes its letters from
  `spec/osd/letters_inter.txt` (`tools/osd_mockup.py letters spec/osd/letters_inter.txt`).

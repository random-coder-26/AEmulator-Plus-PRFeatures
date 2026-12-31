# Low-space imports

Importing firmware used to unpack the picked archive into the app's cache first, so that a 7z or rar could be planned and imported
from plain files. With too little free space the import stopped with "Not enough space to unpack firmware". The importer now takes
a compact path on its own when the roomy one does not fit; the roomy one is unchanged and stays the default.

| Input | Roomy path (enough space) | Compact path (not enough) |
|---|---|---|
| 7z, rar (native reader) | every file unpacked to a temp folder, then planned and imported | entries are read from the archive when the import reaches them: only what the import keeps is written, once (`LazyArchive`) |
| split archive (`.001`, `.002` ...) | volumes joined into one temp file | volumes read in place as one file (`VolumeChannel`) |
| tar inside a zip, deflated | inflated once to a temp file | streamed from the zip: when the tar itself does not fit, or (checked after inflating, before importing) when its images would not fit next to it; the copy is then removed (`TarSpace`) |

"Enough space" for a 7z or rar is the size of all its files plus 64 MB, and at most 16 GB (the check that was always there); for a
split archive the size of all volumes plus 256 MB.

What the compact path costs:

- A solid archive can only be decoded forward. The import reads in archive order, so that is one pass. The planning step (choosing
  between `system_a.img` and `system_b.img`, recognising an image by its content) looks at members in any order and decodes the
  archive again from its start each time it has to go back. Archives with nothing to choose between are not looked into.
- A member that must be a file to be read (an image the planner inspects) is copied to a temp file for the look and deleted again.
- Staged partition images still go to disk: the import needs them as files. If even those do not fit, the import stops with the same
  "not enough space" message as before.
- Not covered, still needing room: a RAR that only junrar can read, the Android-x86 ISO's SquashFS, GPT / MBR disk dumps, and
  the other importers that copy into the cache (CSC, OEM, partition and boot imports, OTA).

The log says which path was taken ("entries are read from the archive as the import reaches them (slower)", "they are read in place").

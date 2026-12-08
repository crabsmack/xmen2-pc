# rcheevos (vendored)

[rcheevos](https://github.com/RetroAchievements/rcheevos) v12.5.0, MIT (LICENSE), for the port's
RetroAchievements support (`platform/native/achievements.cpp`, docs/NOTES.md "Achievements").

Taken unmodified from the release tarball (GitHub `RetroAchievements/rcheevos/tarball/v12.5.0`,
SHA-256 `ce1cdd2770c12a2b337b000e1f99bb7e133f08ceaf8e3f3a7bc9a70481b7f652`), with the parts the port
doesn't build left out: the RAIntegration and libretro glue, rhash's disc, zip and encrypted-file
hashing (the port hashes its one cartridge with `src/rhash/md5.c`), the validator, tests and the
Visual Studio visualizers.

To update: unpack the new release over these directories, delete the same parts, rebuild, and run
`uv run tools/achievecheck.py`.

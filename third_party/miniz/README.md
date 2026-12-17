# miniz (inflate only)

`miniz_tinfl.c`, `miniz_tinfl.h`, `miniz_common.h` and `LICENSE` (MIT) from
https://github.com/richgel999/miniz at tag 3.0.2, unchanged. `miniz.h` and `miniz_export.h` are small shims so the
inflate part builds on its own. Used by `src/unzip.c` (streaming inflate of map zips).

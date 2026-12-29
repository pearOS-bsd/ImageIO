# Upstream code in this folder

| Folder | Project | Version | From | sha256 of the archive | Licence | Changes |
|---|---|---|---|---|---|---|
| `libde265/` | libde265, the HEVC decoder (only its `libde265/` directory, `COPYING`, `AUTHORS`) | 1.0.15 | https://github.com/strukturag/libde265/releases/download/v1.0.15/libde265-1.0.15.tar.gz | 00251986c29d34d3af7117ed05874950c875dd9292d016be29d3b3762666511d | LGPL-3.0-or-later (`libde265/COPYING`) | none |

It is built by `build.sh` into a library of its own, `ImageIO.framework/Versions/A/Resources/libde265.dylib`, so that it
can be replaced by another build of it.

# Dependency notices omitted from crate archives

The release script normally copies notices from the Cargo package itself.
These copies cover pinned packages that declare a license but omit their
repository-level notice. They allow release builds to collect notices offline.

- `objc2-legacy/LICENSE.txt` is the unchanged MIT notice from
  [objc2](https://github.com/madsmtm/objc2/blob/4fc083f1c6d6784577e38b0ee8dbd344481e2fd2/LICENSE.txt).
  It is identical at the other legacy revisions listed in the release script.
- `objc2-workspace/LICENSE.md` is the unchanged licensing statement from
  [objc2](https://github.com/madsmtm/objc2/blob/b4167b582b2f75f9a1be75495c41b765344fd03c/LICENSE.md).
  It is identical at the newer revisions listed in the release script. The
  MIT option is used for the dependencies licensed under Zlib OR Apache-2.0
  OR MIT. `LICENSE-MIT.txt` preserves the earlier upstream MIT grant and
  copyright notice, including for the portions of the newer code that
  remain under that license.
- `clipboard-win/LICENSE` is the unchanged Boost Software License from
  [clipboard-win](https://github.com/DoumanAsh/clipboard-win/blob/a71229f8eab05000491982a0e6b4b3e66b3e0c6c/LICENSE).
- `dispatch/LICENSE-MIT.txt` is the standard MIT license text from the
  [SPDX License List](https://spdx.org/licenses/MIT.html). The pinned
  [dispatch Cargo.toml](https://github.com/SSheldon/rust-dispatch/blob/82d6c7a5b75dc0c71c3f46f87bb6c16a476f7748/Cargo.toml)
  declares MIT and credits Steven Sheldon. Its crate archive and pinned
  source tree contain no separate license or copyright notice, so the
  standard grant is provided alongside the package's declared authorship.
- `cantarell/OFL.txt` is the SIL Open Font License 1.1 notice for
  `Cantarell-Regular.ttf` (version 0.05), which `sctk-adwaita` embeds via
  `include_bytes!` when its `ab_glyph` feature is enabled on Linux. The
  copyright lines come from the embedded font's `name` table, and the
  release script verifies the font's SHA-256 against the pinned crate.

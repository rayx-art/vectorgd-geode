# v1.7.0
- Updated for **Geometry Dash 2.2091** and **Geode v6.1.0** (**Win64**, **Android64**, **Android32**).
- Migrated account authentication to **Argon v2** (`dankmeme.argon` Geode dependency).
- Note: Players on **GD 2.2081 (Geode v5)** remain supported via **v1.6.0**.

# v1.6.0
- Added multi-platform build support (**Win64**, **Android64**, and **Android32**) packaged into a unified `.geode` archive.
- Added full Geode Index metadata (`about.md`, `changelog.md`, `LICENSE`, `links`, `issues`, and `tags` in `mod.json`).
- Cleaned up unused helper functions for warning-free Clang/Android NDK builds and bumped internal User-Agent & UI version badge to `v1.6`.

# v1.5.1
- Fixed horizontal glass rim seam in card background textures (`panel_card_*`).
- Switched card subtitles and metadata to crisp outlined `bigFont.fnt` with automatic width fitting.

# v1.5.0
- Complete 4x UHD dark glassmorphic gradient HUD overhaul with 28 bespoke RGBA sprites.
- Added custom VECTOR.GD logo mark icon and centered status pill without visual artifacts.

# v1.4.0
- Added in-level `+XX pts` overlay badge on `LevelInfoLayer` for Demons and tracked Challenge List levels.
- Added automatic Challenge List live tracking for `CHALLENGER` profiles.

# v1.2.0
- Added dark-glass UI with **Challenges** and **Account & Sync** tabs.
- Added in-game Demon Roulette **Skip**, **New Run**, and **Tier** preset selector, plus 1-click Daily Demon launching.

# v1.0.0
- Initial release with Argon account verification, legacy save sync, and live demon attempt/death tracking.

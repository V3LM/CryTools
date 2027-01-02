# Changelog

## [1.6.0] — Experimental

- GRP `.cga` references can select an existing Skeletal Mesh by asset path or unique name.
- GRP imports apply bone snapshots from a sibling `.poses.xml` by object GUID and save the pose as a stopped animation sequence.
- A CryEngine 1.40 Sandbox source adapter writes the pose snapshot with Save Selection.

## [1.5.0] - 2027-01-01

- GRP actors go into top-level World Outliner folders named after their source layers. Actors without a layer go into **Other**.
- VEG actors go into their source category under **Vegetation**. Actors without a category go directly into **Vegetation**.
- Placement follows 1.4.0. GRP retains the original layout and VEG fits the measured Landscape.
- Win64 builds for Unreal Engine 5.6.1 and 5.9.0.

## [1.4.0] - 2027-01-01

### Fixed

- Landscape fitting preserves the original GRP distances between mesh pivots so connected pieces keep their spacing. The CryEngine 1024 and 2048 presets keep their 2048 m and 4096 m spans respectively. VEG continues to fit the full measured Unreal Landscape.

### Added

- World Outliner folders **StaticMesh** for GRP, **Vegetation** for VEG, and **Vegetation/Grass** for VEG mesh names containing `grass`.
- Import instructions for moving GRP structures as a group and fitting VEG automatically.
- Win64 builds for Unreal Engine 5.6.1 and 5.9.0.

## [1.3.0] - 2026-12-30

### Added

- GRP and VEG placement calibration with **1024 (2160)** and **2048 (4320)** presets and manual XY adjustments.
- Configurable smoothing radius and reversible smoothing for landscapes with Edit Layers.
- Win64 editor packages for Unreal Engine 5.6.1 and 5.9.0.

### Fixed

- GRP resolves parent transforms even when a parent has no mesh or appears later in the file.
- Placement uses the selected Landscape's world bounds and asks before using legacy offsets on an uncalibrated Landscape.
- Smoothing refreshes pending Edit Layers and reuses the top CryTools smoothing layer, including layers with numeric suffixes from earlier builds.

## [1.2.0] - 2026-12-29

### Added

- Separate Import, Static Meshes, Foliage, and Landscape categories in the dockable editor panel.
- Conversion from selected static-mesh foliage instances to individual Static Mesh Actors.
- Optional use of a saved Foliage Type for conversion, including in World Partition maps.
- A Win64 packaging script and a build for Unreal Engine 5.6.1.

### Fixed

- Conversion to foliage preserves source actors when instance creation fails.
- The converter reuses existing local foliage types in non-partitioned levels.

## [1.1.0] - 2026-04-05

### Added
- Plugin panel window with import/export sections.
- Configurable `Asset Search Root` for mesh discovery.
- JSON export of selected actors.
- Scale import from GRP (`Scale` attribute).

### Changed
- Mesh lookup now prioritizes normalized full prefab path.
- Added robust name/path normalization for matching.
- Rotation conversion moved to matrix/quaternion workflow.

### Fixed
- Wrong mesh spawned when names collide in different folders.
- Multiple import misses caused by dot/dash naming differences.



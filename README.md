# CryTools

CryTools is a single Unreal Engine 5 editor plugin for CryEngine scene rebuilding and level utility workflows.

## What Is Included

- GRP placement import
- VEG placement import
- embedded CryEngine EntityLibrary prototype-to-model database for GRP `PrototypeEntity` objects
- object edit helpers
- foliage conversion helpers
- landscape smoothing tools

You only need one plugin installed:

- `Plugins/CryTools`

There is no separate plugin required for importer UI.

## Installation

1. Download the [Win64 ZIP for your engine version](https://github.com/V3LM/CryTools/releases/latest). CryTools 1.5.0 provides builds for **UE 5.6.1** and **UE 5.9.0**.
2. Close Unreal Editor and extract the top-level `CryTools` folder into your project's `Plugins` directory. When updating, replace the previous plugin folder so the binaries and source files come from the same build. The descriptor should be at `Plugins/CryTools/CryTools.uplugin`.
3. Open the project's `.uproject`. In **Edit → Plugins**, enable **CryTools** if needed and restart the editor when prompted.
4. Choose **Tools → Open CryTools**.

The release ZIP includes the Win64 editor DLL. For a source installation, generate the project's Visual Studio files and build its editor target in **Development Editor | Win64** with the matching Unreal installation.

## Usage

### Import

1. In **Import**, set **Asset Search Root** to the folder containing your Unreal Static Mesh assets, for example `/Game/Objects`. Keep asset names close to the original `.cgf`, `.cga`, or `.bld` filenames so CryTools can match them.
2. Select the Landscape in the World Outliner. Load all its components if the level uses World Partition.
3. In **Placement Calibration**, choose **1024 (2160)** for a 1024-sample CryEngine heightmap with a 2 m unit size, or **2048 (4320)** for 2048 samples with the same unit size. These presets enter source widths of 2048 m and 4096 m respectively. For another unit size or a rectangular map, fill in **Cry Terrain X (m)** and **Cry Terrain Y (m)** with the original dimensions.
4. Click **Fit to Selected Landscape** to use the selected Landscape for both imports.
5. Click **Import GRP (.grp)** to load static geometry. The World Outliner creates a top-level folder for each GRP layer that has imported actors. Actors with no layer go into **Other**. If you stretched the heightmap to fill the Landscape, use a matching terrain landmark to align the imported geometry. Select all imported actors to move the whole layout, or select the parts of a structure and move them together to preserve its joints.
6. Click **Import VEG (.veg)** to load vegetation into **Vegetation**. Each VEG category becomes an Outliner subfolder, for example **Vegetation/trees** or **Vegetation/bushes**. Actors with no category go directly into **Vegetation**. When the heightmap fills the Landscape, the full-width VEG fit takes care of the XY alignment automatically.

With a 2 m CryEngine unit size, a 1024-sample map spans **2048 m** and a 2048-sample map spans **4096 m**. At 1 m spacing, Unreal Landscapes with 2160 or 4320 vertices span **2159 m** or **4319 m**. Stretching the 2048 m GRP layout to 2159 m would put its pivots about **5.4%** farther apart and open gaps between adjoining meshes. CryTools centers GRP at its original width and preserves the spacing of its pieces. On a stretched heightmap, this is why you may need to reposition GRP structures.

To keep the original terrain scale on a new 2160-vertex Landscape, place the 2048 m heightmap footprint in a **2049 × 2049** vertex area at 1 m spacing. Fill the remaining rows and columns with border data. This leaves 55 vertices on one side and 56 on the other for each axis. Apply the same bounds to any paint masks. For a padded heightmap, use manual VEG calibration if you want vegetation confined to the original footprint. The automatic VEG fit covers the full Landscape, including the border.

The fit applies to XY. For a custom source, multiply the heightmap size by the original CryEngine unit size. Check a known point if the Landscape uses a custom elevation range or vertical offset.

For manual alignment, use **Position Scale X/Y** to change spacing and **Extra X/Y Offset (cm)** to shift positions. Editing either switches the level to manual calibration. **Reset Placement Calibration** clears the fit and manual values. CryTools asks before using the legacy offset on an uncalibrated Landscape.

### GRP Entity Import

GRP import supports several CryEngine object sources:

- `Brush` objects using the `Prefab` attribute.
- Entity objects with direct model fields such as `objModel`, `fileModel`, `object_Model`, `fileGunModel`, `fileObject`, and related model attributes.
- `PrototypeEntity` objects that only store a `Prototype` GUID and scene instance `Name`.

For a `.cga` model reference, CryTools first looks for an existing **Skeletal Mesh** with the same asset path or a unique matching name under **Asset Search Root**. The actor uses the GRP object's transform and layer. If no Skeletal Mesh matches, CryTools uses the standard Static Mesh lookup. CryTools 1.6 can also apply a bone snapshot to a matched actor during this same import.

For `PrototypeEntity`, CryTools uses an embedded database generated from Far Cry `Editor/EntityLibrary` XML files. The database maps:

- `Prototype Id -> Cry model path`
- `Entity Name -> Cry model path`

Example:

- GRP instance: `Name="Cafeteria.food_pizza0"`
- Entity prototype name: `Cafeteria.food_pizza`
- Embedded model path: `Objects\Indoor\props\Cafeteria\plate_pizza1.cgf`

The numeric suffix at the end of a GRP object name is treated as an outliner/instance number. If GUID lookup fails, CryTools removes that suffix and tries the base entity name.

The embedded database is stored in:

- `Source/CryImporter/Private/CryEntityPrototypeModels.inl`

The plugin does not require the original Far Cry Editor XML files at runtime for these built-in mappings. If the original `Editor/EntityLibrary` folder is present, CryTools can also read it as an extra/fallback source.

If a map was built with custom Far Cry Editor entity prototypes, those custom mappings must be added manually. Add the custom entity `Name`, `Prototype Id`, and Cry model path to the embedded table, or provide the original custom `Editor/EntityLibrary/*.xml` files where CryTools can read them as a fallback source.

### CGA skeletal placement and poses in CryTools 1.6

#### Example Unreal asset

Import a rigged mesh as **Skeletal Mesh** in the Unreal Content Browser. For a GRP reference to `Objects/Props/PracticeArm.cga`, an example matching asset is `/Game/Objects/Props/PracticeArm`. Set **Asset Search Root** to `/Game/Objects`. The matching name is `PracticeArm`. The Unreal asset uses its own Skeleton with bones named `root` and `hinge`, matching the source CGA nodes. Keep the asset in its normal reference pose at import time so CryTools can apply the captured change to that reference.

#### Capture and import

1. In a working copy of the CryEngine 1.40 source tree, run `python Tools/CryEngine1/apply_pose_export.py <path-to-SourceCode> --check`. Use the path to the script from the CryTools package or source checkout. Run the same command without `--check`, then rebuild Sandbox using the toolchain required by the legacy Editor project.
2. Open your scene in that Sandbox build. Once the intended pose is visible, select the objects and use the normal **Save Selection** command. Sandbox writes `Scene.grp` and `Scene.poses.xml` next to each other. The snapshot contains the evaluated model-space transforms of CGA nodes in slot 0 and the corresponding reference transforms.
3. Copy both files into the same directory. In Unreal, choose **Import GRP (.grp)** and select `Scene.grp`. The importer automatically loads the matching `Scene.poses.xml` and applies each capture to the actor with the same GRP `Id`. Two instances of `PracticeArm` can have different snapshots.
4. Save the level and its generated pose sequences. CryTools puts them under the configured **Import Save Root**, in **Poses**. It creates a short sequence whose frames hold the same pose and leaves playback stopped. A separate source animation clip is optional.

#### Troubleshooting

- If the actor uses the reference pose, check the **applied poses** count in the Unreal Output Log, then check the two file names and the object's `Id` in both files. Older GRP exports need a new snapshot from the source scene to apply the scene pose.
- If several Skeletal Mesh assets have the same short name, use the matching folder path so CryTools can select the right one. A `.cga` without a Skeletal Mesh match can still use its existing Static Mesh asset.
- Bone tracks match by name on the Unreal asset and its Skeleton. A renamed or missing joint keeps its normal reference transform relative to its parent. The imported mesh must face the same model axes used by the normal CryTools placement pipeline. A rig with a different hierarchy or orientation needs retargeting before the result can match.
- If Sandbox writes an empty pose file, make sure the selected CGA is attached to a live editor entity in character slot 0 and that its pose is visible. A static brush has no evaluated skeleton to export.

### Static Meshes

Select actors in the viewport or World Outliner, then open **Static Meshes**.

- Click **Snap to Landscape** to move selected actors vertically so their pivots sit on the Landscape.
- Click **Export Selected Actors to JSON…** and choose a destination to save the selection and its transforms.

### Foliage

1. To convert actors to foliage, select them in the viewport or World Outliner. In **Foliage**, choose a saved **Foliage Type** to share collision and culling settings across levels, then click **Convert Static Mesh Actors to Foliage**. With a type selected, CryTools converts actors that use its mesh. World Partition requires a saved type. Non-partitioned levels can also use a local type.
2. To convert instances back, enter Foliage Mode (`Shift+3`) and pick static-mesh foliage instances with **Select** or **Lasso**. Click **Convert Foliage to Static Mesh Actors** to restore one actor per instance with its world transform and material overrides.

Both conversions support Undo. Each level stores its instance placements when it shares a Foliage Type.

### Landscape

1. Select one Landscape in the World Outliner. Load all its components and unlock its levels.
2. Open **Landscape**. Set **Smooth Strength** to control how far heights move per pass and **Smooth Radius (samples)** to control how many neighbouring samples contribute.
3. Keep **Preserve Average Height** enabled to keep overall elevation close to its starting value. **Preserve Shape (Bilateral)** keeps sharp height changes. Turn it off to smooth more strongly across steps and edges.
4. Click **Smooth Landscape**. CryTools refreshes Edit Layers automatically and uses a **CryTools Smooth** layer. Subsequent passes update the top smoothing layer, including older numbered layers such as `CryTools Smooth6`.
5. Use **Undo** to revert the last pass or hide the smoothing layers to see the terrain underneath. On a Landscape without Edit Layers, the button edits the heightmap directly.

Creating a smoothing layer takes one free slot. A visible, unlocked, additive smoothing layer at the top of the stack can be updated at the layer limit. Keep its height alpha at 1 and its brush list empty.

### Building version-specific Win64 packages

Run the following from the plugin root with a matching MSVC toolchain for each editor:

```powershell
./Scripts/Build-Win64.ps1 -EngineRoot @('C:\Program Files\Epic Games\UE_5.6', 'C:\Program Files\Epic Games\UE_5.9')
```

The script accepts UE 5.5 through 5.9. Each build uses the specified installation's AutomationTool, writes a separate folder under `../CryToolsPackages`, and checks the engine metadata and Win64 editor DLL. Build and validate other engine versions against your own installation.

## Current Placement Transform Setup

- GRP and VEG both use the CryEngine-to-Unreal axis conversion and a +90° yaw.
- GRP resolves local transforms through the `Parent` / `Id` hierarchy, including parents without meshes and parents listed later in the file.
- **Fit to Selected Landscape** centers the original GRP footprint and fits VEG to the Landscape bounds. Legacy placement uses X = −1386 cm and Y = −566 cm. Both retain the existing Z offset of −12848 cm.

## Important Notes

- `.grp` / `.veg` import uses existing Unreal static meshes. It does not rebuild Cry source meshes during placement import.
- GRP entity/prototype import resolves Cry model paths to existing Unreal static meshes under **Asset Search Root**. If a mapped `.cgf` has not been imported to Unreal, that object will be skipped and reported in Output Log.
- On a stretched heightmap, structures at different points can need different XY shifts to match their terrain landmarks. Move each structure together to preserve its joints.

## Known Limitations

- Placement accuracy is project-specific and sensitive to source data assumptions and world setup.
- GRP/VEG are not guaranteed 100% identical to original CryEngine placement in all cases.
- Some CryEngine entities are gameplay helpers, triggers, AI markers, particles, or logic objects and may not have a static mesh model. These are intentionally skipped by placement import.
- Character, weapon, vehicle, physics, and animation behavior is not recreated. The importer places available static mesh representations only.

## License

MIT (see `LICENSE`).

# Better Pose Blender Bridge

> [简体中文](../../user-guide/better-pose-blender.md) · **English**

Better Pose includes an optional Blender bridge so you can fine-tune character poses, facial expressions, and cameras in Blender—either synced live into the game or exported as standalone motion files.

- **Skeleton & keyframe data only**: No character model or PMX import is required, and your original VMD files are never modified.
- **Verified Blender versions**: **3.5.1** and **4.2.14 LTS**.

---

## Prerequisites

1. Install Blender (3.5.1 or 4.2.14 LTS recommended).
2. Launch the game, enter a character scene, and make sure the **Better Pose** plugin is enabled.

---

## Install and connect

1. In Blender, open **Preferences → Add-ons**, choose **Install from Disk**, and select `tools/blender/better_pose_bridge`.
2. Enable **BetterPose Blender Bridge**.
3. Press `N` in the 3D Viewport to open the side panel, switch to the **BetterPose** tab, and click **Connect to Game** (连接游戏).

> The bridge only listens locally on `127.0.0.1:18923`. Stopping or hot-reloading Better Pose automatically closes the connection and restores your character's pose.

---

## Live sync: poses and camera

### Syncing poses

1. Once connected, check **Live sync to game** (实时同步到游戏).
2. Scrub the timeline or adjust bones in Blender—the current frame's bone rotations and root motion update your character in game in real time.
3. Uncheck the option or click **Disconnect & restore game** (断开并恢复游戏) when you are done to release pose control.

### Syncing the camera and layered edits

When you connect, the bridge records the full camera track as a baseline and automatically enables **Sync final Blender camera to game** (将 Blender 最终镜头同步到游戏):

- **No edits = unchanged camera**: Until you actually modify frames, the game's original camera track plays untouched. Unchecking the toggle immediately restores the original camera.
- **Base layer vs. correction layer**:
  - The motion panel lets you switch between **Edit original motion** (编辑原动作) and **Edit correction layer** (编辑修正动作). Facial expression keyframes always go to the base motion layer.
  - The camera panel similarly offers **Edit original camera** (编辑原镜头) and **Edit correction** (编辑修正), plus **View original camera** / **View correction** to inspect each layer in the Action Editor.
  - Your original motion and camera stay intact underneath; the correction layer only affects frames where you add correction keyframes.
- **Want a fix to last only a few frames?** Jump to the frame where it should return to normal:
  - For poses: click **Reset selected bones** (恢复选中关节状态), then **Keyframe selected bones** (给选中关节打关键帧).
  - For the camera: click **Reset lower camera** (恢复下层镜头), then **Keyframe camera** (镜头打关键帧).

---

## Offline editing with `.bpmotion`

If you prefer to edit offline and play motions without keeping Blender open:

1. **Export from the game**: On Better Pose's Keyframe tab, click **Export Blender .bpmotion**.
2. **Edit in Blender**: In the **BetterPose** panel, click **Import .bpmotion**, make your edits, and click **Export .bpmotion**.
3. **Load back into the game**: Click **Import Blender motion as MMD** (or pick the `.bpmotion` file directly from **Load motion** on the **MMD** tab).

Once imported, it appears on the **MMD** tab as a regular Better Pose motion—**Blender does not need to stay open**, and you get full playback, pause, scrubbing, looping, physics, and unload controls.

### What `.bpmotion` carries

- A **30 FPS** timeline that bundles bone motion, facial expressions, and the camera track together.
- Game bone names, hierarchy, root motion scale, and per-frame foot/spine offsets so Blender's preview matches in-game playback without floating feet.
- Camera data loads into a separate camera track, controlled as usual by Better Pose's **Drive camera** toggle.
- To capture any frame of a playing MMD motion as a static pose, click **Save current pose** in the Pose Library. Applying that entry later automatically unloads the active MMD motion and switches to the saved pose.

---

## FAQ and tips

- **Why doesn't the camera FOV zoom in or shift unexpectedly?** `.bpmotion` stores MMD's vertical FOV, and the Blender addon converts it automatically during editing and export so horizontal and vertical FOV are never mixed up.
- **Will long motions stall while pulling from the game?** No—motions are fetched in contiguous batches and written at the motion's native frame rate rather than round-tripping frame by frame.
- **Local-only networking**: The live bridge binds only to `127.0.0.1:18923` and shuts down cleanly whenever Better Pose stops or reloads.

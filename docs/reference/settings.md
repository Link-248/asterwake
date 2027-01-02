# Settings

Made by `tools/settings_table.py` from `settings/Setting.java`, where each setting is defined once. Change that file, not this one.

A value is kept under its key, and a game's own value under `key@title ID`. The last column names the line a game is started with.

## Picture

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Resolution | The game's window size: "original" or width x height. A game's own default can differ (Prefs.defaultWindow) | Settings, the game | 1920x1080 | `window` | `DM_WINDOW_SIZE` |
| Resolution | The Resolution preset of a game that has them, or "advanced" | the game | empty | `res_preset` |  |
| 3D scene | The size of the 3D scene, by the name of the game's row; empty: the game's own | the game | empty | `scene_res` |  |
| (no row) | The scene's size in percent of the output, for a game with its own render settings; -1: its own | the game | -1 | `render_pct` |  |
| (no row) | The graphics quality of a game with its own render settings: 1 quality, 0 performance, -1 its own | the game | -1 | `gfx_quality` |  |
| TV or handheld | Docked (1) or handheld (0); -1: what the resolution gives. For a game without a profile the same value holds Sharp (1) or Fast (2) | the game | -1 | `op_mode` | `DM_OPMODE` |
| Hold full resolution | The game's own dynamic resolution does not shrink its 3D scene: 1 on, 0 off, -1 automatic | the game | -1 | `scene_hold` | `DM_SCENE_HOLD` |
| Dynamic resolution | The lowest size dynamic resolution may use, an index of Prefs.DRS | Settings, the game | 5 | `drs2` | `DM_DRS` |
| Game image | How a picture is enlarged, an index of GameUpscaler.MODES | Settings, the game | 4 | `ndsr_choice2` | `DM_VK_NDSR` |
| FSR sharpness | The upscaler's sharpness in stops, 0 the strongest, below 0 none | Settings, the game | 0.25 | `ndsr_sharp` | `DM_VK_NDSR_SHARP` |
| Vivid colours | The picture is shown in the screen's wide colour range, which makes its colours stronger | Settings, the game | off | `vivid` | `DM_VK_VIVID` |
| Game image (DLSS) | The upscaler of a game with DLSS, an index of DlssTune's modes | the game | 3 | `dlss_mode` | `DM_VK_DLSS` |
| Motion clarity | How much a moving picture is kept sharp in a game with DLSS | the game | 2 | `gsr2_clarity` | `DM_VK_GSR2_CLARITY` |
| (no row) | The sharpness of the upscaler of a game with DLSS | the game | 3 | `dlss_sharp` | `DM_VK_DLSS_SHARP` |
| Final screen scaling | How the finished picture is enlarged to the screen; -1: as the upscaler says | the game | -1 | `screen_scale` | `DM_VK_PRESENT_SCALE` |
| Fit to screen | The picture fills the screen instead of keeping its shape | the game | off | `stretch` | `DM_VK_STRETCH` |
| (no row) | The picture's share of its size on the screen, in percent | the game | 100 | `picture_size` | `DM_VK_PICTURE_SIZE` |
| Wide screen | The picture's shape in a game whose profile offers others, such as "4:3"; none: 16:9 | the game | none | `aspect` | `DM_VK_PICTURE_ASPECT` |

## Speed

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Frame rate | Frames a second: -1 not set, 0 the game's own | Settings, the game | -1 | `fps_cap` | `DM_FPS_TARGET` |
| Frame clock (1.2.1) | Lets FPSLocker's patches for this game apply | the game | off | `fps_locker` | `DM_FPSLOCKER` |
| Hold 60 fps | One step of the game's world a frame always: a long frame plays a little slower instead of dropping to 30 fps | the game | off | `hold60` | `DM_FPS_HOLD60` |
| Full game speed | The game keeps its speed when the frame rate falls | the game | on | `decouple` | `DM_FPS_DECOUPLE` |
| Keep the chip awake | The graphics chip keeps its clock in menus, so it is up when play goes on; the phone runs warmer | the game | off | `vk_adpf_span_any` | `DM_VK_ADPF_SPAN_ANY` |
| Graphics driver | The GPU driver: an installed driver's folder, empty for the phone's own. Without a choice, the one that suits the phone | Settings, the game | none | `gpu_driver` | `DM_VK_DRIVER` |
| Skip graphics waits | The game does not wait for the graphics chip's counts | the game | off | `skip_query_waits` |  |
| Fast cores | The app places the busiest threads on the fast cores | Settings, the game | off | `pin_threads` |  |

## The game's own options

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Full vegetation | All grass and foliage, in a game whose profile can leave some out | the game | on | `full_vegetation` | `DM_VK_VEGETATION` |
| Skip hidden layers | Leaves out layers that later ones cover, in a game whose profile names them | the game | off | `vk_skip_layers` | `DM_VK_SKIP_FS` |
| Game language | The language the game is told, a console language code; none: the phone's | the game | none | `lang` | `DM_LANG` |
| Cheats | The game's cheat files may be used | the game | off | `cheats` | `DM_CHEATS` |
| Pause on return | The game shows paused when it comes back from the background | the game | on | `pause_return` |  |

## Sound

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Volume | The volume in percent | Settings, the game | 100 | `app_volume` | `DM_AUDIO_VOLUME` |
| Play with other apps' sound | A game plays beside another app's music or video instead of pausing it | Settings | off | `mix_audio` |  |

## Controls

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| On-screen buttons | On-screen controls: 0 only without a gamepad, 1 on, 2 off | Settings, the game | 0 | `mode` |  |
| Show / hide button | The small button that shows or hides the on-screen controls | Settings | on | `button` |  |
| Two touch buttons with one thumb | A finger that slides from one on-screen button towards another holds both | Settings | off | `touch_roll` | `DM_TOUCH_ROLL` |
| Button layout | Which button does what (PadMap); empty: as printed on the gamepad | Settings, the game | empty | `pad_map` | `DM_PAD_MAP` |
| Rumble | Rumble, on the controller or the phone | Settings, the game | on | `rumble` |  |
| Stick dead zone | A stick's dead zone in percent of full tilt | Settings, the game | 10 | `pad_deadzone` | `DM_PAD_DEADZONE` |
| Stick sensitivity | A stick's sensitivity in percent | Settings, the game | 100 | `stick_sens` | `DM_PAD_STICK_SENS` |
| Left stick as D-pad | The left stick presses the D-pad too, for games that read only the D-pad | Settings, the game | off | `stick_dpad` | `DM_PAD_STICK_DPAD` |
| Motion aiming | How far turning the phone turns the game's aim, in percent | the game | 50 | `motion_pct` | `DM_MOTION_SENS` |
| Xbox button letters | An Xbox gamepad's letters: 0 off, 1 the game shows them, 2 it also takes A and B by their letters | Settings, the game | 0 | `xbox_buttons` | `DM_XBOX_LABELS` |
| Open the in-game panel | How a controller opens the in-game panel (PadPanel) | Settings, the game | 0 | `panel_pad` |  |
| Two Joy-Con as one player | Two Joy-Con count as one player | Settings | on | `joy_pair` |  |
| (no row) | The gamepad that is player 1, by its descriptor; empty: automatic | Settings | empty | `pad_first` |  |

## Screen and in-game panel

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Screen rotation | The game's window follows the phone's orientation instead of staying landscape | Settings, the game | off | `rotation_auto` |  |
| Stats while playing | The frame rate and other readings over the game; which ones is kept beside it (overlay_...) | Settings | on | `overlay` |  |
| Building shaders label | The count of shaders still being built: 0 off, 1 the number, 2 in words | Settings | 1 | `layer_label` |  |
| (no row) | Everything over the game hidden at once | Settings | off | `clean` |  |
| (no row) | The size of the in-game panel (PanelLook) | Settings | 1 | `panel_size` |  |
| (no row) | The size of the in-game panel's text (PanelLook) | Settings | 1 | `panel_text` |  |
| Lower screen | What a second screen shows, an index of arr_lower_screen | Settings | 0 | `lower_screen` |  |
| (no row) | What a second screen shows in this game where it has a companion, an index of arr_lower_screen | the game | 3 | `companion_screen` |  |
| Use lower screen | The app uses the second screen while this game runs; off: it stays as it is | the game | on | `quiet_lower_screen` |  |

## Frame generation (Lsfg)

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Frame generation | Pictures are generated between the game's own | Settings | off | `lsfg` |  |
| (no row) | How many pictures are shown for each of the game's | Settings | 2 | `lsfg_mult` |  |
| (no row) | The frame rate to reach instead of a fixed multiplier; 0: the multiplier | Settings | 0 | `lsfg_target` |  |
| (no row) | The size at which motion is looked for, in percent | Settings | 50 | `lsfg_flow` |  |
| (no row) | The finer and slower way to generate them | Settings | off | `lsfg_quality` |  |

## Look

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Theme | 0 as the phone, 1 light, 2 dark | Settings | 0 | `ui_theme` |  |
| Background | 0 bananas, 1 plain, 2 the player's picture | Settings | 0 | `ui_background` |  |
| Home layout | Home's layout (HomeLayout): 0 a row, 1 a grid, 2 a list, 3 the new look | Settings | 3 | `home_layout` |  |
| Colours follow the game | The app takes the colours of the game that is selected | Settings | on | `game_colours` |  |
| Card style | The shape of Home's cards: square, portrait or wide | Settings | 0 | `card_style` |  |
| Menu sounds | The app's click and focus sounds | Settings | on | `ui_sounds` |  |
| Menu vibration | The app's short vibrations | Settings | on | `ui_haptics` |  |
| Sample games | Sample games on Home, in test builds | Settings | off | `demo_games` |  |

## System

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Back up before updates | Changed saves are backed up before an update of the app | Settings | on | `backup_before_update` |  |
| Time of day | The date and time the games are told; empty: the phone's | Settings | empty | `time_override` | `DM_TIME` |
| Processor cores used | The most cores that build shaders while a game is prepared; 0: automatic | Settings | 0 | `shader_workers` |  |
| Keep the screen on while preparing | The screen stays on while a game is prepared | Settings | on | `keep_screen_preparing` |  |
| Prepare only while charging | Games are prepared only while the device charges | Settings | off | `prepare_only_charging` |  |
| Find missing names and pictures online | A picture or name that a game's files lack is looked up on the internet, by its number | Settings | on | `online_details` |  |

## For testers

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| Tester settings | Shows the rows made for testers | Settings | off | `tester_rows` |  |
| Startup log | The newest log lines show until the game's first picture | Settings | off | `startup_log` |  |
| Detailed logs | The game logs everything | Settings | off | `debug_logs` | `DM_LOG` |
| Control by computer | The app takes commands from a computer (AdbControl); a test build always does | Settings | off | `adb_control` |  |
| Find graphics problems | The game logs what the graphics chip does | the game | off | `gpu_diagnostics` | `DM_VK_CRUMBS` |
| Graphics timing | What the game's timing questions get: "segment" or "submission"; none: as its profile says | the game | none | `gpu_ts` | `DM_NVN_GPU_TS` |
| Group repeated objects | Repeated meshes are drawn as one | the game | off | `vk_instance` | `DM_VK_INSTANCE` |
| Older drawing method | The older kind of render pass, for drivers that are faster with it | the game | off | `vk_classic_rp` | `DM_VK_CLASSIC_RP` |
| Faster shader math | Shaders calculate with half precision where they allow it | the game | off | `vk_fp16` |  |
| Graphics driver features | The driver's features that were switched away from its default, with commas (Readiness.DRIVER_FEATURES) | the game | empty | `driver_features` |  |
| Background pipelines | A new pipeline is made in the background: a short pop-in instead of a pause | the game | on | `vk_pso_async` | `DM_VK_PSO_ASYNC` |
| (no row) | Missing shaders are built while the game runs | the game | on | `layer_build` | `DM_VK_LAYER` |
| RAM saver | Keeps the game's memory small: 0 off, 1 on, 2 strong. Without a choice, by the device's memory (Prefs.ramSaverDefault) | the game | 0 | `ram_saver_level` | `DM_VK_RAM_SAVER` |
| Extra environment | Lines of the player's own, given to the game after all others | the game | empty | `env` |  |

## NPU

| Setting | What it does | Set in | Default | Key | Line |
|---|---|---|---|---|---|
| (no row) | The game may use the NPU | the game | off | `npu_enabled` |  |
| (no row) | FSR 4 on the NPU: 0 no, 1 automatic, 2 burst | the game | 1 | `npu_fsr` |  |
| (no row) | Motion for frame generation comes from the NPU: 0 no, 1 yes | the game | 0 | `npu_flow` |  |
| (no row) | Frames are generated on the NPU, in a game with DLSS | the game | off | `npu_mlfg` |  |

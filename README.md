# Vehicle Plate Recognition

A cross platform (Windows, Linux) C++20 and Qt 6 library that tracks vehicles in video and, when a
vehicle crosses an adjustable line, reports its plate number with a photo of the vehicle, its type (light or heavy), its colour and,
if asked for, its approximate speed.
Target plates: standard private plates of Armenia and Iran, and the public (ع) and taxi (ت) plates of Iran.

![The test tool on a street video from Yerevan: tracked vehicles, the yellow counting line, and the plate, type, colour, speed and photos of the last vehicle that crossed it, a city bus](docs/images/test-ui-road.jpg)

*Armenia chosen: a phone video from Yerevan, with the speed turned on. The Vehicle column shows light or heavy and the colour. The
yellow plate of the bus is not one of the known formats, so its status is Unknown format.*

![The test tool on an Iranian road camera video: a truck in front of the line, the last vehicle that crossed it, a blue pickup, and a table with private and public plates](docs/images/test-ui-road-iran.jpg)

*Iran chosen: parts of a road camera video. The colour of the pickup was not clear enough to the program, so it stays empty. The view
angle of this camera is not known: 10 degrees is a guess, so these speeds only show how the option looks.*

The letter tells the type of an Iranian plate:

| Private (here ط) | Public (ع) | Taxi (ت) |
|---|---|---|
| ![Iranian private plate, white, with the letter ط](docs/images/plate-ir-private.jpg) | ![Iranian public plate, yellow, with the letter ع](docs/images/plate-ir-public.jpg) | ![Iranian taxi plate, yellow, with the letter ت and the word TAXI](docs/images/plate-ir-taxi.jpg) |

*In all pictures the second half of every plate number, and people who can be seen, are covered for privacy.*

**Status: early development.** The architecture, tracking, line crossing, plate voting, storage and test UI work and are tested.
Vehicles are detected with a pretrained YOLOX-S model, and plates are found and read with published **trial** models, all on the CPU:
two readers for Latin letters (Armenia) and two for Persian digits and letters (Iran). The two readers of a script are joined
character by character: where they agree the character counts as surer, where they disagree the surer one wins or the place
stays unknown. Characters read surely stay in their places when others are unsure, and the passage is then shown
as partly read, for example `34 ?B 567`. A third kind of model tells whether a vehicle is light or heavy, and its colour.
On seven phone videos from Yerevan, with Armenia chosen, 242 vehicles crossed the line,
203 plates were read in a private Armenian format and 7 partly. On three Iranian road camera videos, 623 vehicles crossed, 440
plates were read (394 private, 42 public, 4 taxi) and 30 partly.
**Accuracy has not been measured yet**, because no labelled test set exists, and the trial models are not cleared for commercial
use (see Third party licences).

## Build

Requires CMake 3.21+, a C++20 compiler and Qt 6.5+ with Multimedia. Real detection also needs ONNX Runtime, the YOLOX-S vehicle model, the model for type and colour, and five trial plate models:
`scripts/fetch-dependencies.sh` downloads about 210 MB into `third_party/` and `models/` and checks the checksums. Run it in bash
(Git Bash on Windows) before configuring. Without them the project still builds, and real video shows no detections.

```bash
bash scripts/fetch-dependencies.sh
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<path to Qt kit>
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

![The test tool with the synthetic demo: drawn vehicles with made-up plates, and a table with the type, colour and speed of each one](docs/images/test-ui-demo.png)

*The synthetic demo needs no video and no models. Its vehicles and plates are made up, so its speeds mean nothing.*

Run `build/apps/test-ui/vpr-test-ui`, choose **Synthetic demo** or **Video file...** and press Start. Drag either end of the yellow line to move it.
The plate list in the toolbar sets the country: Armenia (the default) or Iran. It is one country at a time, because a vehicle that
enters either country from abroad gets a temporary plate there. Stop the source to change it.
The Type column says whether a plate is private, public or taxi.
The Vehicle column shows the type of the vehicle, light (cars, vans, pickups, motorcycles) or heavy (trucks, buses, minibuses), and its
colour: white, gray (silver too), yellow, red, green, blue or black. What is not clear enough stays empty. Both are estimates: dark cars
can look blue under a blue sky, and silver and white are easily mixed up. In Iran the type of the plate helps to tell light from heavy.
The reading threshold next to it (0.75 by default) sets how sure each character must be. Characters below it show as `?` in
their places. A lower value reads more of dirty plates but makes more mistakes. A change applies at once, also while a video
runs, and is kept for the next start.
Tick **Speed** to see the approximate speed of each vehicle in km/h. The plate serves as a ruler, because its real width is known, so
the program needs the horizontal view angle of the camera, set in **Camera angle** next to it: `2 * atan(sensor width / (2 * focal length))`.
If the lens is not known, change the angle until a vehicle of known speed reads right; a smaller angle gives a higher speed. The
36 degrees it starts with fit the phone videos from Yerevan only. The camera must stand still and level. The speed stays empty when the
plate was seen too briefly or has two lines. It is an estimate and must not be used for speed enforcement.
A video file waits for the analysis, so no frame is skipped and a slow computer plays it slower than real time. A live camera
cannot wait: frames are dropped when the computer is busy, and the counter below the table shows how many.
When a vehicle crosses the line, its plate text, plate photo and vehicle photo show at once and a row is added to the table.
The table lists the passages of the current run; type in the search box to find stored passages of earlier runs.
The window is in English, Persian and Armenian: choose the language at the right end of the toolbar, also while a video runs.
Options: `--language en|fa|hy` sets the language, `--country am|ir` the country, `--camera-angle <degrees>` turns the speed on, `--video <file>` starts a file directly, `--line ax,ay,bx,by` places the line (0 to 1 of the picture), `--data-dir <folder>`
keeps passages and photos there, and `--quit-at-end` exits when the video ends, after saving `--snapshot <file>` if given.

Hand checked vehicle photos named after their plate, for example `data/plate-samples/12AB345.jpg`, are read by the `real_plates` test.
They are personal data and stay out of git.

## Layout

| Folder | Layer | May depend on |
|---|---|---|
| `src/domain` | Types, ports, plate formats | Standard library only |
| `src/application` | Use case: `PassagePipeline`, line crossing, plate voting, joining readers, speed estimate, vehicle type and colour | Domain |
| `src/infrastructure/tracking` | ByteTrack style tracker | Domain |
| `src/infrastructure/onnx` | Vehicle detector, vehicle type and colour, plate detector and plate reader on ONNX Runtime | Domain, ONNX Runtime |
| `src/infrastructure/qt` | Frame sources, JSON and photo output, SQLite, worker thread | Application, Qt |
| `src/simulation` | Synthetic scene for tests and demo | Domain |
| `apps/test-ui` | Test tool and composition root | Everything |

`cmake/CheckArchitecture.cmake` runs as a test and fails the build when an include points the wrong way.

## Extending

- **New camera:** implement `IFrameSource`. See `src/infrastructure/qt/media_frame_sources.h`.
- **New country:** add a `PatternPlateFormat` definition, and a reader for its characters if no present one knows them.
- **New plate type:** add a `PatternPlateFormat` with its own `PlateKind`, as the public and taxi plates of Iran do.
- **New model:** implement `IVehicleDetector`, `IVehicleClassifier`, `IPlateDetector` or `IPlateReader`.

## Documents

Project documents are written in Markdown in `docs/md/en` and `docs/md/fa` (Persian). Running `docs/build-docs.ps1`
turns them into the Word files in `docs/en` and `docs/fa` in about a second, without Microsoft Word.

## Data and privacy

Plate numbers and road footage are personal data. They are ignored by git and must not be committed.
The pictures in `docs/images` are the exception: the second half of each plate number and the people in them are covered with random
colours, so the hidden digits cannot be recovered.
The test tool deletes stored passages and their photos after 30 days.

## Third party licences

| Component | Licence | How it is used |
|---|---|---|
| Qt 6 | LGPL 3 | Linked dynamically |
| ONNX Runtime 1.31.1 | MIT | Downloaded, not in this repository |
| YOLOX and its YOLOX-S model | Apache-2.0 | Downloaded, not in this repository |
| Vehicle type and colour `vehicle-attributes-recognition-barrier-0042`, from the Intel Open Model Zoo, ONNX version by ailia | Apache-2.0 | Downloaded, not in this repository |
| Plate detector `yolo-v9-t-640-license-plates-end2end`, from ankandrew/open-image-models | Project code MIT. The model comes from YOLOv9, whose original repository is GPL-3.0 | Trial only, downloaded, not in this repository |
| Plate reader `cct_s_v2_global`, from ankandrew/fast-plate-ocr | Project code MIT. A third party model card states the training data is CC-BY-NC-ND-4.0, not confirmed at the source | Trial only, downloaded, not in this repository |
| Second Latin reader `cct_s_v1_global`, from ankandrew/fast-plate-ocr | Project code MIT. Training data as above, not confirmed | Trial only, downloaded, not in this repository |
| Iranian plate reader `ocr_crnn`, from the Platrix project (AliAkrami1375/Platrix, Dibachain/Platrix) | Code and models MIT. Its training scripts build plates from the Iranis character dataset, whose licence is not confirmed | Trial only, downloaded, not in this repository |
| Second Iranian reader `iran_lpr_yolov8_640`, from shahriarhd/iranian-car-plate-recognition-yolov8 | Its page says MIT, but the model file itself declares AGPL-3.0 (Ultralytics). Treat it as AGPL-3.0 | Trial only, downloaded, not in this repository |

The plate models are for trials. Their licences have not been settled for commercial use, so they must be replaced by
our own models before any customer pilot. The code does not depend on them: any model behind `IPlateDetector` or `IPlateReader` works.

# Software Architecture

*Vehicle Plate Recognition, version 0.1, 4 November 2026*

## 1. Overview

The system is one pipeline: frames come in, vehicles are detected and tracked, plates are read and combined per vehicle, and one event is produced when a vehicle crosses the line. Everything outside this logic sits behind an interface, called a port, so cameras, models and storage can change without touching the core.

## 2. Layers

Dependencies point inwards only. An automated test fails the build when an include breaks this rule, and this check was confirmed by adding a forbidden include on purpose.

| Layer | Folder | Contains | May depend on |
| --- | --- | --- | --- |
| Domain | src/domain | Images, tracks, events, ports, plate formats | Standard library only |
| Application | src/application | PassagePipeline, LineCrossingDetector, PlateVoter, CombinedPlateReader, SpeedEstimator, vehicle type and colour | Domain |
| Tracking adapter | src/infrastructure/tracking | ByteTracker | Domain |
| Qt adapters | src/infrastructure/qt | Frame sources, output files, SQLite, worker thread | Application, Qt |
| ONNX adapter | src/infrastructure/onnx | YoloxVehicleDetector, YoloV9PlateDetector, SlotPlateReader, CtcPlateReader, VehicleAttributesClassifier, model input and output, plate clean up | Domain, ONNX Runtime |
| Simulation | src/simulation | Synthetic scene for tests and demonstration | Domain |
| Application shell | apps/test-ui | Test application and composition root | All layers |

## 3. Ports

| Port | Responsibility | Implementations today |
| --- | --- | --- |
| IFrameSource | Deliver frames from any camera or video | MediaUrlFrameSource, CameraFrameSource, SyntheticFrameSource |
| IVehicleDetector | Find vehicles in a frame | YoloxVehicleDetector, and simulation for tests |
| ITracker | Keep vehicle identity across frames | ByteTracker |
| IPlateDetector | Find the plate in a vehicle crop | YoloV9PlateDetector with a trial model, and simulation for tests |
| IPlateReader | Read the text of a plate crop | SlotPlateReader with two trial models for Latin letters, CtcPlateReader and PersianCharacterReader with a trial model each for Persian letters, CombinedPlateReader that joins readers of one script character by character, and simulation for tests |
| IVehicleClassifier | Tell the look of a vehicle: how likely it is a truck or bus, and its colour. Optional | VehicleAttributesClassifier, and simulation for tests |
| IPlateFormat | Validate and display the text of one plate format | PatternPlateFormat |
| IPassageSink | Receive finished events | EvidenceSink, SqlitePassageRepository |
| IPassageRepository | Search and delete stored events | SqlitePassageRepository |

## 4. Processing of one frame

- With a live camera the worker thread takes the newest frame, and older waiting frames are dropped and counted. A video file can wait: when four frames are waiting, the worker asks the source to pause, so no frame of a file is lost and the video plays slower than real time on a busy computer.
- The tracker reports a vehicle after three detections, but remembers where it saw it first. A fast vehicle that passes the line within those three frames is still counted.
- The vehicle detector returns boxes, and the tracker turns them into stable tracks.
- Plates are searched in every second processed frame by default. A limit on reads per frame can be set: the test application allows one, because one plate costs the plate detector and up to four readers. The vehicles nearest the line take turns, three per allowed read.
- A plate found in a vehicle crop is used only if it belongs to that vehicle: of all vehicle boxes that contain it, it must be relatively nearest to the bottom of this one. Vehicle boxes overlap in traffic, and without this check a vehicle took the plate of the one behind it.
- Each reader gives a confidence per character, and the confidence of a reading is that of its least sure character. A reading at or above the minimum reading confidence goes to the voter of that vehicle whole. The test application uses 0.75 by default since 20 December 2026 (0.9 before). The user can change it in the toolbar between 0.30 and 0.99, also while a source runs; the change reaches the pipeline at once and is saved for the next start. In a reading below it, the characters that reach the minimum are kept in their places and the others become '?'. This partial reading is kept only when at least half of its characters are sure and they fit a configured format in their positions, so each kept character still has its country and slot. A plate that fits no format, such as a military plate, keeps its text when at most one character is unsure. A text of fewer than four characters is not taken for a plate.
- The plate detector sometimes cuts the first or last character. When the plate reaches the edge of the vehicle box, the search is repeated with more room. The readers get the plate with its surroundings, and the Persian character finder, which looks a little beyond the box, returns a wider box when it sees a character outside it. The next reader then reads the wider plate.
- A plate cut by the edge of the picture lost characters that no reader can see, however sure it is of the rest. Such a reading counts only when there is no other.
- The photos come from the view that shows the most of the plate: a reading that fits a format fully, then partly, then any plate, and last one cut by the picture edge. Among equal views the largest clear one wins. The plate photo has a margin of 6 percent at the sides and 15 percent above and below. Until a plate is found, the vehicle photo is the largest view of the vehicle.
- A vehicle crosses when the bottom centre of its box changes side of the line, within the ends of the line.
- Reading continues for 5 more frames by default, then one event is produced. If the track ends sooner, the event is produced then. The test application turns on immediate reporting: when the plate is already read in a configured format at the crossing, the event is produced in the crossing frame, and only vehicles without a valid reading wait up to 5 frames. The plate, the plate photo and the vehicle photo show in the application at once, and the table lists the passages of this run only. Search finds earlier stored results.
- Speed is off by default. When it is on, plates are also searched, but not read, in the frames between the reads, for up to two vehicles per frame. A vehicle whose plate is read but whose speed is not known yet is reported up to 5 frames later. Section 12.4 describes the method.
- For the type and colour, the pipeline keeps the largest view that shows the whole vehicle, not cut by the edge of the picture, and the model looks at it once, when the event is produced. Section 12.5 describes the method.

## 5. Design decisions

| Decision | Reason |
| --- | --- |
| Side change instead of touching the line | It still works when frames are dropped |
| One event per track, kept when the line moves | Moving the line can never count a vehicle twice |
| Voting across frames | One blurred frame must not decide the plate |
| Readings that fit a format are trusted first, as long as the other readings look like misreads of them | The plate format is strong knowledge that corrects many errors. On road video a bus whose plate fits no format once read the plate of the car beside it, and that single reading must not win |
| Drop unsure characters, keep sure ones | A blurred plate is often read as another plate that still fits the format, so an unsure character is never guessed. But one smudged character must not throw away the others: they are kept in place, and other frames can fill the gap |
| Two readers of different design for each script | They make different mistakes. Where they agree the character is surer than either says alone, and where they disagree the surer one wins with less confidence, so a real doubt ends as '?' and not as a guess |
| Vote per character position | Frames that each miss a different character can give the whole plate together. A position no frame was sure of stays '?' and the passage is reported as partly read |
| Files wait, cameras do not | A fast car can be in the picture for half a second. Dropping frames of a file lost such cars although there was time to look at them |
| A budget for plate reading | Reading every vehicle in every frame dropped processing to about 2 frames per second, and the tracker then loses vehicles |
| Model threads do not spin while idle | Several models run one after another. With spinning, one model's idle threads took the processor from the next, and processing fell from about 11 to about 3 frames per second |
| Four separate results: read, partly read, unknown format, not visible | A system that only reports easy plates must not look accurate. This supports the coverage measure. A partly read plate is not counted as read |
| Tracker prediction based on time | Tracks survive dropped frames |
| One country per run | A vehicle that enters Armenia or Iran from abroad gets a temporary plate of that country. With both countries chosen, plates of one were sometimes read as plates of the other |
| Plate type from the letter | Public (ع) and taxi (ت) plates of Iran have the layout of private ones. Each is a format of its own with a type. When the letter was not read, the type is left open and never guessed as private |
| Formats defined as data | A new country needs a definition, not new core code |
| Line in normalized coordinates | It survives a change of resolution |
| Plate as the ruler for speed | Nothing has to be measured on the road, and it works for a camera that is moved. It needs one number, the view angle of the camera |
| No speed rather than a doubtful one | Few or uneven views give no speed. An empty field is honest, a wrong number is not |
| Three signs for light or heavy | The look model, the classes of the detector and, in Iran, the type of the plate are each often wrong alone. The detector takes many small Iranian cars seen from close and above for trucks, and the look model takes pickups for trucks. Together they correct each other |
| Type and colour may stay empty | As for the speed: an empty field is honest, a wrong value is not |

## 6. How SOLID is applied

| Principle | In this project |
| --- | --- |
| Single responsibility | Line crossing, voting, tracking and storage are separate classes |
| Open closed | New camera, model or country means a new class or definition, with no change to the pipeline |
| Liskov substitution | Simulated and real detectors are used through the same port. The tests rely on this |
| Interface segregation | Small ports with one job each. Storage search is separate from event receiving |
| Dependency inversion | PassagePipeline depends only on ports. Concrete classes are chosen in the composition root |

## 7. Models

The models run on real footage from Yerevan and Iran. Results are in sections 11 and 12.
- Runtime: ONNX Runtime 1.31.1, MIT licence. Only the CPU is used so far. The plan is to try the listed execution providers in order, fall back to the CPU, and show the chosen provider to the user, because the fallback can be silent.
- Vehicle detector: the published YOLOX-S model, Apache-2.0, keeping car, motorcycle, bus and truck.
- Vehicle type and colour: vehicle-attributes-recognition-barrier-0042 from the Intel Open Model Zoo, Apache-2.0, in the ONNX version of the ailia project. It takes a 72 x 72 picture of the vehicle and gives car, van, truck or bus, and one of seven colours. It runs twice per vehicle, about 13 ms together, once for each passage. Its published accuracy is 87% for the type and 83% for the colour, on its own test pictures.
- Plate detector, trial: yolo-v9-t-640-license-plates-end2end from the open-image-models project. About 33 ms per vehicle on the CPU.
- Plate reader, trial: cct_s_v2_global from the fast-plate-ocr project. One classifier per character position, Latin letters and digits only, and Armenia is among its training countries. About 12 ms per plate. It cannot read Iranian plates.
- Iranian plate reader, trial: ocr_crnn from the Platrix project, MIT licence. It reads the whole plate at once (CRNN with CTC) from a 128 x 32 greyscale picture, with digits and 22 Persian letters. The crop is first cleaned the way the model was trained: enlarged if short, denoised, local contrast, sharpened. These steps are written in plate_enhance.cpp without OpenCV and follow OpenCV closely: on 98 Iranian plate crops the cleaned pictures differ by 0.25 grey levels on average, and 93 readings are the same as with OpenCV. The 5 others were unsure readings that the 0.9 threshold drops anyway.
- Second Latin reader, trial: cct_s_v1_global, an older model of the same project, about 30 ms per plate. It was chosen by a comparison on 122 Yerevan plate pictures made small and noisy: the main reader or this one was right on 89, against 75 with the other candidate, global_mobile_vit_v2.
- Second Iranian reader, trial: iran_lpr_yolov8_640, a YOLOv8 model that finds the characters one by one, about 35 ms per plate. Its scores also measure how well a box fits and stay near 0.75 for a perfect character, so they are translated into a confidence first. The translation is an estimate, to be replaced by one measured on labelled plates.
- Joining two readers: combineReadings lines the two texts up, so a character that one of them missed does not shift the others. In each place, agreement raises the confidence and disagreement lowers it. A character that cannot stand in its place of the format, such as a B among digits, gives way to one that can. But when the readers are sure of a letter the format does not use, such as ع, the plate is of another type and is not bent into the format. Texts that share less than half of the plate are not mixed.
- Reader choice: the test application loads the two Latin readers for Armenia and the two Persian readers for Iran, only for the chosen country. Until 24 December 2026 both countries could be chosen together, with a class that picked between the scripts. That option and the class were removed.
- Licence of the trial models: the first two projects use the MIT licence for their code, but the plate detector comes from YOLOv9, whose original repository is GPL-3.0, and a third party model card states that the reader's training data is non commercial (CC-BY-NC-ND-4.0). This has not been confirmed at the source. The Platrix training scripts build plates from the Iranis character dataset, whose licence is not confirmed either. The page of the second Iranian reader says MIT, but the model file itself declares AGPL-3.0 (Ultralytics), so it must be treated as AGPL-3.0. All are used for trials only, not for a customer pilot.
- Planned: our own plate detector and readers, trained on our data under licences that allow commercial use.
- Model files and trained weights stay out of git.

## 8. Threads

- Frame sources run on the main thread, where Qt Multimedia delivers frames.
- PipelineWorker runs on its own thread and owns the models and the database connection it creates. When the queue of a file fills, it asks the source by signal to pause, and to go on when the queue runs low.
- The application window uses its own database connection for search.

## 9. How to extend

### Add a camera

Implement IFrameSource, create it in the composition root, and call the frame handler with each frame. No other change is needed.

### Add a country

Add a PatternPlateFormat definition, such as country code, pattern and display template. If the country uses another script, add a reader for it in the composition root. An automated test shows that the format part needs no core change.

### Add a model

Implement the matching port in a new adapter. Only the composition root changes.

### Add a language to the test application

The test application is in English, Persian and Armenian, and the language can be changed while it runs. Persian turns the window right to left and uses Persian digits, while plate text always reads left to right. Qt has no Armenian translation of its own dialogs, such as the file dialog, so those stay in English when Armenian is chosen. To add a language, add its translation file in apps/test-ui/translations to the build and its name to Language::available(). The update_translations build target collects new texts from the code into the translation files.

## 10. Tests and CI

| Check | Covers | Status |
| --- | --- | --- |
| test_core, 71 tests | Formats, plate types, voting, tracking, line crossing, reading budget, plate ownership, photo choice, unsure readings, partly read plates, immediate reporting at the crossing, joining two readers, plates cut by the picture edge, speed from a simulated camera, vehicle type and colour, full pipeline with synthetic data | Passing on Windows, MinGW 13.1, Qt 6.12 |
| test_plate_core, 30 tests | Plate model input preparation, box decoding, reader config, text decoding, Persian alphabet, wrong shapes, label list and CTC decoding, the clean up steps of the Persian reader, the Persian character finder, input and output of the vehicle type and colour model | Passing on Windows, MinGW 13.1, Qt 6.12 |
| test_real_plates, 6 tests | Real plate models, all five, load and run. With hand checked photos in data/plate-samples, every plate must be read right | Passing on the same setup with 14 of 14 photos read right. The photo part skips on CI because the photos are private |
| test_qt_adapters, 7 tests | Image conversion, a file that waits so no frame is lost, output files, database, an older database that gets the plate type, the speed, and the type and colour of the vehicle, deletion, full chain on a thread | Passing on Windows, MinGW 13.1, Qt 6.12 |
| test_yolox_core, 8 tests | YOLOX input preparation, output decoding, overlap removal, wrong shapes | Passing on Windows, MinGW 13.1, Qt 6.12 |
| test_real_detector, 4 tests | Real YOLOX-S and the real type and colour model on one sample picture, real detections crossing the line | Passing on the same setup, skipped when the model is not downloaded |
| test_video_file, 1 test | A generated MP4 through decoder, worker thread, YOLOX, tracker and line | Passing on the same setup, skipped when the model is not downloaded or no encoder exists |
| architecture_rules | Direction of includes | Passing, and confirmed to fail on a violation |
| GitHub Actions | Windows with MSVC and Qt 6.8, Linux with GCC and Qt 6.8, all tests above | Passing on both since 6 November 2026. The first run found a bug that only showed on Linux: the plate reader check read freed memory |

## 11. First run on road footage

Seven phone videos from Yerevan, about 9.5 minutes in total, 1920 x 1080 at 30 frames per second, run on 5 November 2026 on a laptop CPU with the default line low in the picture. There is no labelled ground truth yet, so these are counts and an eye check, not a measured accuracy.

| Result | Count |
| --- | --- |
| Vehicles crossing the line | 229 |
| Read, private Armenian format | 191 |
| Unknown format | 8 |
| No plate read | 30 |

- Unknown format holds yellow plates of buses and other public vehicles and foreign plates such as Georgian ones. The text of these was mostly read right, but it fits no configured format.
- The 3 digit, 2 letter, 2 digit series was added as a private format after this run. The counts above were recounted from the stored results of the run, which moved 24 passages from unknown format to read. A new run may differ slightly, because voting also uses the formats.
- 12 of the 30 without a plate come from the two most blurred videos. There the 0.9 reading threshold turned readings that were mostly wrong into no plate read. It also dropped a few plates that a person can still read, so the threshold must be tuned on a labelled test set.
- An eye check of the plate photo against the text, over all passages of an earlier run with the same models, found one wrong read: a bus whose plate fits no format took the plate of the car beside it. The voter now rejects this case. A check by eye at this size can miss single characters, so it does not replace the evaluation in the data plan.
- The same vehicle was sometimes reported twice, when its track was lost and found again. At least two cases were seen. This is not handled yet.
- Processing speed was about 4 to 11 frames per second, with the rest dropped by design. Some runs shared the processor with builds, so the lower numbers are not reliable.
- Vehicles that crossed without being detected or tracked have not been counted, so coverage is unknown.

## 12. Iranian footage and the second reader

Three videos from fixed road cameras in Iran, about 22 minutes in total, 1280 x 960 and 2448 x 1000 at 15 frames per second, run on 20 December 2026. They were run with a replay tool that feeds every frame in order, so two set ups can be compared on exactly the same detections. The seven Yerevan videos were run the same way, with every second frame. Settings as in the test application: one plate read per frame, every second frame, 0.9 reading threshold. These are counts and an eye check, not a measured accuracy.

| Videos | Set up | Crossed | Read | Unknown format | No plate read |
| --- | --- | --- | --- | --- | --- |
| Yerevan, 7 | Armenia, Latin reader | 241 | 196 | 4 | 41 |
| Yerevan, 7 | Armenia and Iran, both readers | 241 | 196 | 4 | 41 |
| Iran, 3 | Armenia, Latin reader | 608 | 0 | 1 | 607 |
| Iran, 3 | Armenia and Iran, both readers | 608 | 247 | 28 | 333 |

- On the Yerevan videos every one of the 241 passages had the same status and text with both set ups. The Persian reader never displaced an Armenian reading.
- An eye check of 10 read Iranian plates, picked at random, found all 10 right.
- Unknown format holds mostly yellow plates of taxis (letter ت) and public transport (letter ع). Their text was read, but they are not private plates. A few others missed a digit.
- Most plates not read were found, but their reading stayed under the 0.9 threshold: blurred, dark or partly cut plates. A margin around the plate crop was tried and made reading worse, so the crop stays as the detector gives it.
- The Yerevan counts differ from section 11 because this run takes every second frame, while the test application drops frames when it is busy.

### 12.1 Lower threshold and partly read plates

On 20 December 2026 the reading threshold went from 0.9 to 0.75, and the characters of an unsure reading that reach 0.75 are kept in their places (section 4). The same replay was run again, with the old and the new behaviour side by side on the same detections.

| Videos | Set up | Crossed | Read | Partly read | Unknown format | No plate read |
| --- | --- | --- | --- | --- | --- | --- |
| Yerevan, 7 | Armenia, before | 241 | 196 | 0 | 4 | 41 |
| Yerevan, 7 | Armenia, now | 241 | 197 | 7 | 4 | 33 |
| Yerevan, 7 | Armenia and Iran, now | 241 | 198 | 10 | 2 | 31 |
| Iran, 3 | Armenia and Iran, before | 608 | 247 | 0 | 28 | 333 |
| Iran, 3 | Armenia and Iran, now | 608 | 309 | 68 | 40 | 191 |

- No plate that was read before changed: all 196 Yerevan and all 247 Iranian readings stayed the same. Only passages without a valid reading changed.
- An eye check of 12 newly read Iranian plates, picked at random, found 11 right and one too dark to tell.
- An eye check of 12 partly read Iranian plates found 8 whose known characters match the photo. Of the other 4, one was not a plate (the side of a white truck), one was a public transport plate (ع) whose letter was unknown, and two had one wrong digit among the known characters on dark plates.
- On the Yerevan videos with Armenia chosen, the 8 new results are Armenian and match the blurred photos as far as the eye can tell. With both countries chosen, 4 more plates that are not Iranian got an Iranian reading: a yellow bus plate read in full as a private Iranian plate, and a second yellow bus plate, a Russian plate and a 3 digit Armenian plate read partly. For footage from one country, choosing that country is safer.
- So the lower threshold and partial plates give many more characters, at the cost of some wrong ones. A partly read plate is a lead for a person to check, not a plate number.

### 12.2 Two readers per script and complete plate pictures

On 24 December 2026 the second readers were added (section 7), video files were made to wait, and the plate pictures were chosen by completeness (section 4). Old and new code ran on the same frames and the same stored vehicle boxes, threshold 0.75. The replay tool was rebuilt for this, so the rows with one reader differ a little from the table in 12.1. These are again counts and an eye check, not a measured accuracy.

| Videos | Set up | Crossed | Read | Partly read | Unknown format | No plate read |
| --- | --- | --- | --- | --- | --- | --- |
| Yerevan, 7 | Armenia, one reader | 239 | 198 | 7 | 10 | 24 |
| Yerevan, 7 | Armenia, two readers | 242 | 203 | 7 | 12 | 20 |
| Yerevan, 7 | Armenia and Iran, one reader | 239 | 201 | 9 | 7 | 22 |
| Yerevan, 7 | Armenia and Iran, two readers | 242 | 205 | 7 | 10 | 20 |
| Iran, 3 | Iran, one reader | 616 | 311 | 71 | 40 | 194 |
| Iran, 3 | Iran, two readers | 623 | 394 | 27 | 55 | 147 |
| Iran, 3 | Armenia and Iran, one reader | 616 | 311 | 71 | 40 | 194 |
| Iran, 3 | Armenia and Iran, two readers | 623 | 394 | 28 | 54 | 147 |

- With Armenia chosen, every Yerevan plate that was read before is still read with the same text.
- In the Iranian videos most of the gain is plates that were partly read or not read before. An eye check of 14 of them from the longest video, picked at random, found all 14 matching the picture as far as the eye can tell.
- Some Iranian plates changed from one complete reading to another, always in one character. In the longest video there were 9: the new reading is right in 7, and 2 are too dark to judge.
- More vehicles are counted because a vehicle that passes the line within its first three detections is no longer missed.
- The missed first car of one video had another cause. The test application played the file in real time and dropped the frames in which the car was visible, about 0.6 seconds. In a run of 100 seconds after the change no frame was dropped.
- Unknown format in the Iranian videos is now mostly public transport (ع) and taxi (ت) plates read in full. A blue plate with the letter ث is still read with characters missing.
- With both countries chosen, a few plates on the Yerevan videos that are not Iranian still get an Iranian reading, although two yellow bus plates no longer do. For footage from one country, choosing that country is safer.

### 12.3 Public and taxi plates of Iran, one country per run

On 24 December 2026 the public (ع) and taxi (ت) plates of Iran became types of their own that count as read. The option for both countries together was removed, so the rows for it in the tables above are history. The code before and after this change ran on the same frames, threshold 0.75, with Iran chosen. These are counts, not a measured accuracy.

| Videos | Set up | Crossed | Read | Private | Public | Taxi | Partly read | Unknown format | No plate read |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Iran, 3 | Private plates only | 623 | 394 | 394 | 0 | 0 | 27 | 55 | 147 |
| Iran, 3 | All three types | 623 | 440 | 394 | 42 | 4 | 30 | 6 | 147 |

- No private plate changed. Only plates with ع or ت moved, from unknown format to read or partly read.
- Knowing the format also helps the reading: in four of these plates it removed a character too many or kept the place of a missing one.
- The 6 that stay unknown are plates cut or misread, and one blue plate with the letter ث.
- Three Yerevan videos with 127 crossings were run again with Armenia chosen. Every result was the same.

### 12.4 Approximate speed

Since 25 December 2026 the speed of a vehicle can be estimated from the movement of its plate. One line plates of both countries are 0.52 m wide. With the horizontal view angle of the camera, the width of the plate in the picture gives its distance, and its place in the picture gives the direction. The program looks for the steady movement that explains place and width in all views of the last 1.5 seconds together. The angle at which the plate is seen on a road that runs aside is taken into account, and views that do not fit, such as the plate of another vehicle, are left out.

The time a front and a rear wheel need to pass the same point of the road gives the speed from the known wheelbase, without the camera angle. This was compared for four cars in two phone videos from Yerevan.

| Car | Wheelbase | Speed from the wheels | Speed from the plate at 36 degrees |
| --- | --- | --- | --- |
| Toyota Prado | 2.79 m | 16.7 km/h | 17.1 km/h |
| Tesla Model 3 | 2.875 m | 13.8 km/h | 14.4 km/h |
| Mercedes GLS | 3.075 m | 16.6 km/h | 16.7 km/h |
| Lada Priora | 2.492 m | 13.5 km/h | 14.5 km/h |

- The angle of 36 degrees was chosen with the first two cars, so only the last two are an independent check. All four are slow. The two methods also look at slightly different moments, while the cars speed up or slow down. This is a first check and not a measured accuracy.
- The angle matters most. At 60 degrees the Prado would read about 11 km/h and at 20 degrees about 28 km/h.
- The view angle of the Iranian cameras is not known. With 10 degrees, a guess, speeds were 48 to 105 km/h with a middle value near 72, so the numbers look like a road, but they are not verified. The time between frames also comes from the file, which says 15 frames per second.
- A fast vehicle is seen in only 3 to 6 frames there. With speed on, 104 of 136 vehicles with a plate got a speed in parts of two Iranian videos, and 27 of 30 in parts of two Yerevan videos. The others stay empty: fewer than four views, two line plates, or a standard error above 15% and 3 km/h.
- In these parts every plate text and result was the same with speed on and off. In busy city traffic the extra search cost about 35 ms per frame on the development laptop.
- Limits: the camera stands still and is not tilted sideways, the lens has no strong distortion, and a vehicle that brakes hard within the 1.5 seconds gets a value in between. The speed is for information and not for enforcement.

### 12.5 Type and colour of the vehicle

Since 25 December 2026 each passage carries the type of the vehicle, light or heavy, and its colour. Light means cars, vans, pickups and motorcycles. Heavy means trucks, buses and minibuses.

The type comes from three signs whose weights add up: the look model, the classes the detector gave the vehicle over its frames, and for Iran the type of the plate. Of the 41 heavy vehicles in Iran whose plate type was read, 40 had a public plate, against 4 of 423 light ones. Below a chance of 70% the type stays empty. A motorcycle is taken from the detector alone, because the look model does not know them.

The type of 861 vehicles on all ten videos was judged by eye from their pictures and compared with the program.

| Videos | Vehicles | Heavy by eye | Heavy shown as light | Light shown as heavy | Left empty |
| --- | --- | --- | --- | --- | --- |
| Yerevan, 7 videos | 240 | 17 | 2 | 0 | 9 |
| Iran, 2019 | 51 | 25 | 1 | 1 | 5 |
| Iran, 16 January 2020 | 447 | 35 | 3 | 2 | 10 |
| Iran, 18 January 2020 | 123 | 9 | 1 | 0 | 6 |

- The weights were chosen with the same vehicles, so this is not an independent test. When the weights were fitted without the place that was then checked, 9 were wrong and 32 stayed empty.
- For the colour, 237 vehicles from Yerevan were labelled by eye, with two answers accepted where the eye could not decide, such as silver or white. The program gave 228 of them a colour, and 198 (87%) agreed. The rules below were chosen on the same vehicles.
- Blue sky mirrored in dark paint made black cars blue. In pictures with strong colours the model therefore gets the vehicle with 65% of its colour. The pale Iranian road cameras keep all of it, or blue pickups and yellow taxis would turn gray. How strong the colours of a camera are is measured in every frame.
- Of the 30 that did not agree, 16 were a mix up of white and gray (silver), and 5 were black cars shown as gray or blue. The colours of an overexposed video, such as the one of 18 January 2020, are doubtful.
- The Iranian road cameras are so pale that the model took many blue, yellow and red vehicles for white or gray. There the paint itself is now measured: when enough of the bodywork, or of the painted cab of a truck, differs from gray in the direction of yellow, red, green or blue, that is the colour. The model then only chooses between white, gray and black, and two limits on the brightness correct it. How strong the colours of a camera are is measured beside the vehicles, so that one large red truck does not change it. The cameras in Yerevan keep the earlier method, because there the new one made cars in the shade blue.
- 601 vehicles from the three Iranian videos were labelled by eye, some with two accepted answers. The table compares the earlier method with the present one.

| Iranian vehicles, colour by eye | Vehicles | Earlier: agreed, wrong, empty | Now: agreed, wrong, empty |
| --- | --- | --- | --- |
| Yellow, red, green or blue | 44 | 25, 13, 6 | 39, 5, 0 |
| White, gray or black | 515 | 475, 33, 7 | 482, 29, 4 |
| Between the two, such as a dark blue | 42 | 32, 9, 1 | 36, 6, 0 |

- The limits were chosen with the same vehicles, so this is no independent test either. When settings of this kind were chosen without the video that was then checked, 38 of the 44 colourful vehicles agreed instead of 25, and 474 of the 515 others instead of 475. So the gain is in the colourful vehicles. White, gray and black are about as good as before.
- Very dark red and dark blue can still show as gray in a pale camera, and a few white vehicles with a tint show a colour.
- In a black and white picture, as at night with infrared light, no colour is reported. This was not tried with a real night video.
- Two videos, one from Yerevan and one from Iran, were run frame by frame with and without this addition. All 71 passages had the same plate result.
- The model was trained on vehicles seen from the front. Few vehicles seen from behind were in these videos.

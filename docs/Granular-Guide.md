# Granular: cutting, arranging and sounding grains

This guide takes you from an empty Voiced window to a sound made of grains that you cut, chose, ordered, placed by hand and brought back as a lane you carry on working in. It is a walk through the real windows, so most of it is screenshots and what each control does. The code that does the same is at the end of each part and gathered in [In code](#13-in-code).

The material in every screenshot is a 22 second recording of wind in gusts. Any audio file does the same things.

## Contents

1. [What a grain is here](#1-what-a-grain-is-here)
2. [Setup](#2-setup)
3. [Capture: getting audio in](#3-capture-getting-audio-in)
4. [The player and the editor](#4-the-player-and-the-editor)
5. [Getting grains](#5-getting-grains)
6. [The Grains window](#6-the-grains-window)
7. [Create, recreate, regenerate](#7-create-recreate-regenerate)
8. [Arranging: the scatter](#8-arranging-the-scatter)
9. [The space: placing grains by hand](#9-the-space-placing-grains-by-hand)
10. [Choosing and ordering](#10-choosing-and-ordering)
11. [Back in Voiced](#11-back-in-voiced)
12. [Moving a sound's gestures: the contour](#12-moving-a-sounds-gestures-the-contour)
13. [In code](#13-in-code)
14. [Reference](#14-reference)
15. [Limits and first five minutes](#15-limits-and-first-five-minutes)

---

## 1. What a grain is here

A grain is a unit of any representation. In audio the plainest one is a short stretch of samples with a window over it. It is not the only one:

| A grain can be | Made by |
|---|---|
| A window of the source, a length long, a hop apart | the Grains window's "cut", or `FeatureExtractor` `OVERLAPPING_WINDOWS` |
| A piece that starts at an onset | `FeatureExtractor` `ONSET_PIECES` |
| A piece between quiet points | `FeatureExtractor` `QUIET_PIECES` |
| Any region you marked, found or drew | marks, any extractor that answers regions |
| A run of spectral frames | a scatter with `frame_size` set, which realizes each grain as frames |
| A piece of a contour | a `ContourTransformer` step on an ordered list |

Grains are carried in two ways. A **group of regions** (`Kakshya::RegionGroup`) is the plain form. A **list of segments** (`Kakshya::RegionSegment`) is the form the windows use: each segment is a span of the source that also carries values of its own, such as a number set by hand for a quantity or the grains it connects to. Those values travel with the grain through every operation, however often the grains are reordered, repeated or copied.

Granular is one pipeline of five verbs:

```mermaid
flowchart LR
    S["a sound"] --> CUT["cut<br/>windows, onset pieces,<br/>quiet pieces, regions"]
    CUT --> CHOOSE["choose<br/>order, keep, gather<br/>by what grains measure"]
    CHOOSE --> ORDER["order<br/>walk, shuffle, likeness,<br/>follow, interleave, repeat,<br/>mirror, thin, linked"]
    ORDER --> ARRANGE["arrange<br/>scatter through time<br/>and across outputs,<br/>or move the sound's gestures"]
    ARRANGE --> REAL["realize<br/>hear, render,<br/>a lane in Voiced"]
```

Each verb is one operation with a configuration you can see and change, so any stage can be swapped, repeated or left out. A grain is never reduced to a stretch of samples before its time: what a stage reads is what you chose to measure.

What makes the arrangement wide rather than a single dial:

- **Measures from any analyzer.** Grains are ranked, ordered, matched and placed by values from the energy, statistical, spectral and waveform analyzers, mixed, each with its own weight and direction (see [measures](#measures)).
- **Six things a scatter moves.** When each grain starts, how far it slides to continue what came before, which outputs it sounds on, its echoes, its envelope, and its own weight. Each is driven by one of eleven fields (a grain's place in the source, its length, how far it jumps from the grain before, a seeded draw, a rank by measures, and others) through one of three maps.
- **Hand placement that lasts.** A value set on a grain in the space outlasts every run, and the scatter's step for that quantity takes it.
- **Connections between grains.** Draw a line from one grain to another, and a walk, an order and the echoes follow the lines.
- **Many outputs.** Grains are placed round any number of outputs at equal power.
- **A sound's gestures moved to where an arrangement puts them.** Pitch, level and spectral shape of a sound follow what the grains did.
- **Realized as samples or as spectral frames.** With a frame size, overlapping grains are averaged by window energy so the level does not rise with how many overlap.

---

## 2. Setup

Granular's operations are not in the default registry, so a program that does not use them carries none. Add them once, hand the registry to Voiced, and offer the Grains window as a button.

```cpp
#include "MayaFlux/MayaFlux.hpp"
#include "MayaFlux/WorkflowIncludes.hpp"
#include "MayaFlux/Yantra/Workflows/Granular/GrainOperations.hpp"

void compose()
{
    auto registry = make_default_registry();
    Granular::add_operations(registry);

    Voiced::VoicedOptions options { .io = get_io_manager() };
    options.operations = std::make_shared<const OperationRegistry>(std::move(registry));
    options.explain = Granular::explain;
    options.views.push_back(Granular::GrainView::offer(get_scheduler(), get_buffer_manager()));

    auto voiced = store(std::make_shared<Voiced::VoicedWorkflow>(get_scheduler(), get_buffer_manager(), options));
    voiced->show();
}
```

- `GrainOperations.hpp` is its own include. `WorkflowIncludes.hpp` brings in `Grains.hpp` and `GrainView.hpp` but not this one.
- `add_operations` adds the scatter, the contour and the grain sorter, each for a group of regions and for segments.
- `options.explain` gives each value of those operations a note, shown under its name and beside its row.
- `GrainView::offer` makes the "grains" button that appears beside "apply" and "preview" in the operations window.
- Keep the workflow with `store(...)`. A workflow that is not kept is gone when `compose()` returns and its window stays empty.
- Granular needs Portal::Forma running, as every window here does.

---

## 3. Capture: getting audio in

Voiced opens empty. Its toolbar has play, stop, the two arrows that move through lanes, `+`, `-` and Render.

![Voiced with nothing in it](assets/granular/voiced-empty.webp)

*An empty Voiced. `+` opens a capture window, `-` removes the active lane.*

Press `+`. The Capture window opens.

![The capture window](assets/granular/capture-open.webp)

*Capture: on the left the sources, on the right how a file is loaded and how a source is captured, along the bottom the take.*

**The source list** shows each input channel, the audio buffers the engine has, and anything you open or offer. The two icons above it are "refresh" (list them again) and "open file", which asks for an audio file as often as you like. A file you open is added to the list under Audio. The wheel moves through a list that does not fit.

**Open file** sets how much of a file is loaded:

- `seconds` loads this many seconds of it, `x file length` loads this many times its length. 0 loads all of it. A value over the file's length loads it whole.
- `cut` shortens a longer file to the extent. `refuse` refuses a longer file and says why in the take line.
- The number is typed in place (Enter or leaving the field takes it, Escape drops it) and `/ 2`, `-`, `+` and `x 2` halve, step and double it.

![A file chosen](assets/granular/capture-file.webp)

*The file chosen, with the extent at 12 seconds. A source keeps its own settings, which show beside its name once they differ from a fresh one.*

**Settings of the chosen source** are those of a `Kriya::BufferCapture`: the mode (`transient` what arrived since the last frame, `accumulate`, `window` a window that advances by its hop, `circular`), how it is processed (`automatic`, `on capture`, `manual`) and a tag.

**The take** runs along the bottom. `record` starts a capture of the chosen input and reads `stop` while it runs. `one take` keeps everything heard as one stream, `each delivery` keeps a piece for every delivery the mode makes. `/ 2` and `x 2` set where a take stops by itself. `discard` drops what was held.

**Where a take goes.** Once a take is held, or when the chosen source is a stream, the destinations appear at the right of the take line:

| Button | Does |
|---|---|
| `add here` | adds the take to this Voiced as a lane |
| `new Voiced` | opens another Voiced window with the take in it |
| `replace` | on a window opened by a lane's "recapture": gives that lane the new take, keeping its name and taps |

A file chosen from the list needs no recording. Press `add here` and it is a lane.

![The first lane in the player](assets/granular/voiced-player.webp)

*The wind as a lane in the player.*

In code, the same flow is a `VoicedWorkflow::add`:

```cpp
const auto source = voiced->add(get_io_manager()->load_audio_bounded("res/wind.wav", 48000 * 30, true), "wind");
```

`load_audio_bounded` takes the most frames to load, so a long file is cut where you say.

---

## 4. The player and the editor

A lane is an audio file in the list, added with `+`, removed with `-` and reached with the up and down arrows. Taps, regions, curves and the selection are parts of a lane.

**The player** draws the lane's waveform, its regions and its play controls. Left of the waveform: the name, play, `recapture`, `loop`, `edit`, `vol` and the speed slider, and the upright slider that zooms the plots up and down. The waveform is coloured by where its energy lies: red below 250 Hz, green up to 4 kHz and blue above, with its RMS brighter inside its peaks. The Grains window uses the same colours when a grain is tinted by "spectrum".

| Gesture | Does |
|---|---|
| right drag on a plot | selects a stretch of time. A right press clears it |
| left press on a plot | sets where playing starts. A drag scrubs, heard as it moves |
| scroll | zooms time. Shift and scroll zooms the plot under the pointer up and down |
| middle drag | moves in time. Shift and middle drag moves that plot up and down |
| left press on a region or a grain | takes it and selects its frames, so playing plays it |
| Space, L, Z, 0 | play or stop, loop, zoom to the selection, show all |
| M, Delete | mark the selection, remove the taken region |
| E, F | editor, focus |
| `[` and `]` | move the selection's earlier or later edge to where the pointer last was |
| Enter, Backspace | apply the stack, drop the stack |
| Escape | closes the open menu, or else the last pane opened |
| 1, 2, 3 | show or hide the waveform, spectrogram and pitch |
| Page Up, Page Down | move through lanes that do not all fit |

**The editor.** Press `edit`, or E. The lane gains a spectrogram and a pitch plot, and the toolbar gains its tools. `player` turns it back. The selection, zoom, regions, curves and playback carry over.

![The editor](assets/granular/editor.webp)

*The editor: waveform, spectrogram and the pitch heard. Pitch is read by the SwiftF0 network when its weights are present, and the plot stays empty without them.*

Select a time with a right drag and the toolbar fills in:

![A selection in the editor](assets/granular/editor-selection.webp)

*5.2 to 9.6 seconds selected. `Mark` puts it in the lane's marked group, `Edit` opens the panel to make an edit from, `Actions` holds `Stack`, `Regions`, `Apply` and `Revert`, `Plots` holds the plots and the analysis sidebar, `operations` opens the operations window.*

| Button | Shows while |
|---|---|
| `Mark` (`Unmark`) | a time is selected |
| `Edit` | a time or a band is selected |
| `Focus` | the lane is zoomed in time |
| `Actions` | there is a selection, a drawn curve or a marked region |
| `Render` | always: opens the render pane (see [Back in Voiced](#11-back-in-voiced)) |

Marking makes a region:

![A marked region](assets/granular/editor-marked.webp)

*Marked: a region in the regions lane. A group of regions is one thing a grain list can be made from.*

The editor also draws curves for the spectral edits. Shift and left drag on the waveform draws a level curve, on the pitch plot the pitch wanted. These are rows of the stack and are not needed for grains.

---

## 5. Getting grains

From the editor there are two ways to grains, and they meet in the same place: a **list of grains** on the lane.

```mermaid
flowchart TB
    L["a lane in the editor"] --> OP["operations window"]
    L --> GB["'grains' button"]
    OP -->|"FeatureExtractor<br/>(the one that gives segments)<br/>ONSET_PIECES or QUIET_PIECES"| LIST["a list of grains<br/>shown as a lane"]
    GB --> GW["Grains window<br/>cuts windows: list 'grains'"]
    GW --> LIST
    LIST --> USE["'grains from' picks which list<br/>the Grains window works on"]
    USE --> ARR["arrange, hear, render"]
```

### 5.1 The operations window

Press `operations` in the toolbar. A window of its own opens.

![The operations window](assets/granular/ops-empty.webp)

*Nothing added yet. `add operation` lists every operation. The bar beside it shows what part of the lane the chain runs on: the whole, or the selection.*

- **add operation** turns the left side into every operation, under the headings Analyzer, Extractor, Sorter, Transformer and Custom. A press on a heading opens or folds it. Choosing one adds it and goes back. While adding, the pointer over an offer shows in full what it takes and gives.
- A class is listed once for **what it gives**, whatever data forms it takes. That is why `FeatureExtractor` is listed three times. One gives channels, one gives regions, one gives **segments**, which is grains. Point at each to read which. `ScatterTransformer`, `ContourTransformer` and `GrainSorter` appear once each, and run on whichever form they are given.
- The picked operations run in the order listed, on the left. `up`, `down` and `remove` act on the chosen one, whose configs are on the right, with a note under the name of each value you select.
- `pipeline`, `matrix` and `grammar` are what the picks are run as. They run the same way.
- `apply` runs the chain on the selection, or on all of the lane when nothing is selected, off the frame. The answer is held by what it is: channels become a new lane, regions become a group with a lane of its own, grains become a list with a lane of its own. A line beside the buttons says what happened.
- `preview`, lit while on, makes each run replace the lane the run before made. Turn it off and the last one stays.
- `results` opens a window on what the chosen step gave.
- `grains` opens the [Grains window](#6-the-grains-window) on the active lane.

### 5.2 Onset or quiet pieces as grains, no code

Add the `FeatureExtractor` that **gives segments**. Set `method` to `ONSET_PIECES` (cut at each onset into pieces that cover the signal) or `QUIET_PIECES` (cut at the quietest windows).

![A feature extractor giving segments](assets/granular/ops-extractor.webp)

*The extractor that gives segments, `method` set to `ONSET_PIECES`. The pane lists every setting of every method, and each method reads only its own: onset pieces read `onset_threshold`, `onset_fft_window_size` and `hop_size`; quiet pieces read `quiet_min_distance`, `window_size` and `hop_size`. A stereo source is cut wherever either channel is cut.*

Press `apply`.

![The grains arrive as a lane](assets/granular/voiced-onset-lane.webp)

*"FeatureExtractor found 124 grains" is said beside the buttons and a lane of that name appears under the regions. Each grain is one piece between two onsets, and is drawn in the lane in the colours of the waveform.*

Run it again with `QUIET_PIECES` and there is a second list:

![Two lists of grains](assets/granular/voiced-quiet-lane.webp)

*Two lists of the same name, one from onsets and one from quiet points. They are told apart by their order, which the Grains window numbers.*

Both ran on the whole lane because nothing was selected. With a time selected, grains are found inside it and put back in the lane's own frames.

### 5.3 A chain that arranges

The same window runs a whole chain. Cut by onsets, put the pieces in an order, scatter them:

![A chain of three operations](assets/granular/ops-chain.webp)

*`FeatureExtractor` (gives segments), `GrainSorter`, `ScatterTransformer`, the last chosen so its configs show. Each step is handed what the one before gave, with the sound it came from.*

![The chain applied](assets/granular/voiced-applied.webp)

*`apply` answered a new lane, "wind ScatterTransformer", under the original. The original is untouched.*

With the defaults, the sorter takes a random walk through the grains and the scatter lays them one every 25 milliseconds. Every number there is a setting. [Section 8](#8-arranging-the-scatter) and [section 10](#10-choosing-and-ordering) say what to change.

---

## 6. The Grains window

Press `grains`, or open a `GrainView` in code. Two windows open on the active lane: **Grains**, and **Grains, space**. On its first frame the window cuts the lane into windows when it has no grains.

![The Grains window as it opens](assets/granular/grains-open.webp)

*Grains. On the left the stage, on the right four panes: cut, arrange, selection and space.*

### The stage

Top to bottom:

1. The **source overview**, the whole source with the part shown. A press or a drag on it centres the view there, and the wheel zooms.
2. A **time ruler** and a **colour key** at its right end: what the grains' colours say (see [tint](#tint)).
3. The **source's waveform**, coloured by what each stretch holds.
4. The **strip of cuts**: every grain cut from the source, stacked where they overlap.
5. The **ribbons**. One runs from each cut grain to where the scatter lays it. A grain the scatter does not use is dim in the strip of cuts. A grain it uses twice has two ribbons. Ribbons that cross are grains that changed their order.
6. The **strip of laid grains**: what the scatter lays down, stacked the same way. Each grain is divided across the outputs it sounds on and as bright on each as it is loud there. Wide enough on screen, a grain is drawn as the window it sounds under, and otherwise as a block.
7. A **band for each output** with the samples it makes, coloured by the grain loudest at each moment.
8. A ruler and overview for what the scatter makes.

![Grains selected](assets/granular/grains-selected.webp)

*Eleven grains selected, at 8.0 to 8.4 seconds. They are lit in both strips and their ribbons are lit. The card between the strips shows the grain selected last under the window it is sounded with, and bars for its level on each output.*

**On the stage**

| Gesture | Does |
|---|---|
| point at a grain in either strip, or at an output band | brightens its ribbon and the grain it was cut from. Stands a card between the strips |
| left press on a cut grain | selects it. Shift adds it to the selection or takes it out |
| left press on a laid grain | selects it, takes it (it sounds, and grains are followed from where it lies) |
| left press where no grain lies | clears the selection |
| left drag along a strip | selects every grain it crosses. Shift adds to the selection |
| left press on the waveform | sets the frame that "follow" plays around |
| scroll | zooms the part pointed at about the pointer |
| middle drag | moves along it |

### The panes

Each pane is a list of values on the left, with the selected value shown large on its right, and buttons above. Press a value to select it. A number is scrubbed on its row or on the stage, and the stage also holds `half`, `double`, `reset` and `type`. An enum lists its names. A bool is a tick box. A note says what a value does, and appears beside its row while the pointer is over it. The wheel and the arrows move through rows that do not fit.

**cut**, beside the source.

| Value | Is |
|---|---|
| `grain seconds` | the length of each grain a cut makes, and of the window every voice sounds under. Changing it cuts again |
| `hop seconds` | the distance between the starts of the grains a cut makes. Changing it cuts again. "follow" starts a grain this often, and "hear" waits this long after the last grain before it loops |
| `stray seconds` | only for "follow": each grain is centred up to this far either side of the marked point |
| `voices` | how many grains can sound at once on each output, for hear, follow and pointing at a point in the space |
| `tint` | what colour says, see below |
| `grains from` | which list of the lane's grains is heard, drawn and scattered |

Buttons: `cut` makes the list named "grains" and `follow` sounds grains around the marked point.

**arrange**, beside the arrangement.

| Value | Is |
|---|---|
| `level` | the volume of every grain, taken from the lane's volume when the window opens |
| `speed` | how fast each grain reads the source. Where grains land stays as it is |
| `loop` | on: "hear" plays the arrangement round and round. Off: once |
| `scatter` | the whole scatter configuration, steps added and removed in place. See [section 8](#8-arranging-the-scatter) |

Buttons: `hear` and `render`. Level, speed and loop are the window's own. Nothing here moves Voiced's playback.

**selection**, between the arrangement and the space.

| Value | Is |
|---|---|
| `selected` | how many grains of the list are selected |
| `cut` | where the first selected grain was cut from and how long it is, or the stretch they all cover |
| `laid` | how often the scatter uses the selected grains, and where the first lands |
| `levels` | the first selected grain's level on each output |
| `measures` | its value of each measure of the space |
| `connect to nearest` | how many nearest grains `connect nearest` connects each selected grain to |

Buttons: `hear` (up to eight of the selected sound), `follow here`, `connect nearest`, `walk`, `disconnect`, `release`, `keep`, `drop`, `clear`. Each is explained where it belongs below.

**space**, below them: what places grains in the space window. See [section 9](#9-the-space-placing-grains-by-hand).

### Tint

`tint` chooses what a grain's colour says, in the strips and in the space:

| Tint | Colour says |
|---|---|
| `PLACE` | where in the source it was cut from, along a ramp from deep blue to pale pink, brighter for a louder grain |
| `SPECTRUM` | what its stretch holds, in the colours of the waveform |
| `USES` | how many times the scatter uses it. None is dim, brighter for a louder grain |
| `FIRST_MEASURE` | its rank by the first measure of the space's settings |
| `SECOND_MEASURE` | its rank by the second |

![Tinted by spectrum](assets/granular/tint-spectrum.webp)

*`SPECTRUM`. Grains take the colours of the waveform above, so red grains are low and blue grains are high.*

![Tinted by how often a grain is used](assets/granular/tint-uses.webp)

*`USES`. Grains the scatter does not lay down are dim. A grain used several times steps up the ramp.*

![Tinted by the first measure](assets/granular/tint-measure.webp)

*`FIRST_MEASURE`, here the rank of each grain's RMS. Loud grains are pale, quiet grains deep blue.*

### Hearing

`hear` sounds the scatter of the list through the pool of voices, each grain under its own envelope, round and round while `loop` is on and once while it is off. It sounds again from the start whenever a setting changes, so you hear an edit as you make it. Outputs past the lane's are folded onto its outputs at equal power. Press it again to stop. It stops itself at the end of a once-through.

![Hearing the arrangement](assets/granular/grains-hearing.webp)

*`hear` lit. The marker on the waveform is the grain sounding now.*

`follow` is different: it sounds a grain every hop seconds, each centred within `stray seconds` of the point a press on the waveform set. It does not read the scatter.

---

## 7. Create, recreate, regenerate

### Create

Grains come from one of three places:

- **The cut.** `cut` makes windows of the source, `grain seconds` long and `hop seconds` apart, as the list named "grains" in place of the one before, and uses that list. The window does this itself on its first frame when the lane has no grains.
- **An operation.** An extractor in the operations window makes a list per run, named for the operation. See [5.2](#52-onset-or-quiet-pieces-as-grains-no-code).
- **The window itself.** `keep`, `drop` and `walk` below each make a list.

All of them are lists on the lane, and Voiced draws each as a lane under the regions, so you see them next to the waveform.

![Lanes of grains in Voiced](assets/granular/voiced-lanes.webp)

*Voiced with the lists "grains" and "walk" under the regions. A left press on a grain in these lanes takes it, and the Grains window works on the list the grain is of.*

`grains from` picks the list the window works on. Its value is the list's number in the order the lane holds them, so the first list is 0.

![Working on a list of onset pieces](assets/granular/grains-onset-list.webp)

*The same window on the 124 onset pieces. The strip of cuts shows pieces of every length, ribbons run to where the scatter lays them, and the arrangement is of pieces, not of windows.*

### Recreate

- Change `grain seconds` or `hop seconds`. The list named "grains" is cut again at once. If it is the list used, the strips redraw. If you are working on another list, that list stays as it is and "grains" is made new beside it.

![Cut again at 0.25 seconds](assets/granular/grains-recut.webp)

*Cut again at 0.25 seconds a grain, 0.125 apart: 176 grains where there were 552. The scatter's steps are the same, so the arrangement is of longer grains.*

- Press `cut`. The list "grains" is made again and used.
- Change the list under `grains from` and nothing is lost: the lists stay on the lane.

### Regenerate

A draw is seeded. The same seed repeats it, and another seed is another arrangement.

- A step whose field is `DRAWN` has a `seed`. `GrainSorter` has a `seed` for `WALK`, `SHUFFLE`, `THIN` and `LINKED`. Change it and the arrangement is made again.
- `walk` draws its own turns each time you press it, so pressing it again is a new walk.
- `render` again, with other settings, is a new lane.

![A walk, pressed again](assets/granular/voiced-walk-again.webp)

*A second walk replaces the list named "walk". Each walk draws its own turns.*

### Keep and drop

Select grains on the stage or in the space, then:

- `keep` makes a list of them, named "selection", in place of one of that name, and uses it. The selection is cleared.
- `drop` makes a list of all the others, named "remaining".

Neither makes a list when it would be empty.

![A list kept](assets/granular/grains-kept.webp)

*Sixty grains kept: the window now works on 60, and the lane gained a list "selection".*

![The lane after keeping](assets/granular/voiced-kept.webp)

*The "selection" list as a lane under "grains". The window's `grains from` now points at it.*

---

## 8. Arranging: the scatter

The scatter takes grains in the order they come and lays them out. It is a table with one row for each grain sounded, and each **step** moves one thing in that table by a value it gives every row. Before any step the grains are joined end to end, at level 1 on every output, under a Hann window.

```mermaid
flowchart LR
    G["grains in their order"] --> T["table: one row each<br/>start, weight, level per output, envelope"]
    T --> ST1["step 1"]
    ST1 --> ST2["step 2"]
    ST2 --> ST3["step n"]
    ST3 --> R["the table, laid out"]
    R --> SND["overlap added into each output"]
    subgraph STEP["one step"]
        direction LR
        Q["quantity<br/>what it moves"]
        F["field<br/>a number 0 to 1 per row"]
        M["map<br/>field to value"]
        F --> M --> Q
    end
```

When the window opens, the scatter is three steps. The first spaces grains by the rank of their RMS between 5 and 120 milliseconds, the second weighs them by the rank of their spectral centroid between 0.4 and 1.6, and the third sets each grain's envelope by where it lies in the source. Each of those is yours to change.

### Steps in the pane

Open `scatter` under "arrange". Under it are `outputs`, `shape`, `frame_size`, the window used when something measures grains, and `steps`. A list of steps shows `add`, and each step shows `remove`. A step shows only the values its field and map read.

| Setting | Is |
|---|---|
| `outputs` | channels of the answer. 0 is as many as the source has. Output n sounds source channel n, round the source's channels |
| `shape` | every grain's envelope before a `SHAPED` step, as weights over its own length |
| `frame_size` | 0, or 64 to 2048 in powers of two. With a size each grain is a run of spectral frames laid at its row's start and the answer is their inverse transform, overlap added in the spectral domain, so grains laid over one another are averaged by window energy and the level does not rise with how many overlap |
| `window_size`, `hop_size`, `channel` | read only when a step measures grains |

### What a step moves

| Quantity | Moves | The value is |
|---|---|---|
| `SPACED` | when each row starts | seconds from the row before it. The first starts at 0 |
| `SPLICED` | each row's start | a distance in seconds, either way, within which the start slides to where the grain best continues what the rows before it laid |
| `SPREAD` | where each row sounds | a place round the outputs, 0 to 1 once round, equal power between neighbours |
| `TRAILED` | echoes | the seconds between a row and its echoes. `echoes` of them, each `decay` times the one before. A grain that connects to others sounds again as those grains in turn, and one that connects to none as itself |
| `SHAPED` | each row's envelope | 0 to 1, where the envelope's middle falls in the row, from a sharp attack to a swell |
| `WEIGHED` | each row's weight | 1 for the grain as it is, 0 for none of it. A `TRAILED` step after it lowers the echoes from it |

### Where the value comes from: the field

A field is a number from 0 to 1 for each row, read from the table as the steps before it left it:

| Field | Is, for a row |
|---|---|
| `TURN` | its turn among `values`, so a palette takes them round and round |
| `ROW` | its place in the table, 0 for the first, 1 for the last |
| `PLACE` | where its grain lies in the sound, 0 at the start, 1 at the end |
| `DURATION` | its grain's length, 0 shortest, 1 longest |
| `DISPLACEMENT` | how far its grain lies in the sound from the grain of the row before, as a share of the furthest such jump |
| `NOVELTY` | how far its grain measures from the grain of the row before, as a share of the furthest such step |
| `PERCENTILE` | its grain's rank by the measures among the rows, 0 for the least |
| `RECURRENCE` | how many rows before it read the same stretch, as a share of the most any row has |
| `DRAWN` | drawn by `draw`, seeded, so a seed repeats it |
| `START` | its start, as a share of the latest |
| `GAP` | the time to the next row's start, as a share of the widest |

`NOVELTY` and `PERCENTILE` read `measures`. `DRAWN` reads `draw` (any of `Kinesis::Stochastic::Algorithm`, such as `UNIFORM`, `EXPONENTIAL` or `BROWNIAN`) and `seed`.

### How the field becomes a value: the map

| Map | Does |
|---|---|
| `LINEAR` | `low` at 0 to `high` at 1. `low` above `high` turns it round |
| `EXPONENTIAL` | `low` to `high` by equal ratios, for spacings and delays. Both above 0 |
| `PALETTE` | one of `values`, the field cut into as many equal parts, the first at 0 |

A grain with a value of its own for the quantity (see [the space](#9-the-space-placing-grains-by-hand)) takes that value in place of what its field and map give.

### Measures

Everything that ranks, matches or places grains reads a list of measures. A measure is one analyzer and one of its methods, with a `weight` above 0 and a `direction`, and several are mixed as standard scores by their weights. A descending measure counts against.

| Analyzer | Methods |
|---|---|
| Energy | `RMS`, `PEAK`, `SPECTRAL`, `ZERO_CROSSING`, `HARMONIC`, `POWER`, `DYNAMIC_RANGE` |
| Statistics | `MEAN`, `VARIANCE`, `STD_DEV`, `SKEWNESS`, `KURTOSIS`, `MIN`, `MAX`, `MEDIAN`, `RANGE`, `PERCENTILE`, `MODE`, `MAD`, `CV`, `SUM`, `COUNT`, `ENTROPY`, `ZSCORE` |
| Spectral | `TOTAL_POWER`, `CENTROID`, `FLUX` |
| Waveform | `LEVEL`, `CROSSING_RATE`, `PERIODICITY`, `PERIOD`, `FREQUENCY`, `PEAK`, `DC_OFFSET`, `CREST_FACTOR`, `HARMONICITY`, `LEVEL_CHANGE`, `PERIOD_CHANGE` |

Spectral and waveform measures need a graphics device, and a spectral window is a power of two up to 2048. In a pane only the analyzer and its method are shown for each measure, with weight and direction where they are read.

### Recipes

**A cloud.** Independent onsets, a wandering place round two outputs, crowded grains with sharp attacks.

```cpp
Granular::ScatterStep spacing;
spacing.field = Granular::ScatterField::DRAWN;
spacing.draw = Kinesis::Stochastic::Algorithm::EXPONENTIAL;
spacing.map = Granular::ScatterMap::EXPONENTIAL;
spacing.low = 0.002;
spacing.high = 0.08;

Granular::ScatterStep wander;
wander.quantity = Granular::ScatterQuantity::SPREAD;
wander.field = Granular::ScatterField::DRAWN;
wander.draw = Kinesis::Stochastic::Algorithm::BROWNIAN;
wander.map = Granular::ScatterMap::LINEAR;

Granular::ScatterStep crowded;
crowded.quantity = Granular::ScatterQuantity::SHAPED;
crowded.field = Granular::ScatterField::GAP;
crowded.map = Granular::ScatterMap::LINEAR;

view->scatter()->outputs = 2;
view->scatter()->steps = { spacing, wander, crowded };
```

![A cloud over two outputs](assets/granular/grains-cloud.webp)

*The 124 onset pieces as a cloud. The ribbons fan out to a dense cluster of onsets from 2 milliseconds to 80 apart, and the two bands under it are two outputs that do not carry the same thing.*

The space shows the same grains with the axes by measures:

![The cloud in the space](assets/granular/space-cloud.webp)

*The same list in the space, placed by measures.*

**Echoes.** Add a `TRAILED` step.

```cpp
Granular::ScatterStep echo;
echo.quantity = Granular::ScatterQuantity::TRAILED;
echo.values = { 0.18 };
echo.echoes = 4;
echo.decay = 0.6;
view->scatter()->steps.push_back(echo);
```

![Four echoes each](assets/granular/grains-echoes.webp)

*Every grain gained four echoes 0.18 seconds apart, each 0.6 of the one before. The strip of laid grains is longer and the ribbons far more numerous.*

**Spectral frames.** Set `frame_size` to 512.

![Grains as spectral frames](assets/granular/grains-frames.webp)

*Each grain realized as a run of spectral frames. Grains laid over one another are averaged by window energy, so the level does not rise with how many overlap.*

**A sweep over four outputs.** A fixed spacing, `SPREAD` by `ROW` so the grains move once round the outputs from the first to the last, and `WEIGHED` by the rank of each grain's RMS.

```cpp
Granular::ScatterStep spaced;
spaced.values = { 0.03 };

Granular::ScatterStep sweep;
sweep.quantity = Granular::ScatterQuantity::SPREAD;
sweep.field = Granular::ScatterField::ROW;
sweep.map = Granular::ScatterMap::LINEAR;

Granular::ScatterStep weigh;
weigh.quantity = Granular::ScatterQuantity::WEIGHED;
weigh.field = Granular::ScatterField::PERCENTILE;
weigh.map = Granular::ScatterMap::LINEAR;
weigh.low = 0.3;
weigh.high = 1.8;
weigh.measures = { RegionMeasure {} };

view->scatter()->outputs = 4;
view->scatter()->steps = { spaced, sweep, weigh };
```

![A sweep over four outputs](assets/granular/grains-sweep.webp)

*Four bands, one per output. The sound begins on the first and travels round to the last. The strip of laid grains is dense because the spacing is 30 milliseconds against grains of 80.*

**Settling onto what came before.** A `SPLICED` step with a few milliseconds lets each grain slide to where it best continues what the rows before laid. Use `values = { 0.004 }` and leave the rest as it is. With 0 the grains stay joined where they are.

Other couplings worth trying, each a step or two:

- `SHAPED` by `GAP`, a swell for a grain with room and a sharp attack for a crowded one.
- `SPREAD` by `START`, which sweeps the outputs over time instead of by row.
- `SPACED` by `NOVELTY`, a longer gap before a grain that is unlike the one before it.
- `WEIGHED` by `RECURRENCE`, a stretch read again and again grows fainter or stronger.
- A `PALETTE` of `values` by `TURN`, which staggers spacings in a repeating pattern.

---

## 9. The space: placing grains by hand

The second window, **Grains, space**, is a point for each grain of the list.

![The space as it opens](assets/granular/space-open.webp)

*A point for each grain in a box, each in the colour its tint gives. The names at the edges say what each axis is placed by.*

By default each axis is placed by a quantity the grain owns: across by `SPACED`, up by `WEIGHED`, in depth by `SHAPED`, and the scatter is the three steps from section 8. A grain's point stands where the scatter puts it for that quantity, and a drag writes a number to the grain.

### The axes

The space pane has a button for each axis (`across: own SPACED`, `up: own WEIGHED`, `depth: own SHAPED`) and `as stage`. A press on an axis button binds it to the next quantity in the order `SPACED`, `SPLICED`, `SPREAD`, `TRAILED`, `SHAPED`, `WEIGHED`, and after the last to the **measures**, where the first measure places the axis across, the second up and the third in depth. With fewer measures, up is the grain's order, and depth is where it lies in the source.

Where an axis is a quantity, a point stands from one edge to the other across that quantity's span:

| Quantity | Spans |
|---|---|
| `SPACED`, `SPLICED`, `TRAILED` | 0 to two grain lengths |
| `SPREAD`, `SHAPED` | 0 to 1 |
| `WEIGHED` | 0 to 2 |

A grain with no value of its own stands where the scatter currently puts it, or at the low edge when the scatter has none for that quantity. Two axes bound to one quantity both write it, so give each its own.

The space pane also holds the measures that place grains (their analyzer and method, a window and hop in samples, a channel), `depth`, `as stage`, and for each axis `across by hand`, `up by hand` and `depth by hand` with its quantity.

![Axes bound to quantities, in the stage's tint](assets/granular/space-rebound.webp)

*Across by `SPREAD`, up by `WEIGHED`, depth by `SPACED`.*

### Reading a grain

Point at a point and it sounds its grain, and stands up to five **cards** facing the eye beside it: the grain pointed at and those nearest it, each with its number, its place in the source and its samples drawn small. The cards stand only where the space has depth.

![Pointing at a grain](assets/granular/space-pointed.webp)

*A grain with its four nearest. Each card says its number and where in the source it lies: 208 at 8.32 seconds. The ring round the point, with a port on a line beside it, is the handle a connection is drawn from.*

### Moving a grain

| Gesture in the space | Does |
|---|---|
| point at a point | sounds its grain. Stands cards, and a ring with a port |
| left press on a point | takes it: selects it, and sounds it. Shift adds it to the selection or takes it out |
| left press where no point lies | clears the selection |
| left drag from a point | moves it. On an axis bound to a quantity, writes the value that place stands for to the grain as its own, so the scatter's step takes it and it outlasts every run |
| Shift and left drag from a point | on an axis a measure places, **hands the grain over** to where it is put. It stays there whatever the measure says |
| left drag from the port, or Ctrl and left drag from a point, to another point | connects the two |
| left drag across empty space | draws a rectangle and selects the grains inside it. Shift adds to the selection |
| middle drag | turns the space about its middle, while it has depth. Shift and middle drag moves the middle with the eye |
| scroll | goes nearer or further, while the space has depth |

![A grain moved by hand](assets/granular/space-moved.webp)

*Grain 300 dragged to the right, out of the sheet the others lie in. The across axis is bound to `SPREAD`, so the drag wrote 0.9, a place round the outputs, to the grain.*

![The stage after moving it](assets/granular/grains-moved.webp)

*The same grain on the stage, selected, with its card. The selection pane reads its levels on the two outputs as 0.95 and 0.31, which is the place 0.9 round two outputs, and says it is laid five times: itself and four echoes, because the scatter still holds the echo step from above. Its ribbons fan out to every laid copy.*

Where a measure places the axis, a drag only moves the grain from the measure's place, which changes no sound; handing it over with Shift fixes it where it is put. `release`, in the selection pane, lets go of both: how far grains were moved, where they were handed to, and the values they own for the quantities the axes are bound to, which the scatter's steps give them again.

### As stage

`as stage` makes the space the **sound field**: a grain's place round the outputs (`SPREAD`) is the angle it stands at, its weight (`WEIGHED`) the distance from the middle, with the whole span 0 to 2 across a radius, and its spacing (`SPACED`) its place in depth. Rings mark the weights 1 and 2, and a spoke stands at each output. Dragging a grain writes those three values to it.

![The space as the sound field](assets/granular/space-stage.webp)

*As stage, over the four outputs set for the sweep. A spoke at each output and rings at weights 1 and 2. The grains stand where they sound.*

![The sweep as the sound field](assets/granular/space-sweep.webp)

*Grains swept round four outputs and weighted by loudness.*

### Flat

Turn `depth` off and the window lies flat and faces the eye. Placement in depth and the cards go, and nothing about sound changes.

![The flat space](assets/granular/space-flat.webp)

*`depth` off. Across and up only.*

### Connections

A **connection** is a line from one grain to another, kept on the grain as the stretch the other grain covers. It holds wherever the grains are reordered, repeated, kept or copied.

- Draw one: a drag from the ring's port, or Ctrl and drag from a point, onto another point. Connecting twice changes nothing.
- `connect nearest` connects each selected grain to the grains nearest it by the space's measures, standardised so a measure in larger units does not outweigh the rest. `connect to nearest` says how many. It needs the grains measured, so it does nothing in the first moments after a cut.
- `disconnect` takes the connections of the selected grains away.
- Connections are drawn as lines, dim where they leave and bright where they reach, and thicker for selected grains.

![Connected to the nearest](assets/granular/space-connected.webp)

*Forty selected grains each connected to their two nearest.*

Three things read connections:

| Reads them | How |
|---|---|
| `walk` | a new list, up to 64 grains, from the first selected, each next grain drawn among the grains the last connects to. A grain that connects to none ends the walk |
| a `LINKED` `GrainSorter` | the same walk as an order, in a chain |
| the `TRAILED` step | sounds a grain again as the grains it connects to, in turn |

### Walking

`walk` makes a list named "walk", in place of one of that name, and uses it. Each press draws its own turns.

![Connected grains, walked](assets/granular/grains-walk.webp)

*The window after a walk.*

![The walk in the space](assets/granular/space-walk.webp)

*A walk lists only the grains it reached.*

![The walk in Voiced](assets/granular/voiced-walk.webp)

*The list "walk" is a lane under "grains", with a mark at each grain it reached.*

A walk is as long as the connections reach. Connect more grains, with a higher `connect to nearest`, and it goes further.

![Connected grains on the stage](assets/granular/grains-connected.webp)

*Forty grains selected and connected, on the stage.*

---

## 10. Choosing and ordering

Choosing and ordering are operations on a list of grains. In the window they are `keep`, `drop`, `walk` and the `grains from` list. In the operations window they are `RegionSelector`, `RegionKeySorter` and `GrainSorter`, which you put between a cut and a scatter.

### Choosing: RegionSelector

`RegionSelector` reads `measures` and does one thing with them:

| Method | Does |
|---|---|
| `ORDER` | orders the grains by the weighted sum of their scores, ascending. A descending measure counts against |
| `WITHIN` | keeps the grains whose every value lies between `low` and `high` |
| `NEAREST` | orders them by weighted distance to `target` values, nearest first |
| `CLUSTER` | groups alike grains by k-means over the weighted scores, `clusters` of them, each cluster's grains together |

`RegionKeySorter` orders by values set on each grain, such as `own_value(quantity)`.

### Ordering: GrainSorter

`GrainSorter` puts the grains in a sequence with repeats and gaps. Its answer is the grains copied whole in the order made, each as many times as the order takes it.

| Order | Makes |
|---|---|
| `WALK` | `count` draws by one of `SEQUENTIAL`, `ROUND_ROBIN`, `RANDOM` or `WEIGHTED` by the measures |
| `SHUFFLE` | every grain once, in an order drawn uniformly among all orders |
| `LIKENESS` | from the first grain, each next one the nearest to the last in measure space: a path of alike grains. With `revisit` a grain may come again, though never twice in a row |
| `FOLLOW` | from the sound's start, each next grain the one that measures nearest the stretch it would cover |
| `INTERLEAVE` | the clusters a `RegionSelector` `CLUSTER` gave, one grain from each in turn |
| `REPEAT` | each grain `repeats` times, or between 1 and `repeats` as the measures score it |
| `MIRROR` | the sequence, then back again without repeating the turn |
| `THIN` | every `stride`-th grain, each then kept with probability `keep` |
| `LINKED` | from the first grain, each next drawn among the grains the last connects to |

`seed` repeats the draws of `WALK`, `SHUFFLE`, `THIN` and `LINKED`. `LIKENESS`, `FOLLOW` and a `WEIGHTED` walk need `measures`. `LINKED` needs none and no container, because the connections are on the grains.

Sorters chain into one another: a walk then a repeat then a thin is three of them. A scatter or a contour then lays the result out.

### An ordered arrangement, no code

In the operations window add, in this order, the `FeatureExtractor` that gives segments, a `GrainSorter`, then the `ScatterTransformer`. This is what [5.3](#53-a-chain-that-arranges) did with the defaults. Choose the sorter, set `method` (`SHUFFLE` needs no measures) and the configs of the scatter, then `apply`.

---

## 11. Back in Voiced

Everything the Grains window does is on the lane, so there are three ways back.

### Render

`render` in the arrange pane sounds the scatter offline, off the frame, and gives the stream to keep. It arrives as a **new lane** named for the source and `ScatterTransformer`.

![A rendered arrangement as a new lane](assets/granular/voiced-rendered.webp)

*The cloud of onset pieces, rendered. The new lane is a stream like any other, with its own spectrogram and pitch, and the original is untouched.*

From here carry on in Voiced: select in it, mark it, edit it, make taps over it, or send it back through `grains` to cut it again. A rendered lane is again a source for grains.

### Arrange from the regions pane

Grain lists are lanes, and the regions pane runs operations on them. Open `Actions`, then `Regions`. Its values:

| Value | Is |
|---|---|
| `on` | none, one of the lane's groups, or one of its lists of grains. The number is the place in that order |
| `each` | one run for each grain or region, else one run on all of them joined |
| `in_place` | write channels an operation answers over the stretch each came from |
| `overlap_add` | when not in place, the pieces of grains that overlap are summed where they lie, the rest joined one after another |
| `crossfade` | frames blended or tapered at each end of a piece |

![The regions pane over a list of grains](assets/granular/voiced-regions-grains.webp)

*A walk of six grains run through a scatter from the regions pane. The new lane lays the six over one another, and the regions row of the result shows where each grain landed.*

Its `operations` button opens an operations view of its own ("Operations on regions"), whose `apply` runs on the list chosen under `on`.

![The regions pane's own operations](assets/granular/ops-regions.webp)

*The scatter, picked in the regions pane's own operations window. The toolbar's `operations` is left to the selection or the whole lane.*

Grains answered by an operation become a list. Channels are placed as a lane. When an operation reports where each piece came from, the pieces become a lane with a region over each.

![The regions pane](assets/granular/regions-pane.webp)

*The regions pane over a marked region, which is `on` 1.*

### Render to a file

`Render` in the toolbar, or `render` in the regions pane, opens the render pane, the one view every render is made from. It renders the regions of the chosen group, the lanes you tick, the taps as they sound, or records what the engine plays.

![The render pane](assets/granular/render-pane.webp)

*The render pane. `file` and its codec, bit depth and tags; `shaping` (loop count, normalize, fades, tail); `regions` (`overlap_add`, `crossfade`); the ticks for each lane; and `recording`.*

### The stack

Curves drawn on the waveform and pitch, and edits made from `Edit`, are rows of the stack. `Apply` renders them into a new lane and the stack stays for a longer prefix to be applied next.

![The stack](assets/granular/stack-pane.webp)

*A level curve drawn over the first four seconds, waiting as a row of the stack.*

---

## 12. Moving a sound's gestures: the contour

The scatter moves grains. The contour does the other thing: it measures the sound and the grains in their order, and moves the sound's **gestures** to where the arrangement puts them. The samples stay where they are and what they do moves.

A `ContourTransformer` takes grains in the order they are arranged and, for each step, gathers what it measured over them end to end and moves the sound so that, from its start, it measures what the grains did.

| Quantity | Moves |
|---|---|
| `DYNAMICS` | each window's level, by a factor, a curve on each sample's magnitude that keeps the level, and a factor again |
| `PITCHED` | each window's pitch, as a ratio, in one of four moves (below), each window keeping its level |
| `PROJECTIONS` | each window's power onto rows by an exponential tilt, matched exactly. With none given it takes the spectral analyzer's total, first moment and one row per band |

`PITCHED` applies its ratio in one of four ways:

| `pitched_move` | Does |
|---|---|
| `PERIODS` | periods overlap added at the new spacing. Resonances stay where they are |
| `RESAMPLED_WINDOWS` | each window read at the ratio where it was. Resonances move with the period |
| `SCALED_BINS` | every bin carried to its frequency times the ratio. Resonances move with the partials |
| `PERIODIC_SHARE` | what repeats at the period raised or lowered against the rest, their summed energy kept |

`amount` is how far: 0 leaves the sound, 1 matches the grains, above 1 goes past them and below 0 goes the other way. `measures` are what is matched, and any analyzers and methods may be mixed. A `DYNAMICS` step bounds its move by `most_factor` and `most_curve`, a `PITCHED` step by `most_octaves`.

In the operations window it is the same chain: the extractor that gives segments, a sorter, then the `ContourTransformer`.

![Cut, shuffled, then contoured](assets/granular/ops-contour-chain.webp)

*The extractor, a `GrainSorter` set to `SHUFFLE`, and the contour chosen.*

![The contoured lane](assets/granular/voiced-contour.webp)

*`apply` answered a new lane, as long as the original, its swells moved to where the shuffled order of grains put them.*

---

## 13. In code

Everything above is a view of an operation, so each step has a call. The windows are one way to work with the same things.

### Grains as one chain

`Granular::Grains` builds a grammar of the stages from a sound, checks each as it is added, and runs it. From a sound the first stage cuts (`cut`, `windows`), then any number choose and order (`select`, `select_by`, `sort`, `order`), and one sounds (`contour`, `scatter`, `joined`, `spaced`), after which nothing is added. A stage out of that order throws where it is added.

```cpp
const auto stream = get_io_manager()->load_audio_bounded("res/wind.wav", 48000 * 30, true);
const std::shared_ptr<Kakshya::SignalSourceContainer> sound = stream;

FeatureExtractorConfig onsets;
onsets.method = ExtractionMethod::ONSET_PIECES;

Granular::GrainSorterConfig shuffled;
shuffled.method = Granular::GrainOrder::SHUFFLE;
shuffled.seed = 7;

const auto made = Granular::SegmentGrains(sound).cut(onsets).order(shuffled).scatter(cloud).to_stream();
voiced->add(made, "cloud");
```

`cloud` is the `ScatterTransformerConfig` of the recipe in [section 8](#8-arranging-the-scatter). `SegmentGrains` carries each grain as a segment, with its own values and connections. `Grains` carries them as regions of a group.

| Call | Gives |
|---|---|
| `.found()` | the grains the stages before the sounding one leave, with the sound and every record |
| `.to_stream()` | every stage run, as a `DynamicSoundStream` at the sound's rate |
| `.to_container()` | the same as a `SoundFileContainer`, as `\| Audio` takes it |
| `.to_stream_async(work, done)` | `to_stream` on a thread of its own. `work` is a `Parallel::AsyncGroup<>` that keeps the run, and `done` receives the stream on that thread |
| `.grammar()` | the stages as a `ComputationGrammar`, each pinned to its operation |

```cpp
const auto pieces = Granular::SegmentGrains(sound).cut(onsets).found();
std::cout << pieces.data.size() << " onset pieces\n";

const auto joined = Granular::Grains(sound).windows(4800, 4800).select().joined().to_container();
```

`select()` with no config orders by RMS, quietest first, and `joined()` lays the grains end to end, each whole and unshaped. `spaced(seconds)` lays one every `seconds`, overlapping where they are longer, under a Hann window by default.

Every run builds its operations anew, so one `Grains` may run on several threads at once.

```cpp
auto work = std::make_shared<Parallel::AsyncGroup<>>();
Granular::SegmentGrains(sound).cut(onsets).order(shuffled).spaced(0.05).to_stream_async(work,
    [](std::shared_ptr<Kakshya::DynamicSoundStream> made) {
        std::cout << made->get_num_frames() << " frames\n";
    });
```

### From a lane

A lane's grains are in `source->grains`, a vector of a name and a list of segments, and `VoicedWorkflow::apply_operation` takes a list. The regions pane's picked chain runs on whichever list `chosen_grains` names:

```cpp
source->chosen_grains = list;
auto ops = voiced->open_regions_operations();
ops->add(size_t { 23 });
voiced->apply_operation(source->chosen_grains, false, false, 0, false);
```

`ops->add(size_t)` takes the place of an operation in `ops->offered()`. `ops->add("ScatterTransformer")` takes the first of a name, which prefers a form that takes channels.

### The Grains window from code

`GrainView` is the window, and every control has a call. Its calls change the lane another view may be drawing, so they belong to the thread windows are drawn on. Call them from a frame callback.

```cpp
auto view = store(std::make_shared<Granular::GrainView>(get_scheduler(), get_buffer_manager(), source,
    [voiced](std::shared_ptr<Kakshya::DynamicSoundStream> made, std::string name) {
        voiced->add(std::move(made), std::move(name));
    }));

view->set_grain(0.12, 0.06);
view->cut();
```

After a cut, wait a frame or two before calls that need the grains measured, such as `connect_nearest`.

| Window | Call |
|---|---|
| cut | `set_grain(seconds, hop)`, `cut()`, `grains()`, `use(list)`, `follow(on)` |
| arrange | `scatter()` (a shared `ScatterTransformerConfig`, edits are heard as edits on the pane are), `hear(on)`, `hearing()`, `render()` |
| select | `select(numbers)`, `selected()`, `select_within(a, b, more)`, `keep(selected)` |
| space | `browse()` (the measures that place), `bind(axis, quantity)`, `bound(axis)`, `as_stage(on)`, `set_depth(on)`, `tint_by(tint)`, `spot(number)`, `point_at(number)` |
| by hand | `move(number, to, hand)`, `release(numbers)` |
| connect | `connect(from, to)`, `connect_nearest(numbers, count)`, `disconnect(numbers)`, `walk(from, count)` |

A number set on a grain by hand is a value of the segment:

```cpp
view->bind(0, Granular::ScatterQuantity::SPREAD);
if (const auto list = view->grains(); list && !list->empty()) {
    list->front().set(Granular::own_value(Granular::ScatterQuantity::SPREAD), 0.25);
}
```

The scatter's `SPREAD` step now gives that grain the place 0.25 round the outputs, whatever its field and map say. `Granular::own_value(quantity)` is also a sort key: `SortKey { .feature = own_value(quantity) }` orders grains by their own values.

To lay one view on surfaces of your own, there are constructors taking a surface for the panes, and one taking another for the space. The view then closes with neither.

---

## 14. Reference

### Windows

| Window | Opened by | Holds |
|---|---|---|
| Voiced | `show()` | lanes, toolbar, panes |
| Capture | toolbar `+` | sources, open file, take |
| Operations | toolbar `operations` | add operation, the chain, its configs, `apply`, `preview`, `grains` |
| Operations on regions | `operations` in the regions pane | the chain run on the list chosen under `on` |
| Grains | `grains`, or a `GrainView` | stage, cut, arrange, selection, space panes |
| Grains, space | opens with Grains | a point for each grain |
| Render | toolbar `Render` | what is written to a file, and recording |

A second view opened on the same lane is titled "Grains (2)", and its space the same.

### Buttons of the Grains window

| Pane | Button | Does |
|---|---|---|
| cut | `cut` | makes the list "grains" again and uses it |
| cut | `follow` | sounds grains around the marked point, a hop apart, up to `stray seconds` either side |
| arrange | `hear` | sounds the scatter through the voices. Press again to stop |
| arrange | `render` | sounds the scatter offline and keeps it as a new lane |
| selection | `hear` | sounds up to eight of the selected grains |
| selection | `follow here` | marks where the first selected grain lies, which "follow" plays around |
| selection | `connect nearest` | connects each selected grain to the nearest |
| selection | `walk` | a list from the first selected grain along connections |
| selection | `disconnect` | takes the connections of the selected grains away |
| selection | `release` | lets go of what was done by hand |
| selection | `keep` | a list of the selected, "selection" |
| selection | `drop` | a list of the rest, "remaining" |
| selection | `clear` | clears the selection |
| space | `across`, `up`, `depth` | binds the axis to the next quantity, then to the measures |
| space | `as stage` | makes the space the sound field |

### Pointer and keys

The Grains windows have no key shortcuts. Everything is done with the pointer, in the panes, on the stage and in the space (see the tables in sections 6 and 9). In Voiced, Space plays or stops, L loops, Z zooms to the selection, 0 shows all, M marks, Delete removes the taken region, Enter applies the stack, Backspace reverts it (drops its curves and edits), E opens the editor, F focuses, `[` and `]` move a selection edge to the pointer, Escape closes the open menu or pane, 1, 2 and 3 show or hide the plots, and Page Up and Page Down move through lanes. Enter does not run the operations window's chain: that is its `apply`.

### What is shared

The lane's grain lists, and the grain taken, are shared by Voiced and the Grains window. The window's own level, speed and loop, taken from the lane when it opens, are not.

---

## 15. Limits and first five minutes

### Limits

- A **cut covers the whole source** and ignores the editor's selection. Grains found by an operation do respect a selection.
- **`follow` plays around the point a press on the waveform set.** It never reads the scatter.
- **`render` is off the frame** and arrives as a new lane. Nothing is changed in the lane it came from.
- A **walk ends** where a grain connects to none.
- The card on the stage draws a Hann window whatever the scatter's `shape` is.
- `grains from` shows the number of the list, not its name.
- `connect nearest` and the space's points need the grains measured, which takes a moment after a cut or a change of measures.
- Spectral and waveform measures need a graphics device.
- The stack panel draws the rows that fit and then "n more rows". It does not scroll.

### The first five minutes

If something is not there:

| You see | Because |
|---|---|
| no `ScatterTransformer`, `ContourTransformer` or `GrainSorter` in the offers | `Granular::add_operations` was not added to the registry given as `options.operations` |
| no `grains` button | `options.views` does not hold `GrainView::offer` |
| a window that opens and stays empty | the workflow was not kept with `store(...)` |
| the space is empty | the grains are still being measured. It fills in a moment |
| `hear` does nothing | there are no grains, or the lane has no output |
| `hear` stops by itself | `loop` is off and the arrangement has played once |
| `connect nearest` does nothing | the grains are not measured yet, or none are selected |
| a list that does not appear in `grains from` | it was made on another lane |

To get to a first sound in four steps:

1. Open a file from `+` and `add here`.
2. Press `edit`, then `operations`, then `grains`.
3. Press `hear`, and drag a point in the space.
4. Press `render`. The lane arrives under the first.

Where to go from here: the [Yantra guide](GPGPU-Guide.md) for operations, grammars and matrices, `docs/Digital_Architecture.md` for the whole design, and the doxygen of `Grains.hpp`, `ScatterTransformer.hpp`, `GrainSorter.hpp`, `ContourTransformer.hpp` and `GrainView.hpp` for every setting.

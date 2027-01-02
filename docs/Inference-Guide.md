# Inference Guide

Bring a model you trained in PyTorch into MayaFlux, and run it on the GPU in the same program as your sound and geometry.

In Python, once, with nothing but PyTorch:

```python
program = torch.export.export(model.eval(), (example,), dynamic_shapes=({2: torch.export.Dim.AUTO},))
torch.export.save(program, "detector.pt2")
```

In your program:

```cpp
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

using namespace MayaFlux::Yantra;
```

```cpp
const auto model = read_exported_model("detector.pt2");
InferenceExecutionContext detector(*model);
const std::vector<float> scores = detector.run(samples);
```

The file holds the weights and the structure of the model. The library reads it itself and runs it with its own Vulkan kernels, so there is no Python and no external runtime in the program. Inputs and outputs have the shapes they have in PyTorch, in C order.

- [Exporting](#exporting)
- [When a model is refused](#when-a-model-is-refused)
- [Streams](#streams)
- [Running beside everything else](#running-beside-everything-else)
- [What can run](#what-can-run)
- [Writing a graph by hand](#writing-a-graph-by-hand)
- [Every layer](#every-layer)

---

## Exporting

`model.eval()` matters: a model exported while training is refused, since dropout and batch normalisation behave differently there.

**Lengths.** An export has the sizes of its example. To run other lengths, mark the axis with `Dim.AUTO`, as above for axis 2 of the first input. PyTorch checks whether the model allows it and writes the answer in the file. Where it does not, the model runs at the length of the example and refuses others. Two habits decide it:

- A length written into the model as a number, or taken from a shape and turned into one, fixes it.
- A model that begins with a recurrent layer keeps the length of its example. With a convolution ahead of the LSTM the length stays free.

A mask or a count of positions made in `forward` from `x.shape`, or from the shape of something computed from it such as the frames of a convolution, follows the length, and so does a table of positions cut to it, up to the end of the table.

**Tokens.** A model that begins with an embedding takes whole numbers. `run` and `set` take them as floats, and a tensor of integers goes into a `TensorInferenceOperation` as it is:

```cpp
InferenceExecutionContext language(*read_exported_model("language.pt2"));
const std::vector<float> next = language.run(std::vector { 5.0F, 17.0F, 2.0F });
```

A number past the end of the table gives values that are not a number.

**Single numbers.** An input without axes, such as the time of a diffusion step, takes one value and has the shape `{ 1 }` in `set`.

**The file** is read without running any code in it, so a model from somewhere else cannot do anything but compute. Its weights are also there for `load_tensors`, by the names they have in `state_dict()`.

---

## When a model is refused

`read_exported_model` gives a model that will run, or the reasons it will not. It never drops a step or guesses at a setting. All the reasons come at once, each with the operator and your line of Python:

```text
'activations.pt2': 2 of the model's 4 steps cannot run:
  lgamma.default: this operator is not supported (model.py line 14: return torch.lgamma(x) + torch.digamma(x + 1.0))
  digamma.default: this operator is not supported (model.py line 14: return torch.lgamma(x) + torch.digamma(x + 1.0))
```

```cpp
const auto model = read_exported_model("activations.pt2");
if (!model) {
    std::cout << model.error() << "\n";
}
```

PyTorch can often write such an operator out in simpler ones. Name those that were refused, as the message does, and save the model again:

```python
refused = {"logsumexp.default", "addcmul.default"}

table = torch.export.default_decompositions()
for operator in list(table.keys()):
    if str(operator).removeprefix("aten.") not in refused:
        del table[operator]
torch.export.save(program.run_decompositions(table), "model.pt2")
```

Name only those. Attention, normalisation and recurrent layers run much faster whole than written out.

A step whose result nobody reads is no reason to refuse a model, whatever it is.

---

## Streams

A recurrent layer starts from zero on every run, as it does when you call the model in PyTorch. For a signal that arrives in pieces, ask for its state to go on from one run to the next:

```cpp
const auto stream = read_exported_model("detector.pt2", InferenceGraph::StateUse::Carried);
InferenceExecutionContext live(*stream);
```

`live.reset_state()` starts a new signal. A model that also reads its sequence backwards needs all of it at once, so its state is not carried and asking for it is refused.

A model may handle its state itself, taking it as inputs and giving it back as outputs. Say which output each such input is next time, and there is nothing to pass:

```cpp
auto cell = *read_exported_model("cell.pt2");
const auto inputs = cell.graph.inputs();
const auto outputs = cell.graph.outputs();
cell.graph.carry(inputs[1], outputs[1]);
cell.graph.carry(inputs[2], outputs[2]);

InferenceExecutionContext steps(cell);
for (const auto& piece : pieces) {
    steps.set(inputs[0], { 1, piece.size() / 32, 32 }, piece);
    steps.record();
    const auto heard = steps.read(outputs[0]);
}
```

`h` and `c` stay on the device, start from zero and do so again after `reset_state()`. What is carried need not be an output as it is: add steps that make the next value first, such as one that drops the oldest entry of a memory and joins the newest. An input whose first extent varies takes its rows from another input, so points may join while they are followed. New rows come at the end and start from the number you give:

```cpp
graph.carry(memory, next_memory, 0.0F, points);
graph.carry(hidden, next_hidden, 1.0F, points);
```

An input may also grow, as the cache of a model that writes one word after another does. Name no rows, and it is as long as the next value along its one free extent. The first run is given none of it:

```cpp
auto step = *read_exported_model("step.pt2");
const auto inputs = step.graph.inputs();
const auto outputs = step.graph.outputs();
step.graph.carry(inputs[1], outputs[1]);
step.graph.carry(inputs[2], outputs[2]);
```

**Buffers the model writes to.** A model that changes its own buffers, such as a counter, a running mean or a cache of a fixed size, needs nothing from you. They lie on the device, are changed where they are, and go on from run to run as they do in PyTorch. `reset_state()` puts back what the file has. transformers exports its language models so:

```python
from transformers.integrations.executorch import TorchExportableModuleWithStaticCache

model.generation_config = GenerationConfig(use_cache=True, cache_implementation="static", max_length=512)
writer = TorchExportableModuleWithStaticCache(model, batch_size=1, max_cache_len=512, device=torch.device("cpu"))
free = torch.export.Dim.AUTO
program = torch.export.export(writer, (), dict(input_ids=tokens, cache_position=torch.arange(tokens.shape[1])),
                              dynamic_shapes=dict(input_ids={1: free}, cache_position={0: free}), strict=False)
torch.export.save(program, "writer.pt2")
```

To pass values from run to run yourself, take them with `tensor` and give them to `set`, which leaves them on the device too. When you export a model with several inputs, give each a tensor of its own. PyTorch takes one tensor passed twice, such as the same zeros for `h` and `c`, as a single input, and the exported model then reads one of them for both.

`run` waits for its result. To keep going while the device works, start a run and come back for it:

```cpp
live.set(stream->graph.inputs().front(), { 1, 1, samples.size() }, samples);
live.record();
live.submit();
```

```cpp
if (live.take()) {
    const auto latest = live.read(stream->graph.outputs().front());
}
```

`take` never waits: it answers true once the run has finished. `submit` sends the outputs to the host with the run, so reading one then waits for nothing. One run is outstanding at a time. Keep all of this off the audio thread.

### Parts of any size

Sound arrives in blocks of one size and a model reads windows of another. Say which input is the sound, and give it as it comes:

```cpp
auto model = *read_exported_model("detector.pt2", InferenceGraph::StateUse::Carried);
model.graph.stream(model.graph.inputs().front());
InferenceExecutionContext live(model);

for (size_t count = live.advance(samples); count > 0; count = live.advance({})) {
    live.record();
    const auto scores = live.read(live.graph().outputs().front());
}
```

`advance` keeps the samples that later results still read on the device, sets the input of the next run, and answers how many results that run gives. With 0 there is nothing to record. However the sound is cut, the results are those of one part. `next_result()` is the index in the stream of the first result still to come.

It takes a tensor as well. The sound another model gives, such as a cleaned voice, goes from one to the other on the device:

```cpp
size_t count = live.advance(cleaner.tensor(voice));
```

How the model reads its input is worked out from its layers: strides, windows and padding. `model.graph.stream_settings(input)` gives the same without declaring it, or names the step that prevents it:

```text
how the graph reads a stream cannot be worked out: step 14, AttentionScores, attends to the whole signal
```

Where a `Custom` step reads the signal, or you want other settings, write them. Result `r` stands at sample `r * hop_size`:

| Setting | What it says | Where to find it |
|---|---|---|
| `hop_size` | Samples from one result to the next | The strides before the output, multiplied |
| `before`, `after` | Samples a result reads before the one it stands at, and from that one on | The window of the first layers, where they do not pad |
| `context` | Results on either side that it depends on | The reach of later layers, and of padding inside the model |
| `max_results` | Most results in one run | The memory you have. 512 if you leave it out |

```cpp
model.graph.stream(model.graph.inputs().front(), { .hop_size = 160, .after = 400 });
```

The detector above has a window of 400 samples every 160, no padding, and a recurrent layer whose state carries the past, so it needs no context. A model that pads its input sees silence at the ends of every run, where there is sound. Give it context, and the results that saw the padding are run again and dropped:

```cpp
auto pitch = *read_exported_model("pitch.pt2");
pitch.graph.stream(pitch.graph.inputs().front(), { .hop_size = 256, .after = 256, .context = 11 });
```

With context, the outputs are cut to the results you asked for, so take them from `graph().outputs()` after the call. An output may hold several entries for each result, such as the samples of a filtered sound.

**More than one channel.** A sample is one entry along the axis whose length is free, with all the input has beside it: a value for each of several sensors in `[1, sensors, 0]`, a row of features in `[1, 0, width]`, a picture in `[1, 0, 3, height, width]`. Parts have the shape of the input with any length along that axis, as a tensor or as its values in order. A model that takes a fixed number of them, such as 16 pictures, says which axis they follow each other along, and only the new ones are sent:

```cpp
clip.graph.stream(clip.graph.inputs().front(), { .hop_size = 4, .after = 16, .axis = 1 });
const size_t count = live.advance(pixels.tensor(frame, { .width = 224, .height = 224 }));
```

**More than one stream.** A model that hears and sees takes both as they come, each with its own hop. Result `r` stands at sample `r * hop_size` of each, and is there once every input has what it reads:

```cpp
const std::array along { InferenceGraph::StreamedInput::Along { sound, { .hop_size = 640, .after = 1280 } },
                         InferenceGraph::StreamedInput::Along { pictures, { .hop_size = 1, .after = 2 } } };
model.graph.stream(along);

live.append(sound, samples);
live.append(pictures, frame);
for (size_t count = live.advance({}); count > 0; count = live.advance({})) {
    live.record();
}
```

`advance(samples, true)` ends the stream: the last results read silence past its end, and the samples after them start another from zero state. `reset_state()` leaves a stream where it is and starts another.

Settings that do not fit the graph are refused with the reason. A context you write that is too short is not, and its numbers are then wrong without a message. Compare once with a run over the whole signal. Some models cannot be cut at all: one that attends to its whole input, or averages over it, needs all of it. A model that carries state takes no context, since the state would go through the same samples twice.

---

## Running beside everything else

**As an operation.** A model is an operation by the name of its file, in a matrix, a chain or a pipeline:

```cpp
#include "MayaFlux/Yantra/Inference/InferenceOperation.hpp"
```

```cpp
auto operation = std::make_shared<DataInferenceOperation>(InferenceConfig { {}, "detector.pt2" });
auto matrix = ComputeMatrix::create();
matrix->add_operation("detector", operation);
```

`DataInferenceOperation` takes channels of samples, `ContainerInferenceOperation` a signal container and `TensorInferenceOperation` a tensor of any element type. All give a tensor that stays on the device until something reads it. It is a result of its own, which later runs do not write over, and a second model that is given it reads it where it is.

Nothing runs before a result is asked for. Reading the values does that and waits. `tensor->wait()` waits and leaves them on the device, and `tensor->is_ready()` starts the work and says whether it is over, so a program can ask again later.

 Axes of 1 may be missing, so a plain list of samples fits a model that takes `[1, 1, samples]`; any other shape than the model's is refused. Each run starts anew unless you ask for more, see [step by step](#step-by-step).

**With pictures.** A container that holds a picture, such as a texture, a video, a window or a camera, goes into a model as it is, and a model that gives planes can answer with a picture:

```cpp
PictureInferenceOperation depth(InferenceConfig { {}, "depth_anything.pt2" });

if (const auto seen = depth.collect()) {
    buffer->set_gpu_texture(Kakshya::to_image(seen->data));
}
depth.submit(Datum<std::shared_ptr<SignalSourceContainer>>(camera));
```

`submit` starts a run and is refused while one is under way, and `collect` answers once it is over. Neither waits for the model, so call both on every frame: the picture is read where drawing happens, the model runs beside it, and nothing passes through the host. Every model operation has the three, `ready` among them, so an `Earshot` can hook one. `apply_operation` waits, which is right in a chain that does not draw.

`InferenceConfig::pixels` says how the picture goes in. Size is the model's own where it has one:

| Setting | What it says | Default |
|---|---|---|
| `width`, `height` | Size in pixels, for a model that takes any. With one of them the other follows the picture's shape | The picture's |
| `multiple` | What a side that is not given is a multiple of, such as 14 for patches of 14 | 1 |
| `fit` | `STRETCH`, `CONTAIN` with black margins, `COVER` cut at the sides, or `CENTER` with no scaling | `STRETCH` |
| `cubic` | Read by a cubic, as many models were trained | A straight line |
| `mean`, `deviation` | What is taken from each colour, and what it is divided by | ImageNet's |

Values are those of the image file, from 0 to 1, before the mean. A smaller picture averages all it covers, as PyTorch does with `antialias=True`. Look the numbers up on the page of the model: with others it answers worse, and no error says so. A model of one channel is given grey.

With an `InferenceExecutionContext` you run by hand, `PixelExchange` gives the tensor of a picture to `set`, and the picture of an output.

**With several inputs.** The data an operation is given is one input. Name a member of a struct for each of the others:

```cpp
struct Prompt {
    std::vector<uint32_t> tokens;
};

ContainerInferenceOperation match(InferenceConfig { {}, "clip.pt2" });
match.feed(0, &Prompt::tokens);
match.hold(Prompt { .tokens = words });

const auto score = match.apply_operation(camera);
```

Inputs are counted from 0, as `forward()` takes them in PyTorch, and the one nothing feeds takes the data. A member is a tensor, a picture, sound, a number, a `glm` vector, or an array or list of numbers or vectors. Further member pointers reach into it, as with a chain's `take`.

The struct comes from the facets of the data, where an earlier operation or you put it: `input.facets.set(Prompt { ... })`. Where the data carries none, the one given to `hold` is used, until you hold another. Held numbers go to the device once. A run without either is refused, and so is a model with an input left over, with the shapes of those nothing feeds.

Outputs other than the answer go on the same way, and stay on the device:

```cpp
encoder->attach([](InferenceExecutionContext& context) {
    return Encoded { .states = context.tensor(context.graph().outputs()[1]) };
});
decoder->feed(1, &Encoded::states);
```

A chain puts its own data in a member with `keep` and comes back to it with `take`, so one model's answer is the second input of another:

```cpp
const auto masks = matrix->with(picture)
                       .then<ContainerInferenceOperation, Tensor>("encoder")
                       .keep(&Scene::features)
                       .take(&Scene::points)
                       .then<TensorInferenceOperation>("decoder")
                       .get();
```

Where both read the same data, `decoder->add_dependency(encoder, &Scene::features)` does it without a chain, and the encoder runs first each time. See [Records beside the data](GPGPU-Guide.md#records-beside-the-data) for how operations of every kind use these.

<a id="step-by-step"></a>**Step by step.** A model that hears or writes one step at a time goes on from the run before when its settings say so:

```cpp
struct Places {
    std::vector<uint32_t> at;
};

TensorInferenceOperation writer(InferenceConfig { .model_path = "writer.pt2", .keeps_state = true });
writer.feed(1, &Places::at);
```

Give it the whole prompt first and then one token at a time, with the place of each. `keeps_state` holds for recurrent layers and for buffers the model writes to, and `reset_state()` begins the next run as the first. Where the model is given its state and gives it back, name which output each input is next time, and there is no setting to make:

```cpp
step.carry(1, 1);
step.carry(2, 2);
```

**A stream as an operation.** With `stream` in its settings, an operation takes the next part each time and answers with the results that completes:

```cpp
ContainerInferenceOperation watch(InferenceConfig {
    .model_path = "actions.pt2",
    .stream = InferenceGraph::Stream { .hop_size = 4, .after = 16, .axis = 1 } });

watch.submit(camera);
if (const auto seen = watch.collect()) {
    const auto* which = seen->facets.get<StreamedResults>();
}
```

`collect` gives nothing for a part that completed no result. `StreamedResults` says which results an answer has. `watch.stream(1, settings)` makes a fed input a stream as well, and `end_stream()` lets the next run end it. An empty `InferenceGraph::Stream {}` has the settings worked out from the layers.

An `Earshot` drops what a slow consumer has no time for, which a stream hears as a cut. `keep_all()` joins it instead, and the consumer gets all it missed in one part. A conversion ahead of the model is a stage like any other:

```cpp
auto hears = std::make_shared<ComputationPipeline<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>>();
hears->add_operation(to_its_rate).add_operation(voice_activity);
earshot->keep_all();
earshot->hook(hears, [](const auto& result) { });
```

With a cache every token takes as long as the last. The model gives a score for every word it knows, and your program picks the next one.

**Looking inside.** What a layer in the middle of a model gives is often more use than its answer: features to compare, to cluster, or to give to a model of your own. Name the layers as PyTorch does:

```cpp
InferenceConfig config { .model_path = "vit.pt2" };
config.inside = { "encoder.layers.3", "encoder.layers.7.attention" };
ContainerInferenceOperation sees(config);

const auto answer = sees.apply_operation(picture);
const auto block = answer.facets.get<LayerResults>()->of("encoder.layers.3");
```

The tensors stay on the device. To see which layers a file has, or to pick them by what they are:

```cpp
for (const ModelLayer& layer : *read_exported_layers("vit.pt2")) {
    std::cout << std::string(2 * layer.depth, ' ') << layer.name << "  " << layer.kind << '\n';
}
```

Each has its name, its class, how often it runs and the shapes it gives. A name the model does not have is refused, with those that sound like it. For a context of your own, `read_exported_model(path, state, { "encoder.layers.3" })` keeps them, and `context.graph().named("encoder.layers.3")` gives the values. Ask when the model is read: layers are joined where that is faster, so one nobody asked for is not there. `InferenceGraph::name` names a value of a graph you write yourself.

To give a layer to another model, leave it as a record:

```cpp
sees.attach([](InferenceExecutionContext& context) {
    return Features { .rows = context.tensor(context.graph().named("encoder.layers.3").front()) };
});
mine.feed(0, &Features::rows);
```

The features `VadAnalyzer` and `PhonemeAnalyzer` keep with `keep_embeddings` go in as they are, `mine.feed(0, &PhonemeAnalysis::embeddings)`: a flat list fills the shape of an input that leaves one length free.

**As structs.** A model gives a tensor for each thing it says, and a program wants a struct for each point, person or event. `InferenceRecords` fills one from the other, by member:

```cpp
#include "MayaFlux/Yantra/Inference/InferenceRecords.hpp"
```

```cpp
InferenceRecords<TrackResult> tracks;
tracks.fill<&TrackResult::position>(outputs[0]).fill<&TrackResult::error>(outputs[1]);

context.record();
for (const TrackResult& track : tracks.rows(context)) {
    draw(track.position);
}
```

**As what the rest of a program works with.** The rows go on in the types everything else takes, named by member:

```cpp
const Kakshya::RegionGroup spans = onsets.regions<&Onset::first, &Onset::last>(context);
points->write_frame(tracks.points<&TrackResult::position, &TrackResult::id>(context));
const auto scene = tracks.assembly<&TrackResult::position>(context);
const Kakshya::CompositeArray records = tracks.array(context);
```

A `RegionGroup` is for containers and samplers, and each region holds its struct: `region.get<Onset>()`. A frame of points goes to any buffer, network or course that takes `SpatialData`, with the other numbers of a described struct as attributes. An assembly goes wherever a scene does. `regions_of`, `points_of` and `assembly_of` do the same for structs that did not come from a model.

`ModelOperation` makes an operation of a model and such an answer. A class of its own names both once, and is then added to a registry, a grammar or a chain like any other:

```cpp
struct OnsetFinder : ModelOperation<std::shared_ptr<Kakshya::SignalSourceContainer>, Kakshya::RegionGroup> {
    static InferenceConfig default_config() { return { {}, "onsets.pt2" }; }

    explicit OnsetFinder(InferenceConfig config = default_config())
        : ModelOperation(std::move(config), [](InferenceExecutionContext& context) {
            const auto& outputs = context.graph().outputs();
            InferenceRecords<Onset> onsets;
            onsets.fill<&Onset::first>(outputs[0]).fill<&Onset::last>(outputs[1]).counted(outputs[2]);
            return onsets.regions<&Onset::first, &Onset::last>(context);
        })
    {
    }
};

registry.add<OnsetFinder>();
```

**How rows are read.** A row is as many floats as the member has: one for a number, two for a `glm::vec2`, all there are for a `std::vector`. `one()` gives a single struct for the whole run, whose lists have every row and whose `TensorContainer` members stay on the device. `counted()` names the count that comes with [what a mask picks](#what-can-run), and `feed` with `set` gives inputs the members of your structs. A threshold or a sigmoid a member needs is a step of the graph. Once a struct is described with `MF_DESCRIBE`, a list of it goes on through a chain as any record does.

**As pitch or voice activity.** `PitchAnalyzer`, `VadAnalyzer` and `SpeechSegmenter` run a model of yours in place of their own. Name the file and say how it reads sound, with the settings of [a stream](#parts-of-any-size). An empty `InferenceGraph::Stream {}` has them worked out:

```cpp
VadAnalyzerConfig voice;
voice.weights_path = "my_vad.pt2";
voice.sample_rate = 8000;
voice.stream = InferenceGraph::Stream { .hop_size = 160, .after = 400 };
StandardVadAnalyzer hears(voice);

PitchAnalyzerConfig pitch;
pitch.weights_path = "my_pitch.pt2";
pitch.stream = InferenceGraph::Stream { .hop_size = 256, .after = 256, .context = 11 };
pitch.lowest_score = 46.875;
pitch.highest_score = 2093.75;
StandardPitchAnalyzer sings(pitch);
```

What follows the model is the same: refinement, harmonics and candidates, `submit` and `collect`, `record`, and a place in a grammar. The model takes one channel, and each output has to grow with the sound:

| Analyzer | First output, for each result | Second output |
|---|---|---|
| `VadAnalyzer`, `SpeechSegmenter` | One probability | Not read |
| `PitchAnalyzer` | A row of scores, from `lowest_score` to `highest_score` Hz and evenly spaced in pitch. Without a second output, the strongest after a softmax is the confidence. Set `scores_are_probabilities` when the model ends in a softmax or a sigmoid | One confidence, or none |
| `PitchAnalyzer` | One frequency in Hz | One confidence |

State is carried from run to run, or starts from zero on each when the stream has context. No file says what sample rate a model was trained at, so `sample_rate` is yours to state: a wrong one shifts every pitch without an error. `min_frequency` and `max_frequency` still apply, so widen them for a model that hears further than their defaults.

`add_model_operations(registry)` lists it with the library's own models, so a view that offers operations offers it too. Its one setting is `model_path`, and naming another file loads that model on the next run.

**Without leaving the device.** Give the output of one context to the next. Both go to the device together, in one submission:

```cpp
InferenceExecutionContext first(*front);
InferenceExecutionContext second(*back);

const auto middle = front->graph.outputs().front();
first.set(front->graph.inputs().front(), { 1, 1, samples.size() }, samples);
first.record();
second.set(back->graph.inputs().front(), first.spec(middle)->shape, first.tensor(middle));
second.record();
const auto result = second.read(back->graph.outputs().front());
```

A chain of operations does the same. To say yourself what goes together, give a `GpuDispatchRecorder` to a context's constructor, or to `share_recording` of a context or an operation:

- **The same one for several** puts them in one submission even when none feeds another, along with any other work you record into it.
- **One of its own** keeps a context apart. What comes before it is submitted as soon as its result is handed over, so a long model starts while you are still recording the rest.

A recorder you gave, or asked for with `recording()`, is yours: nothing joins it unless you hand it over.

**Sharing weights.** Two models built on one backbone need its weights on the device once. `weight` gives a weight of a running context as a tensor there, and a graph takes it in place of one from a file:

```cpp
InferenceGraph head;
const auto shared = head.weight(backbone.weight(projection));
```

`device_tensor` puts a tensor of your own there, which any number of models take as a weight or as an input.

The graph keeps the memory, so the head outlives the backbone. `TrackOnModel` takes the blocks of a `DinoV2Model` this way.

**A part of a result.** One plane, one person or one channel of several goes on by itself, and is read by itself:

```cpp
const auto plane = first.tensor(features, 3 * cells, TensorSpec::contiguous(TensorDType::of<float>(), { rows, columns }));
const std::vector<float> values = first.read(features, 3 * cells, cells);
```

**Large models.** Weights take most of the memory of a large model. Ask for them in half precision before you make the context:

```cpp
auto model = *read_exported_model("large.pt2");
model.graph.halve_weights();
InferenceExecutionContext context(model);
```

Many large models are published in half precision, and nothing is lost for those. Others keep about three digits of each weight, so compare the results once. Dense, lookup and plain convolution layers read their weights so, which is nearly all there are, and everything is still computed in float32. It saves memory and no time. For an operation it is `InferenceConfig::half_weights`.

`tensor` gives a value as a `TensorContainer` that stays on the device until something reads it. As long as you hold it, later runs write elsewhere, and it outlives the context. Any thread may read it. `slot` gives the buffer itself to anything else that shares the recording. The next run writes that one again. Call `prepare()` first to have it before the first run.

---

## What can run

| | PyTorch |
|---|---|
| Layers | `Embedding`, `Linear`, `Conv1d`, `Conv2d` and `Conv3d` with groups, `ConvTranspose1d`, `ConvTranspose2d` and `ConvTranspose3d`, `LSTM`, `GRU` and `RNN` of any number of layers, one way or both, with their last state, up to 768 wide, and `proj_size` |
| Attention | `scaled_dot_product_attention`, causal, with a mask of true and false or of numbers, or with none, and what is built on it, such as `MultiheadAttention` and `TransformerEncoder` |
| Normalisation | `LayerNorm`, `GroupNorm`, `BatchNorm`, weight normalisation |
| Functions | `relu`, `relu6`, `leaky_relu`, `prelu`, `elu`, `gelu`, `silu`, `hardswish`, `hardsigmoid`, `hardtanh`, `softplus`, `glu`, `selu`, `mish`, `sigmoid`, `log_sigmoid`, `tanh`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `erf`, `softmax`, `log_softmax`, `log`, `log2`, `log10`, `log1p`, `exp`, `expm1`, `sqrt`, `rsqrt`, `square`, `pow` by a number or of one, `reciprocal`, `abs`, `sign`, `clamp`, `floor`, `ceil`, `round`, `trunc` |
| Arithmetic | `+`, `-`, `*`, `/`, `//`, `%`, `fmod`, `maximum` and `minimum` of tensors, weights and numbers, broadcast as in PyTorch, and in place. What is written into a slice or another view is seen by the tensor it is of, and the other way round |
| Products | `matmul`, `@`, `bmm`, `mm`, `addmm` and `outer`, in batches that broadcast, and `einsum` of any number of tensors with its axes named by letters or an ellipsis, so attention may be written out by hand. `cdist` of any order from 1 up, and `mse_loss` |
| Masks | `==`, `!=`, `<`, `<=`, `>`, `>=`, `&`, `\|`, `~`, `logical_xor`, `any`, `all`, `isnan`, `isinf`, `masked_fill`, `where`, and masks made in `forward` with `ones`, `zeros`, `full`, `new_ones`, `new_zeros`, `new_full`, `empty`, `fill_`, `copy_`, `arange`, `linspace`, `tril` and `triu`, at the length of the input |
| Spectra | `torch.fft`: `fft`, `rfft` and their inverses, over one axis, planes or volumes, with `fftshift` and `ifftshift`. `stft` and `istft` of up to 4096 points with any fixed window, over half the spectrum or all of it, `hann_window`, `hamming_window`, and complex numbers by `abs`, `angle`, `real`, `imag`, `view_as_real`, `view_as_complex`, `conj` and products |
| Over axes | `sum`, `prod`, `mean`, `std`, `var`, `amax`, `amin`, `max` and `min` with their places, `argmax`, `argmin`, `cumsum`, `cumprod`, `cummax`, `cummin`, `diff`, `sort`, `argsort` and `topk` of any size (which of equal values comes first is not said, in PyTorch either), and `norm` and `normalize` of any order from 0 up |
| Pooling and size | `max_pool` and `avg_pool` in one, two and three dimensions, `adaptive_avg_pool` to 1, and `interpolate` to any size or by any factor: `linear`, `bilinear`, `trilinear`, `bicubic` and `nearest`, with `align_corners` or without. An axis whose length varies is resized by whole factors. `grid_sample` of planes, `bilinear`, `bicubic` and `nearest`, and of volumes by the first and the last, with every edge |
| Padding | `pad` with a number, `reflect`, `replicate` and `circular`, over any axes, and convolutions with `padding='same'` or `'valid'` |
| Shape | `view`, `reshape`, `flatten`, `transpose`, `t`, `permute` and `movedim` of any number of axes, `squeeze`, `unsqueeze`, `expand`, `expand_as`, `broadcast_tensors`, `cat`, `stack`, `meshgrid`, `chunk`, `split`, `unbind`, `unfold`, `repeat`, `tile`, `repeat_interleave`, `flip`, `roll`, slices with any step and single indices, from the start or from the end, and picking by place with `index_select`, `gather` and a tensor as an index |
| Writing by place | `scatter`, `scatter_add`, `scatter_reduce`, `index_add`, `index_copy`, `index_fill`, `index_put` and assignment to a tensor or a mask as an index, in place or not, and `one_hot`. Of two values for one place the last is written, and they add up where you ask for it |
| As many as the values say | `nonzero`, `where` with a mask alone, `masked_select` and a mask as an index, over an input whose first axis may vary. See below |

**Results whose size depends on the values.** How many elements a mask picks is known only once it has run, and memory is laid out before. Such a result has room for the most there can be, with zeros behind what is there, and how many there are is an output of its own:

```python
def forward(self, x):
    return torch.nonzero(x > 0.5), x[x > 0.5]
```

This model has four outputs: the places, the values, and then the count of each, in the order of the results they belong to. Inside the model, functions of each element, dense layers, normalisation and softmax over the rows keep the count, and `sum`, `mean`, `amax` and `amin` read only what is there. Anything else that would read the room behind, such as `sort`, is refused.

Inputs are float32 or whole numbers, such as tokens. Everything runs in float32, so a whole number is exact up to 16777216, and weights of another element type are converted. `float16`, `bfloat16` and `float64` inside a model are float32 here too: a model that changes to half precision gives the digits PyTorch rounds away.

A change to whole numbers cuts toward zero, as in PyTorch. Where a model cuts a number it computes, one that lies within rounding of a whole number may fall on the other side of it than in PyTorch.

---

## Writing a graph by hand

`read_exported_model` makes an `InferenceGraph`: a list of layers over values, weights and state. You can write one yourself, for a model that lives in code, to look inside one, or to add a kernel of your own.

### A model from start to finish

Here is a small detector. It cuts audio into frames with a convolution, follows them with an LSTM, and gives one score a frame.

```python
class Detector(torch.nn.Module):
    def __init__(self):
        super().__init__()
        self.conv = torch.nn.Conv1d(1, 64, 400, stride=160)
        self.lstm = torch.nn.LSTM(64, 64, batch_first=True)
        self.head = torch.nn.Linear(64, 1)

    def forward(self, audio):
        x = torch.relu(self.conv(audio))
        x, _ = self.lstm(x.transpose(1, 2))
        return torch.sigmoid(self.head(x))

torch.save(model.state_dict(), "detector.pt")
```

The same model as a graph:

```cpp
using MayaFlux::Kakshya::DataDimension;
using MayaFlux::Kakshya::TensorDType;
using MayaFlux::Kakshya::TensorSpec;
namespace nn = MayaFlux::Yantra::TensorKernels;

struct Detector {
    InferenceGraph graph;
    InferenceGraph::Value audio;
    InferenceGraph::Value scores;

    Detector()
    {
        auto spec = TensorSpec::contiguous(TensorDType::of<float>(), { 1, 1, 0 });
        spec.axes = { DataDimension::instance(1), DataDimension::channel(1), DataDimension::time(0) };
        audio = graph.input(spec);

        const auto taps = graph.weight({ "conv.weight", { 64, 1, 400 } });
        const auto offset = graph.weight({ "conv.bias", { 64 } });
        auto x = graph.add(nn::Conv1d { .c_in = 1, .c_out = 64, .kernel = 400, .stride = 160, .activation = nn::Activation::Relu },
            { audio }, { taps, offset });

        x = graph.add(nn::Reshape { { 64, 0 } }, { x });
        x = graph.add(nn::Permute { { 1, 0 } }, { x });

        const auto input_weight = graph.weight({ "lstm.weight_ih_l0", { 256, 64 } });
        const auto hidden_weight = graph.weight({ "lstm.weight_hh_l0", { 256, 64 } });
        const auto input_bias = graph.weight({ "lstm.bias_ih_l0", { 256 } });
        const auto hidden_bias = graph.weight({ "lstm.bias_hh_l0", { 256 } });
        x = graph.add(nn::Lstm { .hidden = 64 }, { x },
            { input_weight, hidden_weight, input_bias, hidden_bias }, { graph.state({ 2, 64 }) });

        x = graph.add(nn::Permute { { 1, 0 } }, { x });
        const auto head = graph.weight({ "head.weight", { 1, 64 } });
        scores = graph.add(nn::Linear { .in = 64, .out = 1, .activation = nn::Activation::Sigmoid },
            { x }, { head, graph.weight({ "head.bias", { 1 } }) });
        graph.output(scores);
    }
};
```

Three things to read out of it:

- **`add` returns a value**, a handle you pass to the next layer. Weights and state have handles of their own types, so one cannot be given in place of another.
- **Weights go by the name and shape they have in the file.** Those names are the only text in a graph.
- **An extent of 0 is free.** This input takes any length, and every shape after it follows.

Running it:

```cpp
const auto weights = get_io_manager()->load_tensors("detector.pt");

Detector detector;
InferenceExecutionContext context(detector.graph, *weights);

context.set(detector.audio, { 1, 1, samples.size() }, samples);
context.record();
const std::vector<float> scores = context.read(detector.scores);
```

`load_tensors` reads `.pt`, `.pth`, `.safetensors`, `.npy` and `.npz` files, and never runs the code in a pickle. Weights of another element type, half precision for example, are converted to float32. `InferenceExecutionContext::diagnose(graph, weights)` says beforehand whether a file fits, and names the first tensor that does not.

---

### Channels come first

This is the one habit to change. An exported model takes care of it for you. PyTorch keeps sequences as `[batch, positions, channels]` for linear layers, attention and layer normalisation. The kernels here take **channels, then positions**:

| | PyTorch | Here |
|---|---|---|
| `Conv1d` | `[batch, channels, time]` | the same |
| `Linear` | `[..., positions, channels]` | `[..., channels, positions]` |
| `LayerNorm` over channels | the last axis | the axis channels are on: `Normalize { .axis = 0 }` for `[channels, positions]` |
| Attention | `[batch, positions, channels]` | `[..., heads * width, positions]` |
| `LSTM`, `GRU` | `[batch, steps, channels]` | `[..., steps, channels]` |

So most of the transposes in a PyTorch model disappear: a convolution feeds attention directly. Recurrent layers are the exception, since they walk their steps in order. That is why this detector has a `Permute` before it and one after.

Weights keep the shape PyTorch gives them. A linear weight is `[out, in]`, a convolution's is `[out, in, kernel]`, and nothing in the file has to be transposed.

---

### When a graph is refused

Every shape is worked out before anything reaches the device. A step that does not fit is refused with its position, its layer and the reason. Leave out the first `Permute` of the detector, give it a second of audio at 16 kHz, and `record` throws:

```text
step 2, Lstm: takes 64 channels on axis 1 and was given [64, 98]
```

Steps count from 0 in the order they were added.

Extents can also agree by accident: 64 channels over 64 frames would fit an LSTM either way round. That is what the `axes` of the input are for. They say what each axis is, the graph carries that through every layer, and the wrong way round is refused all the same:

```text
step 2, Lstm: takes channels on axis 1, and that axis of [64, 64] is TIME
```

The axes are optional. Give them, since they turn a wrong result into a message.

You can ask without a device, which suits a test:

```cpp
const auto plan = Detector().graph.plan(std::vector { TensorSpec::contiguous(TensorDType::of<float>(), { 1, 1, 16000 }) });
if (!plan) {
    std::cout << plan.error() << "\n";
}
```

A plan also places every intermediate in one buffer, over the memory of those no later step reads, so a deep model needs the memory of its widest moment and not of all its layers.

Steps that need nothing of each other run at the same time on the device, such as the branches of a block or the repeats of a batch. That takes more memory than one step after another, and a plan stops at 1.25 times as much. `graph.memory_for_concurrency(3.0F)` allows more before you make the context, and `0` runs every step by itself.

---

### State

State is what a model carries from one run to the next. It starts at zero, the LSTM reads and writes it on the device, and `reset_state()` clears it. Run the detector twice and the second run goes on from the first. Make it with `graph.state({ 2, 64 }, InferenceGraph::StateUse::Fresh)` for every run to start from zero.

A run can also start from a value: give it to `Lstm` or `Gru` as a second one, of the shape of the state. `Recall` after the layer gives what the state then holds, as a value like any other.

---

### Numbers each run is given

What a run decides and its inputs do not say is a `number`. A `Slice` takes one or two, where it begins and how many it takes, so a run gives only the part you ask for:

```cpp
const auto first = graph.number();
const auto count = graph.number();
graph.output(graph.add(nn::Slice { .axis = 0 }, { scores }, { first, count }));

context.set(first, 7);
context.set(count, 12);
context.record();
```

The result has 12 rows, and a part the value does not have is refused with the reason. A number stays until it is set again. Changing one costs nothing until it changes the size of a result, when the graph is planned again.

An exported model takes them the same way. Add the step to its graph before you make the context:

```cpp
auto model = *read_exported_model("pitch.pt2");
const auto first = model.graph.number();
const auto count = model.graph.number();
const auto wanted = model.graph.add(nn::Slice { .axis = 1 }, { model.graph.outputs()[0] }, { first, count });
model.graph.output(wanted);
```

A `Custom` step reads any numbers you name, in `call.numbers`.

---

### As many as a count says

A value with room for the most there can be often holds little, such as the points found in a frame. `limit` lets a step compute only as many entries as a number on the device says, with nothing read back:

```cpp
const auto found = graph.add(nn::Reduce { .axis = 0 }, { mask });
const auto described = graph.add(nn::Linear { .in = 256, .out = 64 }, { points }, { weight, bias });
graph.limit(described, found, 1);
```

What lies past the count then holds anything, so cut it off or fill it before something reads it. A `Linear` saves work along its last axis, and functions of each element and the layers that copy along their first. Any other step runs over all there is room for. An exported model does this by itself for [what a mask picks](#what-can-run).

---

### Blocks, and weights you prepare yourself

A graph is made by ordinary code, so a repeated block is a function. This is a pre-norm transformer block over `[channels, positions]`:

```cpp
InferenceGraph::Value transformer_block(InferenceGraph& graph, InferenceGraph::Value x, const std::string& name, uint32_t width, uint32_t heads)
{
    const auto pair = [&](const std::string& layer, std::vector<uint64_t> shape) {
        const uint64_t out = shape.front();
        const auto weight = graph.weight({ name + layer + ".weight", std::move(shape) });
        return std::vector { weight, graph.weight({ name + layer + ".bias", { out } }) };
    };
    const auto dense = [&](InferenceGraph::Value from, const std::string& layer, uint32_t in, uint32_t out, nn::Activation activation = nn::Activation::None) {
        return graph.add(nn::Linear { .in = in, .out = out, .activation = activation }, { from }, pair(layer, { out, in }));
    };
    const auto norm = [&](InferenceGraph::Value from, const std::string& layer) {
        return graph.add(nn::Normalize { .axis = 0 }, { from }, pair(layer, { width }));
    };

    const auto normed = norm(x, "norm1");
    const auto q = dense(normed, "query", width, width);
    const auto k = dense(normed, "key", width, width);
    const auto v = dense(normed, "value", width, width);
    const auto scores = graph.add(nn::AttentionScores { .heads = heads }, { q, k });
    const auto weights = graph.add(nn::Softmax { .axis = 2 }, { scores });
    const auto mixed = graph.add(nn::AttentionMix {}, { weights, v });
    x = graph.add(nn::Add {}, { x, dense(mixed, "output", width, width) });

    const auto wide = dense(norm(x, "norm2"), "expand", width, 4 * width, nn::Activation::Gelu);
    return graph.add(nn::Add {}, { x, dense(wide, "reduce", 4 * width, width) });
}
```

`HubertPhonemeModel` is built this way: seven convolutions, one block function called twelve times, and a linear layer.

Attention is two layers with a softmax between them, so you can reach the weights in the middle. A third value given to `AttentionScores` is added to the scores of each key, and a large negative number there hides that key. `AttentionScores { .heads = heads, .causal = true }` hides from every position the ones after it. Any other mask is a `Combine` between the scores and the softmax.

**Some weights are not in the file as the kernels want them.** Three ways to give them:

- **A part of another weight.** `torch.nn.MultiheadAttention` keeps query, key and value in one tensor: `graph.part(in_proj, 0, { width, width })` is the first, and `width * width` elements later comes the next.
- **Values you computed.** `graph.weight(TensorData)` holds them in the graph. HuBERT folds the weight normalisation of one convolution into its weights this way. A window or a filter bank goes in the same way.
- **Folded into a neighbour.** At inference a batch normalisation after a convolution is only a scale and a shift of that convolution's weights and bias. `TensorKernels::fold_batch_norm` does it.

---

### Looking inside

Any value can be kept and read like an output:

```cpp
Detector inspected;
const auto frames = inspected.graph.steps().front().result;
inspected.graph.keep(frames);

InferenceExecutionContext looking(inspected.graph, *weights);
looking.set(inspected.audio, { 1, 1, samples.size() }, samples);
looking.record();

const std::vector<float> features = looking.read(frames);
const auto held = looking.tensor(frames);
```

`read` copies to the host. `tensor` gives the same values as a `TensorContainer` that stays on the device until something reads it, with its `device_address()`. Later runs leave it as it is for as long as you hold it.

---

### Your own kernel

`Custom` is a layer made of two functions: one says what shape comes out, the other gives the stages that compute it. This one is Snake, `x + sin(a * x)^2 / a` with an `a` for each channel, which neural vocoders use for its sense of period. Its kernel is written beside it:

```cpp
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"

using namespace MayaFlux::Portal::Graphics;
using MayaFlux::Kakshya::GpuDataFormat;
```

```cpp
const nn::SpecKernel wave(ShaderSpec::Assemble {}
        .addressed()
        .ssbo("x", BindingDirection::Input, GpuDataFormat::FLOAT32)
        .ssbo("alpha", BindingDirection::Input, GpuDataFormat::FLOAT32)
        .ssbo("result", BindingDirection::Output, GpuDataFormat::FLOAT32)
        .pc("channels", GpuDataFormat::UINT32)
        .pc("steps", GpuDataFormat::UINT32)
        .kernel(MF_KERNEL([](float* x, float* alpha, float* result, uint channels, uint steps, uint i) {
            if (i >= channels * steps)
                return;
            float a = alpha[i / steps];
            float s = sin(a * x[i]);
            result[i] = x[i] + s * s / a;
        }))
        .build());

const InferenceGraph::Custom snake {
    .shape = [](std::span<const TensorSpec> inputs) -> std::expected<TensorSpec, std::string> {
        if (inputs.size() != 1 || inputs[0].rank() != 2) {
            return std::unexpected("takes one value of [channels, steps]");
        }
        return inputs[0];
    },
    .stages = [wave](const InferenceGraph::CustomCall& call) {
        const auto channels = static_cast<uint32_t>(call.result.shape[0]);
        const auto steps = static_cast<uint32_t>(call.result.shape[1]);
        return std::vector {
            nn::kernel_stage(wave, { call.input_addresses[0], call.weight_addresses[0], call.result_address }, size_t { channels } * steps, channels, steps),
        };
    },
};
```

The body is GLSL. It names its buffers and numbers as declared, and `i` counts as far as you ask `kernel_stage` to. The last workgroup runs past that, so the kernel compares. `SpecKernel` compiles it on first use and keeps it.

A kernel in a file of its own works as well, through the `shader_path` of a `DependencyStage`. Its push constants begin with the addresses, as `buffer_reference` blocks.

Add it like any layer, with its weight: `graph.add(snake, { x }, { graph.weight({ "snake.alpha", { 64 } }) })`. State is named the same way. Every stage sees what the stages before it wrote.

A step that changes a small part of a large value sets `.in_place = true`. Its stages find the values of the first input at `call.result_address` and write only what changes. The step takes over the memory of that input, or a copy of it when something else still reads it, so the input stays what it was for every other step. The result holds as many elements as the input.

---

## Every layer

All are in `Yantra::TensorKernels`, and their fields are described in `Yantra/Inference/Layers.hpp`. `...` stands for any number of axes, run one after another. Biases may be left out.

| Layer | Values it takes | Weights | What it gives |
|---|---|---|---|
| `FrameAudio` | `[context + chunks * chunk]` | | `[chunks, 1, context + chunk + pad]`, each frame mirrored at its end |
| `Conv1d`, `GroupedConv1d` | `[batch, channels, time]` | `[out, in / groups, kernel]`, bias | `[batch, out, time]` |
| `Conv2d` | `[batch, channels, height, width]` | `[out, in / groups, height, width]`, bias | `[batch, out, height, width]` |
| `Conv3d` | `[batch, channels, depth, height, width]` | `[out, in / groups, depth, height, width]`, bias | `[batch, out, depth, height, width]` |
| `ConvTranspose` | `[batch, channels, time]`, `[batch, channels, height, width]` or `[batch, channels, depth, height, width]` | `[in, out / groups]` and a kernel for each axis, bias | the same axes, made longer |
| `Linear` | `[..., in, positions]` | `[out, in]`, bias | `[..., out, positions]` |
| `Lstm` | `[..., steps, width]`, and a state of `[..., 2, hidden]`. A second value is the state to start from | input `[4 * hidden, width]`, hidden `[4 * hidden, hidden]`, a bias for each. With `projected`, hidden is `[4 * hidden, projected]` and a matrix `[projected, hidden]` comes last | `[..., steps, hidden]`, or as wide as `projected` |
| `Gru` | as `Lstm`, with a state of `[..., 1, hidden]` | as `Lstm`, with 3 rows for 4 | `[..., steps, hidden]` |
| `Rnn` | as `Gru`, by `tanh` or, with `relu`, by ReLU | as `Lstm`, with 1 row for 4 | `[..., steps, hidden]` |
| `Recall` | none, and one state | | what the state holds after the steps before it |
| `Retain` | a value of the shape of its one state, which then holds it | | the value. `carry` adds both |
| `Normalize` | any | scale and shift, as long as the axis, or as what comes before it with `NormAffine::Outer` | the same shape. With `.centred = false` it divides by the root mean square and leaves the mean in |
| `Softmax` | any | | the same shape |
| `AttentionScores` | queries and keys `[..., heads * width, positions]`, and an addition for each key | | `[..., heads, queries, keys]`. With `causal`, no query sees a key after its own position |
| `AttentionMix` | scores and values | | `[..., heads * width, queries]` |
| `DeformAttention` | values, offsets, scores and references | | `[heads * width, queries]` |
| `Add` | two of one shape | | the same shape |
| `Combine` | two whose extents agree or are 1, lined up at the last axis | | their sum, difference, product, quotient, larger or smaller, angle, whole quotient and remainder, 1 or 0 for a comparison, or the first with a number put where the second is not 0 |
| `Map` | any | | `function(scale * x + shift)`, with any `Activation`. Some read `first` and `second`, such as the slope of a leaky ReLU or the bounds of a clamp. `Sin` and `Cos` are the same on every device: within 1e-7 as far as 10000 and 1e-6 as far as 100000. Past that floats are too far apart for a turn |
| `Pad` | any | | one axis made longer at either end: a number, mirrored, held or wrapped around |
| `Reduce` | any | | sum, mean, largest or smallest along an axis, which is dropped |
| `Scan` | any | | the same shape: each element with all before it along an axis, as their sum, product, largest or smallest. With `places`, where that lies |
| `Fourier` | real values. With `inverse`, `[..., bins, ..., 2]` | | `[..., points / 2 + 1, ..., 2]`, the real and the imaginary part of each bin last. With `inverse`, the samples again. With `complex`, `[..., points, ..., 2]` both ways. Any length up to 65535, and powers of two up to 4194304. One along each axis makes a transform of planes or volumes |
| `Magnitude` | `[batch, 2 * channels, time]`, real half then imaginary | | `[batch, channels, time]` |
| `Pool` | `[..., channels, depth, height, width]` | | the largest or the average of each window. Planes and sequences are volumes with extents of 1. `rounds_up` is PyTorch's `ceil_mode` |
| `Rotate` | `[..., pairs, positions]`, then the cosines and the sines | | the same order |
| `MaxPool`, `PixelShuffle`, `Resize` | `[..., channels, height, width]` | | the same order |
| `GridSample` | a plane `[batch, channels, height, width]` and places `[batch, rows, columns, 2]`, x then y from -1 to 1 | | `[batch, channels, rows, columns]`. A volume has a depth ahead of its height, and places of x, y and z |
| `Largest` | `[..., extent]` | | `[..., keep]`, the largest values along the last axis or where they lie |
| `Sort` | any | | the same shape, each line along an axis in order, or with `places` where each value was. Equal values keep their order, and what is not a number comes last, or first when `descending` |
| `Gather` | any, and places with as many axes | | the elements those places name along an axis. An extent of 1 among the places serves every line, and a negative place counts from the end |
| `Scatter` | a value, places as for `Gather`, and a source `[..., places, ...]`. Written along `axis`, or joined by `op` with what is there | | the shape of the first |
| `Concat`, `Slice` | any | | joined along an axis, or a run of one. Given a second value, a `Slice` is as long as that value is along `like`. It counts from the end with `from_end`, and leaves some there with `leave`. One or two numbers say where it begins and how many it takes at each run |
| `Constant` | none | one | the weight, as a value |
| `Lookup` | whole numbers of any shape | `[rows, width]` | `[width, ...]`, the row each number picks. One that names no row gives values that are not a number |
| `Positions` | any | | 0, 1, 2 and on, as many as the value is long along `like` |
| `Columns` | `[rows, columns]` | | chosen columns, gathered at a stride or repeated |
| `Permute` | up to four axes | | the axes in another order |
| `Reshape` | any | | the same memory under another shape. One extent may be 0 for the rest, and any may be `Reshape::as_axis(i)`, the input's own |

`Conv1d`, `GroupedConv1d`, `Conv2d` and `Linear` take ReLU, sigmoid or GELU as their `activation`, which runs in the same kernel.

A recurrent layer is up to 768 wide. Everything runs in float32.

---

Where to go from here: the [Yantra guide](GPGPU-Guide.md) for the operations built on the library's own models, [IO Guide](IO-Guide.md) for tensor files, and `Yantra/Inference/Models/` for Silero and HuBERT in full.

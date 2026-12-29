# Relations: Tables That Decide

*A guide to `RelationNetwork`, and six compositions built from it.*

A `RelationNetwork` is a table of numbers and an ordered list of rules that rewrite it once per block. It owns no sound, picture or physics. Other networks, nodes and simulations sit at its edges, and the relation decides what flows between them, in what order, for how long and in what shape.

The document has two halves, and they are different kinds of thing. Part 1 is the starter tutorial: what each piece does, mostly as code, small enough to read in order and try one at a time. Part 2 is not a tutorial. It is five complete pieces, written to be run, listened to and watched, then changed: every number in them is a first guess meant to be tuned by ear and eye. Read Part 1 to learn the parts; open Part 2 to play.

Sources: [RelationNetwork.hpp](../src/MayaFlux/Nodes/Network/RelationNetwork.hpp), [RelationSlot.hpp](../src/MayaFlux/Nodes/Network/RelationSlot.hpp), [RelationOperators.hpp](../src/MayaFlux/Nodes/Network/Operators/RelationOperators.hpp), [WalkOperator.hpp](../src/MayaFlux/Nodes/Network/Operators/WalkOperator.hpp), [RewriteOperator.hpp](../src/MayaFlux/Nodes/Network/Operators/RewriteOperator.hpp).

## Listen and watch

Each of the first six pieces in Part 2 was recorded live from the code in this document. Audio is on SoundCloud and the video is on YouTube, shared by private link or unlisted. Nothing is sampled. The video of 2.6 is trimmed and retimed slightly to keep its picture in step with its sound.

- 2.1 A climb of noise, written as a table: [listen](https://soundcloud.com/grunfeld/mayaflux-relations-2-1-a-climb/s-33gMUcQPUTZ)
- 2.2 Life as resonance: [listen](https://soundcloud.com/grunfeld/mayaflux-relations-2-2-life-as/s-IthrC6U4yEP)
- 2.3 Twelve bodies on their own paths: [listen](https://soundcloud.com/grunfeld/mayaflux-relations-2-3-twelve/s-bwaTeFRLTfM)
- 2.4 A drone written one mode at a time: [listen](https://soundcloud.com/grunfeld/mayaflux-relations-2-4-a-drone/s-Po5GNrZnQH8)
- 2.5 A plant that is heard: [listen](https://soundcloud.com/grunfeld/mayaflux-relations-2-5-a-plant/s-8rXYhSKoc0E)
- 2.6 Ink in a tank, turned by a walk: [watch](https://youtu.be/m0Z7G5s7YwA)

## Where it sits

```mermaid
flowchart LR
    subgraph IN["numbers in"]
        N["slot.node"]
        S1["Source callable"]
        S2["Source network, i"]
    end
    subgraph R["RelationNetwork"]
        SL["slots: level, active, block"]
        OP["rules, in the order added"]
        SL <--> OP
    end
    subgraph OUT["decisions out"]
        E["on_enter, on_leave"]
        M["map: c_i, current, any parameter"]
        O["Combine outputs"]
        P["map_parameter, one slot per element"]
        ST["Step bodies: any code"]
    end
    N --> SL
    S1 --> OP
    S2 --> OP
    OP --> E
    OP --> M
    SL --> O
    OP --> P
    OP --> ST
```

---

# Part 1. Starter tutorial: how it works

## 1.1 One block

```
process_batch(frames):
    for op in chain, in the order added:   op.set_slots(slots);  op.begin_block()   // mapped parameters are read here, once
    for op in chain, in the order added:   op.process(frames)
    publish output 0 of the first publishing operator, scaled by set_output_scale()
```

```mermaid
sequenceDiagram
    participant Net as RelationNetwork
    participant Ops as operators, in order
    participant Src as sources
    Net->>Ops: set_slots, then begin_block, for each
    Ops->>Src: read every mapped source, once
    Net->>Ops: process(frames), for each
    Ops-->>Net: slots rewritten, blocks filled
    Net->>Net: publish output 0, apply output scale
```

```mermaid
flowchart LR
    A["Step, Walk<br/>set level, active"] --> B["Advance<br/>node slots to blocks"]
    B --> C["Derive<br/>blocks to blocks, per frame"]
    C --> D["Combine<br/>blocks to outputs"]
    D --> E["network buffer<br/>output 0"]
```

The order operators are added in is the program. Usual order: `Rewrite`, `Step`/`Walk`, `Advance`, `Derive`s, `Combine`. Every mapped source is read before any rule runs, so it shows state as of the end of the previous block.

## 1.2 Slots

```cpp
auto n = std::make_shared<RelationNetwork>() | Audio[0];

n->add_slot({ .name = "a", .node = vega.Sine(220.0, 1.0) });    // level follows the node
n->add_slot({ .name = "gate", .active = false });               // a bit; its changes are events
const auto v = n->add_slot({ .name = "v", .level = 0.3 });      // no node: a variable
n->add_slots({ { .name = "x" }, { .name = "y" } });

n->get_slot(v).level = 0.5;               // the record itself
n->get_node_output(v);                    // its level
n->get_node_audio_buffer(v);              // what it published this block (zeros if inactive)
n->find_slot_index("gate");
n->get_slot(v).set_active(false);         // runs on_leave if it was true
n->get_slot(v).on_enter.push_back([] { /* ... */ });
```

`add_slot` returns the index; keep indices, never references (a later `add_slot` can reallocate). Add slots, operators and callbacks outside `process_batch()`.

## 1.3 AdvanceOperator

```cpp
n->add<AdvanceOperator>();

// per slot, per block:
//   node, active       block = the node over the whole block    level = its last value
//   node, inactive     block = zeros                            level = its last value (the node keeps running)
//   no node, active    block = level, repeated                  level unchanged
//   no node, inactive  block = zeros                            level unchanged
```

Node hooks (`on_impulse`, `on_phase_wrap`, ...) fire while `Advance` evaluates the node. Put it after rules that change activity this block, before `Derive` and `Combine`. It has no parameters.

## 1.4 CombineOperator

```cpp
auto c = n->add<CombineOperator>(n->slot_count());        // rows = slots, columns = outputs
auto c2 = n->add<CombineOperator>(n->slot_count(), 2);    // two outputs
auto c3 = n->add<CombineOperator>(table);                 // a shared_ptr<Weights> you hold; one output per column

c->weights()->fill(0.0);                  // default: slot -> output 0 at 1.0, all else 0
c->weight(2, 0) = 1.0;                    // slot 2 into output 0 (atomic cell, any thread; throws out_of_range outside the table)
c->weight(0, 1) = 0.5;

c->output(0).combine([](std::span<const double> v) { return std::max(v[0], v[1]); });   // a function instead of the sum
c->output(0).clear_combine();

c->weights()->assign(n->slot_count(), 1, 1.0);    // the table does not grow with slots; this resizes and re-seeds
n->get_output_block(1);                           // any output; only output 0 of the first publisher is the network's buffer
```

## 1.5 DeriveOperator

Per frame: read the input slots' values, call the rule, write the target's block; the target's `level` becomes the block's last value. Place after `Advance`.

```cpp
namespace D = Kinesis::Discrete;

// plain: a function of the frame's inputs
n->add<DeriveOperator>(y, std::vector<size_t> { x }, [](std::span<const double> in) { return std::tanh(3.0 * in[0]); });

// target among its own inputs reads its previous frame: a recurrence
n->add<DeriveOperator>(y, std::vector<size_t> { x, y }, [](std::span<const double> in) { return in[1] + 0.01 * (in[0] - in[1]); });

// coefficients: the rule's numbers live in the operator
auto mix = n->add<DeriveOperator>(y, std::vector<size_t> { a, b, c }, D::weighted_sum, std::vector<double> { 0.5, 0.3, 0.2 });
mix->set_parameter("c0", 0.8);            // direct
mix->map("c1", Source(n, lfo));           // every block, from any source
mix->query_state("c1");  mix->get_coefficients();  mix->set_coefficients({ 0.2, 0.2, 0.6 });

// no inputs: a source with no node
n->add<DeriveOperator>(y, std::vector<size_t> {}, D::lorenz_attractor, D::lorenz_state(1.0 / rate));
n->add<DeriveOperator>(y, std::vector<size_t> {}, D::rotor_bank, D::rotor_bank_state(steps, scales));
// also: phasor_bank, kuramoto, coupled_map_lattice; table_lookup, step_sequence, horner, ...  (see Kernels.hpp)

// gate: returns bool; the block holds 0 or 1 and the target's active follows it
n->add<DeriveOperator>(g, std::vector<size_t> { a, b }, D::comparator, D::comparator_state(0.2));
n->add<DeriveOperator>(g, std::vector<size_t> { a, b, c }, D::signals_at_least, D::signals_at_least_state(2));
n->add<DeriveOperator>(g, std::vector<size_t> { a, b, c }, D::input_truth_table, D::input_truth_table_state(3, 0b10010110));
n->add<DeriveOperator>(g, std::vector<size_t> { clk, data }, D::clocked_register, D::clocked_register_state(8, 3));
n->add<DeriveOperator>(g, std::vector<size_t> { s, r }, D::set_reset_latch, D::set_reset_latch_state());
n->add<DeriveOperator>(g, std::vector<size_t> { x, lo, hi }, D::window_comparator, std::vector<double> {});

// your own gate: exactly bool, (const vector<double>&, span<double>)
n->add<DeriveOperator>(g, std::vector<size_t> { a, b },
    [](const std::vector<double>& in, std::span<double> c) { return in[0] > c[0] && in[1] < c[1]; },
    std::vector<double> { 0.0, 0.4 });
```

```mermaid
flowchart LR
    I["input slots<br/>this frame's values"] --> K["rule"]
    C["coefficient array<br/>owned by the operator"] <--> K
    MAP["map c_i, set_parameter"] --> C
    K --> B["target block and level"]
    K -. "gate form" .-> A["target active"]
    A -. "on a change" .-> EV["on_enter, on_leave"]
```

The coefficient kernel sees the frame's inputs as its window, in the order listed; kernels that generate their own signal ignore it. A slot counts as high above the kernel's threshold (0.5 by default). An inactive input contributes zeros. Gate kernels of the one-input or time shapes (`hysteresis_gate`, `edge_divider`, `bernoulli_gate`, `galois_lfsr`, `state_machine`, `step_pattern`, `refractory_gate`, `one_shot`) are not accepted by `Derive`.

## 1.6 Events

```cpp
n->get_slot(g).on_enter.push_back([body] { body->excite(0.3); });          // g became active
n->get_slot(g).on_leave.push_back([body] { body->set({ .decay = 0.04 }); });   // g became inactive

slot.set_active(true);       // from a Step, a Walk, a gate, or your own code; runs callbacks only on a real change
```

```mermaid
stateDiagram-v2
    [*] --> Inactive: added with active false
    Inactive --> Active: set_active true, runs on_enter
    Active --> Inactive: set_active false, runs on_leave
```

Callbacks run inside the block, on the thread processing it, so they follow the audio-thread rules.

## 1.7 StepOperator

```cpp
auto step = n->add<StepOperator>([](const std::shared_ptr<StepOperator>& self, std::span<RelationSlot> slots, uint32_t frames) {
    slots[0].set_active(slots[1].level > self->parameter("floor"));    // self->parameter(name): 0 if never set
    slots[2].level += 1.0;                                             // a variable
});
step->map("floor", Source(n, 3));
```

Once per block, every slot in hand. State lives in the lambda's captures (`mutable` to change it). Place it before `Advance` for a write to apply this block. `Advance` overwrites the `level` of slots that have a node, so write node-less slots.

## 1.8 map and Source

```cpp
op->map("name", 0.3);                                            // a constant
op->map("name", vega.Sine(0.1, 50.0));                           // a node's last output
op->map("name", Source(n, 3));                                   // network->get_node_output(3), this network or another
op->map("name", Source([body] { return body->get_modes().front().amplitude; }));   // any callable
op->unmap("name");                                               // mapping again replaces
```

Works on `Step` (any name), `Derive` (`"c<i>"`) and `Walk` (`"current"`). What `Source(network, i)` returns depends on the network: a relation's slot level, but a `ModalNetwork`'s mode `i` raw oscillator output (the waveform, not its amplitude). To read how much a body rings, use a callable.

## 1.9 WalkOperator

```cpp
auto table = std::make_shared<Kinesis::Stochastic::Weights>(n->slot_count(), n->slot_count());
table->uniform_excluding_self();                                         // or (*table)(r, c) = ...; table->normalize_row(r);

auto walk = n->add<WalkOperator>(table, WalkOperator::Pick {}, 6);       // step by itself every 6 blocks
auto hand = n->add<WalkOperator>(table);                                 // idle until driven
hand->advance();  hand->jump(3);  hand->current();
hand->map("current", Source([] { return pick_an_index(); }));            // jumps when the value changes
n->add<WalkOperator>(table, [](std::span<const double> row) { return my_choice(row); });   // custom Pick
```

```mermaid
flowchart LR
    T["Step, task or hook<br/>rewrites the shared table"] -.-> R
    R["row of the current slot"] --> P["pick a successor<br/>weighted draw or your Pick"]
    P --> L["current: set_active false<br/>on_leave"]
    L --> E["next: set_active true<br/>on_enter"]
```

Slots are the states, one active at a time. A step reads the current slot's row, picks a successor, then deactivates the current slot and activates the next, so `on_leave` and `on_enter` fire. A one-hot row is deterministic; a row summing to zero stays put. The table is shared: rewrite it from anywhere.

## 1.10 RewriteOperator

A grammar inside the network. It holds a word, a sequence of typed symbols, and replacements that rewrite every symbol of it at once, as an L-system does. It is the one operator that touches no slots: the word sits beside the table, and other operators read it.

```cpp
using Rewrite = RewriteOperator;

auto g = n->add<Rewrite>(Rewrite::Config {
    .axiom = Rewrite::symbols_from_text("A"),     // the starting word
    .max_word_length = 4096,                      // every bound is explicit
    .max_generations = 8 });

g->replace('A', "AB");                     // a character is its own symbol id
g->replace('B', "A");

if (g->rewrite(4) == Rewrite::RewriteResult::REWRITTEN) {   // ABAABABA, built off the audio path
    (void)g->submit();                                       // becomes the active word at the next block
}
```

The grammar's own numbers are a struct of `Control` members you describe and declare, so a rule reads `rate` by name and not by index:

```cpp
struct Grammar {
    Control rate;
    Control angle;
};
MF_DESCRIBE(Grammar)

g->declare<Grammar>();                     // once, before the first rewrite()
```

A symbol is an id and up to eight numbers: `Rewrite::Symbol { 'A', 1.0, 90.0 }`. Ids are numbers, so a character literal works and so does any other value. Symbols no replacement names, brackets and turtle commands among them, copy through unchanged.

```cpp
// a successor is a callable: numbers in, symbols out
g->replace('A', [](const Rewrite::Symbol& s, Rewrite::Environment, const Rewrite::EmitSymbol& emit) {
    emit(Rewrite::Symbol { 'A', s.parameters[0] * 0.5 });
    emit(Rewrite::Symbol { 'N', s.parameters[0] });
});

// a full replacement: left < predecessor > right, if predicate, with a weight
g->replace(Rewrite::Replacement {
    .predecessor = 'F',
    .left = { '+' },                              // the symbols before it, in word order
    .right = { ']' },                             // and after it
    .predicate = [](const Rewrite::Symbol&, Rewrite::Environment e) { return e.controls<Grammar>().rate.value() > 0.5; },
    .successor = Rewrite::text_successor("L") });

// stochastic: a positive weight makes a choice among the matching weighted replacements
g->replace('F', "F[+F]F[-F]F", 1.0);
g->replace('F', "F[+F]F", 1.0);
g->replace('F', "F[-F]F", 2.0);
g->generator().seed(7);                           // a Kinesis::Stochastic::Stochastic; seed it to repeat a word
```

```mermaid
flowchart LR
    subgraph P["producer lane, never process_batch"]
        R["rewrite steps<br/>draft word"] --> S["submit"]
    end
    S -->|"one word, at a block boundary"| A["active word<br/>read by active_symbols"]
    A --> ST["Step, or any code on the network lane<br/>reads it"]
    A -->|"old word handed back"| R
```

Replacements apply in the order they were added:

- The first replacement whose predecessor, context and predicate match wins. Unless it has a positive weight: then one of the matching weighted replacements of that symbol is drawn in proportion to its weight.
- Context is the symbols next to the predecessor in word order, skipping the ids in `Config::ignore`. It does not follow brackets.
- A callback receives `Environment`: `controls<C>()`, `inputs`, the whole `word` and the symbol's `position`, so a replacement can read a neighbour's numbers.
- Every symbol is rewritten from the word as it was, so a generation is parallel. `rewrite(n)` makes `n` generations and keeps none of them if a bound refuses one.

Three words for three places:

- The draft is what `rewrite()` builds and `restore_axiom()` resets. It lives on the producer lane, and `draft_word()` returns it, so a producer can read what it has just rewritten before it submits.
- A submitted draft waits for the network. `submit()` returns `BUSY` while one is waiting.
- The active word is what the network reads, through `active_symbols()`, from an operator added after the Rewrite. `active_generation()` tells another thread which one is active.

```cpp
n->add<StepOperator>([g](const std::shared_ptr<StepOperator>&, std::span<RelationSlot>, uint32_t) {
    for (const auto& symbol : g->active_symbols()) { /* a score, a path, a table of targets */ }
});

g->set<Grammar>({ .rate = 0.7 });                 // read by callbacks as e.controls<Grammar>().rate.value()
g->set<Grammar>({ .rate = lfo });                 // or a node, read as it is when each rewrite() begins
g->map("rate", Source(n, 3));                     // or driven every block, like any operator parameter
g->restore_axiom();                               // the draft only; submit() to make it active
```

`rewrite()` allocates and takes time in proportion to the word, so it never runs inside a block. Call it from setup, a worker, or any thread that is not the audio thread, and only one thread at a time. The block does one thing: it swaps the submitted word in, and it frees nothing.

## 1.11 Other networks

```cpp
// out, element by element (one slot per mode, exactly): ModalNetwork "amplitude" multiplies each mode, "detune" moves each by level * 100 cents
body->map_parameter("amplitude", damp);
body->map_parameter("detune", bend);
// the same two mappings, typed, in one call: body->set({ .amplitude = damp, .detune = bend });

// output modes
net->set_output_mode(OutputMode::AUDIO_SINK);        // default, routed with | Audio[...]
net->set_output_mode(OutputMode::AUDIO_COMPUTE);     // computed, placed with vega.NetworkAudioBuffer(ch, 512, net) | Audio[...]
net->set_output_mode(OutputMode::GRAPHICS_BIND);     // state exposed to renderers and simulations; net | Graphics
```

A network that only computes still needs to be registered (`| Audio[0]` or equivalent) to be processed.

## 1.12 Limits

- Slots, operators, nodes and mappings change outside `process_batch()`.
- `rewrite()`, `submit()` and `restore_axiom()` run on one non-audio thread. The network never calls them.
- A word has a fixed maximum length and generation count, and a symbol at most eight numbers.
- `Step` bodies, `Source` callables and callbacks run on the processing thread.
- Sources and mapped parameters have a one-block lag; only `Derive` is per frame.
- `Combine` weights do not grow with slots.
- State is numeric (doubles) and finite.

---

# Part 2. Compositions: against expectation

These are pieces, not API examples. Each is a complete program that makes something to hear or see, and each is meant to be run first, understood second and then bent: change the gestures, the weights, the maps and the timings, and the piece becomes yours. They assume Part 1 and use it freely, without stopping to explain.

Six pieces. Each takes something built for one thing and uses it for another: a bit-crusher as a climb, a cellular automaton as a spectrum, a resonator with no strike as a drone, a coefficient rule as a fractal, a model of plant growth as a score, a direction of gravity as a room. The relation is what makes that a decision instead of a hack. The fractal is folded away on purpose, because it is the one piece that does its work on the CPU.

## 2.1 A climb of noise, written as a table

A quiet sine sits in one buffer as a key. A noise generator sits in another. The noise passes through two `LogicProcessor`s: the first combines its bits with the key's, plane by plane, at a chosen word width; the second keeps or drops whole lobes of what came out, with a gate that clocks on the signal's own rising edges. Seven gestures are written as a ladder from sparse to dense: dust, a sub rumble, needles, a grid, a register lattice, a sheet, and a void that follows the sheet.

The relation is the score. Each gesture is a slot, and a `Walk` steps between them every half second. The table it reads is built from four edge lists, one per kind of move: stay, climb one rung, step back, and from the top fall into the void. Every time a gesture is entered, the voice and the key also swap sides with a short crossfade, so the sound moves across the room as it climbs. The entered column is worn down and the whole table is pulled a little back toward the written one, so a path that was taken once is less likely the next time round and the climb never repeats exactly.

```mermaid
flowchart LR
    TB["edge lists<br/>stay, climb, back, fall"] --> WALK["Walk, every half second"]
    WALK -->|"on_enter"| SET["noise, key,<br/>both processors, gain"]
    WALK -->|"on_enter"| MOVE["route_buffer<br/>voice and key"]
    WALK -->|"on_enter"| WEAR["wear the entered column"]
    WEAR --> TB
    SET --> NZ["noise"] --> SH["LogicProcessor 1<br/>plane gate against the key"] --> TH["LogicProcessor 2<br/>lobe gate"] --> OUT["buffer"]
```

```cpp
void noise_chooser()
{
    namespace D = Kinesis::Discrete;
    using Gate = Nodes::Generator::Logic;
    using Kind = Kinesis::Stochastic::Algorithm;

    struct Gesture {
        uint64_t rule;
        uint32_t planes;
        Kind kind;
        double spread;
        double hz;
        double gain;
        std::function<std::shared_ptr<Gate>()> lobes;
    };

    const auto seed = [] { return static_cast<uint32_t>(get_uniform_random(1.0, 4.0e9)); };
    const auto always = [] { return std::make_shared<Gate>([](double) { return true; }); };
    const auto thinned = [seed](double p) {
        return [seed, p] { return std::make_shared<Gate>(D::bernoulli_gate, D::bernoulli_gate_state(p, seed(), 0.0)); };
    };

    const auto gestures = std::make_shared<const std::vector<Gesture>>(std::vector<Gesture> {
        { 0b0110, 12, Kind::NORMAL, 5.0, 6100.0, 0.50, thinned(0.05) },
        { 0b0100, 14, Kind::BROWNIAN, 1.0, 41.0, 0.90, always },
        { 0b1110, 2, Kind::UNIFORM, 1.0, 9600.0, 0.35, thinned(0.5) },
        { 0b1000, 3, Kind::UNIFORM, 1.0, 1760.0, 0.45,
            [] { return std::make_shared<Gate>(D::edge_divider, D::edge_divider_state(16, 0, 0.0)); } },
        { 0b1001, 5, Kind::NORMAL, 3.0, 1300.0, 0.40,
            [] { return std::make_shared<Gate>(D::galois_lfsr, D::galois_lfsr_state(0xB400U, 1U, 0.0)); } },
        { 0b0110, 8, Kind::UNIFORM, 1.0, 220.0, 0.30, always },
        { 0b1000, 1, Kind::UNIFORM, 1.0, 55.0, 0.04, thinned(0.002) },
    });

    const size_t count = gestures->size();
    const size_t top = count - 2;
    const size_t hush = count - 1;
    const uint32_t channels = std::max(1U, Config::get_global_stream_info().output.channels);

    const auto table_gate = [](uint64_t rule) {
        return std::make_shared<Gate>(D::input_truth_table, 2, D::input_truth_table_state(2, rule));
    };

    auto noise = vega.Random(Kind::UNIFORM);
    auto tone = vega.Sine(110.0, 0.3);
    auto key = vega.NodeBuffer(0, 512, tone) | Audio[0];
    auto voice = vega.NodeBuffer(1, 512, noise) | Audio[1];

    auto& gain = make_persistent(0.0);

    auto shape = create_processor<Buffers::LogicProcessor>(voice, table_gate(gestures->front().rule));
    shape->add_key(key);
    shape->set_modulation_function([&gain](double word, double) { return gain * word; });

    auto thin = create_processor<Buffers::LogicProcessor>(voice, gestures->front().lobes());
    thin->set_modulation_type(Buffers::LogicProcessor::ModulationType::ZERO_ON_FALSE);

    Kinesis::EdgeList stay, climb, back;
    for (size_t i = 0; i < hush; ++i) {
        stay.emplace_back(i, i);
        if (i < top) {
            climb.emplace_back(i, i + 1);
            back.emplace_back(i + 1, i);
        }
    }

    auto table = std::make_shared<Kinesis::Stochastic::Weights>(count, count);
    table->apply_edges(stay, 3.0, false, false);
    table->apply_edges(climb, 1.2, false, false);
    table->apply_edges(back, 0.3, false, false);
    const Kinesis::EdgeList fall { { top, hush } };
    const Kinesis::EdgeList wake { { hush, hush }, { hush, 0 }, { hush, 1 } };
    table->apply_edges(fall, 1.5, false, false);
    table->apply_edges(wake, 0.5, false, true);
    const Kinesis::Stochastic::Weights written = *table;

    auto n = std::make_shared<RelationNetwork>() | Audio[0];
    for (size_t i = 0; i < count; ++i) {
        n->add_slot({ .name = "gesture" + std::to_string(i), .active = false });
        n->get_slot(i).on_enter.push_back([=, &gain] {
            const auto& g = (*gestures)[i];
            noise->set_type(g.kind);
            noise->set_normal_spread(g.spread);
            tone->set_frequency(static_cast<float>(g.hz));
            shape->set_bit_planes(g.planes);
            shape->update_logic_node(table_gate(g.rule));
            thin->update_logic_node(g.lobes());
            gain = g.gain;

            route_buffer(voice, static_cast<uint32_t>(i % channels), 0.4);
            route_buffer(key, static_cast<uint32_t>((channels - 1 - i % channels) % channels), 0.4);

            for (size_t row = 0; row < count; ++row) {
                for (size_t col = 0; col < count; ++col) {
                    (*table)(row, col) = 0.8 * table->get(row, col) + 0.2 * written.get(row, col);
                }
                (*table)(row, i) = 0.6 * table->get(row, i);
                table->normalize_row(row);
            }
        });
    }

    n->add<WalkOperator>(table, WalkOperator::Pick {}, static_cast<uint32_t>(0.5 * Config::get_sample_rate() / Config::get_buffer_size()));
}
```

What the relation decides: where the climb goes next. The path is written as edges, so it always feels like a climb, and the wear on the table is the only randomness that is not a coin inside a gesture. Each gesture uses a different part of the machinery: the sheet is an XOR of eight planes against a low key, the grid a one-bit-wide AND against a high one so it comes out pitched, the lattice a shift register clocked on the signal's own lobes so its gating repeats like data, the needles and the dust a coin on each lobe, the sub a random walk read through fourteen planes so only its slow motion survives. An eighth gesture is one more entry in `gestures`; the edge lists follow the count. `apply_edges` is the closest thing Kinesis has to a ladder: a self pair is a stay, and each call writes one weight, so the four moves read as four numbers.

The contrast: a bit-crusher and a lobe gate are the whole signal path, and the relation turns them into a climb that remembers where it has been. The numbers in each gesture and the five weights are meant to be tuned by ear.

## 2.2 Life as resonance

A ring of 21 cells runs an elementary cellular automaton (rule 90: a cell becomes true when exactly one of its two neighbours is). Each cell is a single resonating partial, one harmonic of 55 Hz. A cell being born strikes its partial and lengthens its decay. A cell dying shortens its decay to a few milliseconds. The automaton is not heard as a rhythm. Its spectrum is: partials appear, ring for as long as they stay alive, and are cut when they die.

```mermaid
flowchart LR
    S["Step every 40 blocks<br/>next = left XOR right"] --> A["cell.set_active"]
    A -->|"born: on_enter"| B["decay multiplier 3.0<br/>excite"]
    A -->|"dies: on_leave"| D["decay multiplier 0.04"]
```

```cpp
void life_as_resonance()
{
    constexpr size_t cells = 21;

    auto n = std::make_shared<RelationNetwork>() | Audio[0];

    for (size_t i = 0; i < cells; ++i) {
        n->add_slot({ .name = "cell" + std::to_string(i), .active = false });

        auto partial = vega.ModalNetwork(std::vector<double> { 1.0 }, 55.0 * static_cast<double>(i + 1), 1.0)
            | Audio[i % 2];
        partial->set_output_scale(0.03);
        partial->set({ .decay = 0.04 });

        n->get_slot(i).on_enter.push_back([partial] {
            partial->set({ .decay = 3.0 });
            partial->excite(0.7);
        });
        n->get_slot(i).on_leave.push_back([partial] { partial->set({ .decay = 0.04 }); });
    }

    n->add<StepOperator>([born = false, tick = 0u](const std::shared_ptr<StepOperator>&, std::span<RelationSlot> cell, uint32_t) mutable {
        if (!born) {
            cell[cells / 2].set_active(true);
            born = true;
        }
        if (++tick % 40 != 0) {
            return;
        }

        std::array<bool, cells> next {};
        for (size_t i = 0; i < cells; ++i) {
            next[i] = cell[(i + cells - 1) % cells].active != cell[(i + 1) % cells].active;
        }
        for (size_t i = 0; i < cells; ++i) {
            cell[i].set_active(next[i]);
        }
    });
}
```

What the relation decides: the state of every cell, each step, from its neighbours, in a `Step`. Activity is the state, so entering and leaving are the two events the sound needs.

The contrast: a cellular automaton is a grid of bits, and here it is a bank of resonators whose lifetimes are the bits. Change the XOR to another rule, or the period 40, and the spectrum behaves differently. 21 is not a power of two, because rule 90 on a power-of-two ring with one seed collapses to nothing.

## 2.3 Twelve bodies on their own paths

Twelve bodies at unrelated tunings, each excited tens of times per second by its own fast slot at low gain, so each is a continuous texture, not a series of strikes. A second, very slow slot per body decides which ear it sits in. Each change calls `route_network` with a four second fade, so bodies are always part way between ears, and the overlaps keep changing because no two slow rates agree.

```mermaid
flowchart LR
    T["tick sine, fast"] --> H["truth table: sign"] -->|"on_enter"| X["excite"]
    D["drift sine, very slow"] --> S["truth table: sign"]
    S -->|"on_enter"| R1["route_network to ear 1, 4 s"]
    S -->|"on_leave"| R0["route_network to ear 0, 4 s"]
```

```cpp
void drifting_cloud()
{
    namespace D = Kinesis::Discrete;
    constexpr size_t bodies = 12;
    constexpr uint32_t per = 4;

    auto n = std::make_shared<RelationNetwork>() | Audio[0];
    for (size_t i = 0; i < bodies; ++i) {
        const double k = static_cast<double>(i);
        n->add_slots({ { .name = "tick", .node = vega.Sine(31.0 + 4.7 * k, 1.0) },
            { .name = "drift", .node = vega.Sine(0.031 + 0.0173 * k, 1.0) },
            { .name = "hit" },
            { .name = "side" } });
    }
    n->add<AdvanceOperator>();

    for (size_t i = 0; i < bodies; ++i) {
        const auto first = static_cast<uint32_t>(i) * per;
        auto body = vega.ModalNetwork(8, 90.0 * std::pow(2.0, 0.29 * static_cast<double>(i)),
                        ModalNetwork::Spectrum::STRETCHED)
            | Audio[i % 2];
        body->set_output_scale(0.05);

        n->add<DeriveOperator>(first + 2, std::vector<size_t> { first },
            D::input_truth_table, D::input_truth_table_state(1, 0b10, 0.0));
        n->add<DeriveOperator>(first + 3, std::vector<size_t> { first + 1 },
            D::input_truth_table, D::input_truth_table_state(1, 0b10, 0.0));

        n->get_slot(first + 2).on_enter.push_back([body] { body->excite(0.12); });
        n->get_slot(first + 3).on_enter.push_back([body] { route_network(body, { 1 }, 4.0); });
        n->get_slot(first + 3).on_leave.push_back([body] { route_network(body, { 0 }, 4.0); });
    }
}
```

What the relation decides: how often each body is driven and where it sits, and the two are unrelated per body. A one-input truth table with threshold 0 is a sign detector. The code does not change if the count goes from twelve to forty.

## 2.4 A drone written one mode at a time

A resonant body that is never struck. A relation of one slot per mode holds the amplitudes of fourteen partials, and a `Step` writes each of them into the body every block with `excite_mode`, so the body sounds for as long as the program runs. The same slots rise and fall at unrelated slow rates, and a slow control sets how fast the upper partials fall off. A second relation of one slot per mode detunes the partials through per-element mapping. The body is spread over two channels by `route_network` with a time map for each: two triangle waves at unrelated speeds, so how much of the body sits in each ear wanders and never repeats.

```mermaid
flowchart LR
    C["control: tilt, lean"] -->|"Source"| AMP["relation: one slot per mode<br/>levels are amplitudes"]
    C -->|"Source"| BEND["relation: one slot per mode<br/>levels are detune"]
    AMP -->|"Step: excite_mode i, level"| BODY["body<br/>never struck"]
    BEND -->|"map_parameter detune"| BODY
```

```cpp
void written_drone()
{
    constexpr size_t modes = 14;
    constexpr double rate_hz = 48000.0;

    auto body = vega.ModalNetwork(modes, 73.4, ModalNetwork::Spectrum::INHARMONIC, 3.0) | Audio[0];
    body->set_output_scale(0.4);
    route_network(body,
        { { 0, Kinesis::TimeMaps::triangle(0.0, 1.0, 0.040, 1.0) },
            { 1, Kinesis::TimeMaps::triangle(0.0, 1.0, 0.031, 0.0) } },
        std::numeric_limits<double>::infinity());

    auto control = std::make_shared<RelationNetwork>() | Audio[0];
    const auto tilt = control->add_slot({ .name = "tilt", .node = vega.Sine(0.021, 1.0) });
    const auto lean = control->add_slot({ .name = "lean", .node = vega.Sine(0.013, 1.0) });
    control->add<AdvanceOperator>();

    auto amp = std::make_shared<RelationNetwork>() | Audio[0];
    auto bend = std::make_shared<RelationNetwork>() | Audio[0];
    for (size_t i = 0; i < modes; ++i) {
        amp->add_slot({});
        bend->add_slot({});
    }

    auto write = amp->add<StepOperator>([body, time = 0.0](const std::shared_ptr<StepOperator>& self, std::span<RelationSlot> slots, uint32_t frames) mutable {
        time += static_cast<double>(frames) / rate_hz;
        const double rolloff = 0.6 + 1.6 * (0.5 + 0.5 * self->parameter("tilt"));
        for (size_t i = 0; i < slots.size(); ++i) {
            const double k = static_cast<double>(i);
            const double breath = 0.5 + 0.5 * std::sin(0.31 * (1.0 + 0.173 * k) * time + 1.9 * k);
            slots[i].level = 0.55 * breath / std::pow(1.0 + k, rolloff);
            body->excite_mode(i, slots[i].level);
        }
    });
    write->map("tilt", Source(control, tilt));

    auto warp = bend->add<StepOperator>([](const std::shared_ptr<StepOperator>& self, std::span<RelationSlot> slots, uint32_t) {
        for (size_t i = 0; i < slots.size(); ++i) {
            slots[i].level = 0.35 * self->parameter("lean") * std::sin(1.7 * static_cast<double>(i));
        }
    });
    warp->map("lean", Source(control, lean));

    body->map_parameter("detune", bend);
}
```

What the relation decides: the spectrum of a sustained sound, partial by partial, every block. Nothing here is struck, so nothing decays: the body is an additive bank whose per-partial amplitudes are a table that other rules rewrite. The per-mode amplitude never needed a setter because `excite_mode(i, level)` already is one.

The contrast: this is a physical model of a resonating object with its excitation removed. The `"amplitude"` mapping is not used on purpose: it multiplies what is already there, so it shapes a decay and cannot hold a sound up.

## 2.5 A plant that is heard

Lindenmayer wrote his grammars to describe how algae and plants grow: a word, a replacement for every letter, all letters rewritten at once. Prusinkiewicz drew the words with a turtle and got trees. Here the same grammar is read as music instead of drawn.

The word is a plant. `F` is a stem, `[` and `]` are a fork and the return to it, `+` and `-` bend the climb two steps of a scale up or down. Three stochastic replacements say how a stem grows: with two side shoots, with one on the left, or with one on the right. Three generations grow the plant. Then the replacements are cleared and one with context takes their place, and one more generation ripens it: a stem that is directly followed by `]` is a tip, and a tip becomes a leaf, `L`.

The word is read depth first, one symbol at a time, by a turtle that keeps a height and a stack. A stem strikes the body for its depth, trunk, branch or twig, at its height, and then grows one step of a three octave pentatonic scale higher, so the trunk climbs and wraps. A leaf strikes a separate, higher body. A fork remembers the height, the return restores it, so every branch is heard starting from the note it left. Each launch grows a different plant, because the generator is not seeded.

```mermaid
flowchart LR
    AX["axiom F"] --> GROW["3 generations<br/>F: three weighted text replacements"]
    GROW --> RIPEN["new replacement with context<br/>F right of ]: tip becomes L"]
    RIPEN --> SUB["submit"]
    SUB --> TURTLE["Step: turtle<br/>pitch, stack of forks"]
    TURTLE -->|"F, by depth"| STEMS["trunk, branch, twig bodies"]
    TURTLE -->|"L"| LEAVES["leaf body"]
```

```cpp
void plant_that_is_heard()
{
    using Rewrite = RewriteOperator;

    constexpr Rewrite::SymbolId stem = 'F';
    constexpr Rewrite::SymbolId leaf = 'L';
    constexpr Rewrite::SymbolId fork = '[';
    constexpr Rewrite::SymbolId back = ']';
    constexpr Rewrite::SymbolId rise = '+';
    constexpr Rewrite::SymbolId fall = '-';

    constexpr std::array<double, 5> scale { 1.0, 9.0 / 8.0, 5.0 / 4.0, 3.0 / 2.0, 5.0 / 3.0 };

    const auto make_body = [](uint32_t channel, double scale_out) {
        auto body = vega.ModalNetwork(8, 110.0, ModalNetwork::Spectrum::INHARMONIC) | Audio[channel];
        body->set_output_scale(scale_out);
        return body;
    };
    const std::array bodies { make_body(0, 0.10), make_body(1, 0.08), make_body(0, 0.06) };
    const auto leaves = make_body(1, 0.05);

    auto n = std::make_shared<RelationNetwork>() | Audio[0];
    auto plant = n->add<Rewrite>(Rewrite::Config {
        .axiom = Rewrite::symbols_from_text("F"),
        .max_word_length = 1024,
        .max_generations = 5 });

    plant->replace(stem, "F[+F]F[-F]F", 1.0);
    plant->replace(stem, "F[+F]F", 1.0);
    plant->replace(stem, "F[-F]F", 1.0);
    if (plant->rewrite(3) != Rewrite::RewriteResult::REWRITTEN) {
        return;
    }

    plant->clear_replacements();
    plant->replace(Rewrite::Replacement {
        .predecessor = stem,
        .right = { back },
        .successor = Rewrite::text_successor("L") });
    if (plant->rewrite(1) != Rewrite::RewriteResult::REWRITTEN || plant->submit() != Rewrite::SubmitResult::SUBMITTED) {
        return;
    }

    const auto step_frames = static_cast<uint64_t>(Config::get_sample_rate() * 0.11);
    n->add<StepOperator>([plant, bodies, leaves, scale, step_frames, elapsed = uint64_t {}, cursor = size_t {},
                             height = 0, depth = size_t {}, forks = std::array<int, 8> {}](
                             const std::shared_ptr<StepOperator>&, std::span<RelationSlot>, uint32_t frames) mutable {
        const auto word = plant->active_symbols();
        if (word.empty()) {
            return;
        }

        elapsed += frames;
        if (elapsed < step_frames) {
            return;
        }

        elapsed %= step_frames;
        if (cursor >= word.size()) {
            cursor = 0;
            height = 0;
            depth = 0;
        }

        const int span = static_cast<int>(scale.size()) * 3;
        const auto step = static_cast<size_t>(((height % span) + span) % span);
        const double pitch = 110.0 * scale[step % scale.size()] * std::ldexp(1.0, static_cast<int>(step / scale.size()));
        switch (word[cursor++].id) {
        case stem: {
            const auto& body = bodies[std::min<size_t>(depth, bodies.size() - 1)];
            body->set({ .frequency = pitch });
            body->excite(0.6 / (1.0 + 0.5 * static_cast<double>(depth)));
            ++height;
            break;
        }
        case leaf:
            leaves->set({ .frequency = pitch * 2.0 });
            leaves->excite(0.3);
            break;
        case fork:
            if (depth < forks.size()) {
                forks[depth] = height;
            }
            ++depth;
            break;
        case back:
            if (depth > 0) {
                --depth;
                if (depth < forks.size()) {
                    height = forks[depth];
                }
            }
            break;
        case rise:
            height += 2;
            break;
        case fall:
            height -= 2;
            break;
        default:
            break;
        }
    });
}
```

What the relation decides: what the plant is. The grammar holds the whole piece as a word before the first block, and the network hands it to the audio path in one move, with nothing allocated or freed inside a block. The turtle in the `Step` is the only thing that runs per block, and all it does is read.

The contrast: a grammar made to describe growth, used as a score. Depth is register, because a fork sends the stem to a different body. A branch is heard in its turn, depth first, so a plant that forks three times plays as one long line with its returns. Change the three stem replacements and the plant changes character: a trunk with rare side shoots is a slow melody, an even `F[+F]F[-F]F` is a thicket. The ripening replacement is the only one with context. The length of the line, `0.11`, and the scale are the first numbers to tune.

## 2.6 Ink in a tank, turned by a walk

A closed tank holds a pool of ink. Three bars cross at its centre, a jungle gym the ink has to pour around. Gravity does not stay put: a `Walk` over six slots, one per face of the box, turns it every five seconds, so the pool pours across the bars to a new floor, folds over itself and settles. The whole flow is on the GPU, a 64 by 64 by 64 volume solved every frame, and its surface is extracted and drawn there as a lit mesh. The relation does not touch the fluid. It decides where gravity points, and what the room does about it.

The room is a resonant box. Each turn strikes it at a new pitch, one of six just ratios, so the walk over faces is also a walk over notes. A low body sounds about two seconds later, when the ink has had time to land. For a while after each turn, a few soft drops fall, left or right, and then it is quiet until the next turn. The two lamps swing with gravity, so the light always comes from the new ceiling.

```mermaid
flowchart LR
    W["Walk, every 5 s<br/>six faces"] -->|"on_enter"| G["buoyancy direction<br/>ink falls away from the face"]
    W -->|"on_enter"| L["key and fill lamps"]
    W -->|"on_enter"| T["tank: pitch from the face, struck"]
    W -->|"on_enter"| H["weather: energy 1,<br/>arrival timer"]
    H --> S["Step: the weight lands,<br/>drops fall while energy lasts"]
    G --> V["VolumeGridBuffer<br/>flow, on the GPU"] --> M["isosurface mesh, lit"]
```

```cpp
#include "MayaFlux/Buffers/Shaders/SDFMeshProcessor.hpp"
#include "MayaFlux/Buffers/State/BuoyancyProcessor.hpp"
#include "MayaFlux/Nexus/Pheme/InfluenceList.hpp"

void six_faces()
{
    using Volume = Buffers::VolumeGridBuffer;

    const std::array<glm::vec3, 6> up {
        glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0),
        glm::vec3(0, -1, 0), glm::vec3(0, 0, 1), glm::vec3(0, 0, -1)
    };

    const Kinesis::Lattice3D lattice {
        .resolution = glm::uvec3(64U),
        .bounds = { .min = glm::vec3(-1.0F), .max = glm::vec3(1.0F) }
    };

    auto window = create_window({ "Six faces", 1280, 720 });

    constexpr std::array<double, 6> walk { 1.0, 9.0 / 8.0, 5.0 / 4.0, 3.0 / 2.0, 5.0 / 3.0, 15.0 / 8.0 };

    auto tank = vega.ModalNetwork(6, 98.0, ModalNetwork::Spectrum::INHARMONIC) | Audio[0];
    tank->set_output_scale(0.10);
    auto weight = vega.ModalNetwork(4, 36.7, ModalNetwork::Spectrum::INHARMONIC) | Audio[1];
    weight->set_output_scale(0.20);
    auto drops = vega.ModalNetwork(3, 440.0, ModalNetwork::Spectrum::HARMONIC) | Audio[0];
    drops->set_output_scale(0.05);

    struct Weather {
        double energy {};
        int arrives { -1 };
    };
    const auto weather = std::make_shared<Weather>();
    const double blocks_per_second = Config::get_sample_rate() / Config::get_buffer_size();

    auto ink = vega.VolumeGridBuffer(lattice,
                   std::vector<Volume::FieldDecl> {
                       { "velocity", sizeof(glm::vec4), true, { .variance = Kinesis::VectorVariance::ContravariantRelative } },
                       { "velocity_prev", sizeof(glm::vec4), false },
                       { "divergence", sizeof(float), false },
                       { "pressure", sizeof(float) },
                       { "density", sizeof(float) },
                       { "bars", sizeof(float) } },
                   Volume::SurfaceConfig { .field_name = "density", .resolution = glm::uvec3(64U), .threshold = 0.4F })
        | Graphics;

    ink->seed("velocity", Kinesis::VectorField { [](glm::vec3) { return glm::vec3(0.0F); } });
    ink->seed("pressure", Kinesis::SpatialField { [](glm::vec3) { return 0.0F; } });
    ink->seed("density", Kinesis::SpatialField { [](glm::vec3 p) { return glm::smoothstep(0.10F, 0.22F, p.y); } });
    ink->seed("bars", Kinesis::SpatialField { [](glm::vec3 p) {
        const glm::vec3 a = glm::abs(p);
        const glm::bvec3 on = glm::lessThan(a, glm::vec3(0.07F));
        const bool bars = (on.x ? 1 : 0) + (on.y ? 1 : 0) + (on.z ? 1 : 0) >= 2;
        return bars || std::max({ a.x, a.y, a.z }) > 0.90F ? 1.0F : 0.0F;
    } });

    const auto flow = ink->setup_flow({
        .velocity = "velocity",
        .divergence = "divergence",
        .pressure = "pressure",
        .solid = "bars",
        .scratch = "velocity_prev",
        .time_step = 1.0F / 30.0F,
        .viscosity = 0.0004F,
        .carried = { Volume::FlowConfig::Carried { .field = "density" } },
        .buoyancy = Volume::FlowConfig::Buoyancy {
            .temperature = "density",
            .density = "density",
            .direction = up[2],
            .temperature_gain = 0.0F,
            .density_gain = 3.0F },
    });

    ink->setup_rendering({ .target_window = window, .fragment_shader = "triangle_lit.frag.spv" });
    ink->mesh_processor()->set_axis_palette(glm::vec3(0.10F, 0.35F, 0.95F), glm::vec3(0.95F, 0.25F, 0.55F), glm::vec3(0.10F, 0.85F, 0.70F));
    auto draw = ink->get_render_processor();
    draw->set_view_transform_source([start = std::chrono::steady_clock::now()] {
        const float a = 0.12F * std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        return Kinesis::look_at_perspective(glm::vec3(3.2F * std::sin(a), 1.4F, 3.2F * std::cos(a)),
            glm::vec3(0.0F), 0.8F, 16.0F / 9.0F, 0.1F, 20.0F);
    });

    auto lamps = std::make_shared<Nexus::InfluenceList>();
    lamps->bind(draw);
    const auto key = lamps->target();
    const auto fill = lamps->target();
    const auto shine = [key, fill](const glm::vec3& travel) {
        Nexus::InfluenceBlock sun;
        sun.shape = static_cast<uint32_t>(Nexus::SourceShape::Directional);
        sun.direction = travel;
        sun.intensity = 3.0F;
        sun.color = glm::vec3(1.0F, 0.9F, 0.8F);
        key(sun);
        sun.direction = -travel;
        sun.intensity = 1.0F;
        sun.color = glm::vec3(0.5F, 0.65F, 1.0F);
        fill(sun);
    };
    shine(-up[2]);

    auto n = std::make_shared<RelationNetwork>() | Audio[0];
    for (size_t i = 0; i < up.size(); ++i) {
        n->add_slot({ .name = "face" + std::to_string(i), .active = false });
        n->get_slot(i).on_enter.push_back([=] {
            flow.buoyancy->set_direction(up[i]);
            tank->set({ .frequency = 98.0 * walk[i] });
            tank->excite(0.8);
            route_network(tank, { i % 2 == 0 ? 1U : 0U }, 3.0);
            weather->energy = 1.0;
            weather->arrives = static_cast<int>(2.2 * blocks_per_second);
            shine(-up[i]);
        });
    }

    n->add<StepOperator>([=](const std::shared_ptr<StepOperator>&, std::span<RelationSlot>, uint32_t) {
        if (weather->arrives >= 0 && --weather->arrives < 0) {
            weight->set({ .frequency = 36.7 * walk[static_cast<size_t>(get_uniform_random(0.0, 5.99))] });
            weight->excite(0.9);
        }
        weather->energy *= 0.9985;
        if (get_uniform_random() < 0.012 * weather->energy) {
            drops->set({ .frequency = 440.0 * walk[static_cast<size_t>(get_uniform_random(0.0, 5.99))] });
            drops->excite(get_uniform_random(0.1, 0.3));
            route_network(drops, { get_uniform_random() < 0.5 ? 0U : 1U }, 1.5);
        }
    });

    auto table = std::make_shared<Kinesis::Stochastic::Weights>(up.size(), up.size());
    table->uniform_excluding_self();
    n->add<WalkOperator>(table, WalkOperator::Pick {},
        static_cast<uint32_t>(5.0 * Config::get_sample_rate() / Config::get_buffer_size()));

    schedule_metro(1.0 / 60.0, [ink] { ink->mesh_processor()->set_dirty(); }, "reextract", Vruta::ProcessingToken::FRAME_ACCURATE);

    window->show();
}
```

What the relation decides: the direction of gravity, from a table, with the light and the notes following it. Nothing in the fluid is written by hand. The flow stages are built once by `setup_flow`, and a turn is one call to `set_direction` on the buoyancy stage it returned.

The contrast: buoyancy was made to lift smoke, and here a single field is both the temperature and the density with the temperature gain at zero, so it only ever sinks, and a `Walk` over faces turns the direction. A relation made to hold numbers decides which way a fluid falls.

Four things in this piece decide whether it draws at all:

- `setup_flow` returns stages and `mesh_processor()` returns the mesh stage, but both types are only declared in `VolumeGridBuffer.hpp`. Include `BuoyancyProcessor.hpp` and `SDFMeshProcessor.hpp` to call anything on them.
- The surface is extracted when the mesh stage is dirty and not again. A simulation changes its field every frame, so the `schedule_metro` on the frame token marks the stage dirty each frame. Without it the first surface is all you see.
- A lit shader shows nothing without a light. The key lamp travels from the ceiling and a fainter fill travels the other way, because a surface lit only from one side goes black where its normal faces away. A directional lamp's `direction` is the way the light travels.
- The tank is closed by the solid field: a shell a few cells thick, along with the bars. Ink never reaches the border of the lattice, so the surface closes. A pool that touches the border is cut flat there and reads as a hole.

The numbers to tune first: the five seconds between turns (the `Walk` rate), `density_gain` (how fast the ink falls), `viscosity` (how thick it looks), the six ratios in `walk`, and the lamp colours. Extraction at 64 cubed reserves about 225 MB of vertex storage for the worst case. `time_step` is one thirtieth of a second per frame, so the piece runs at its written speed on a display that keeps thirty frames a second or more.

<details>
<summary><b>2.7 Fractals from coefficient arrays</b>: deliberately CPU side, and not the fast way to draw a fractal</summary>

> **Read this first.** This piece throws forty-eight thousand points a second on the CPU and puts them on a canvas that is uploaded as a texture every frame. It is slow on purpose, to show that a coefficient rule can hold a picture. The frame rate drops as the window grows. MayaFlux draws this kind of thing far faster on the GPU, and 2.6 is a better guide to what the framework is built for.


An iterated function system is a handful of affine maps and the odds of picking each. A fractal is the pattern a point leaves when it is thrown through a randomly chosen map, over and over. That is a coefficient rule: the maps are the array, the point is a recurrence kept in the same array, and a node-less random slot picks which map this frame. The rule runs once per frame, so it throws forty-eight thousand points a second. A `Step` drops them on a canvas and a procedural texture shows the canvas on the GPU.

The relation decides which fractal. A `Walk` chooses between four systems (a triangle, a fern, a dragon curve and a Levy C curve), and the chosen system's numbers are not swapped in but eased into the live array, so the picture does not cut from one to the next. It melts. The in-between pictures are systems nobody wrote, and the piece opens on one: the live array starts as the halfway point between the dragon curve and the Levy C curve, a spiral no one drew, and eases into the dragon over the first few seconds, so the first picture is never a known one.

```mermaid
flowchart LR
    DICE["slot with a Random node<br/>one number per frame"] --> RULE["Derive, coefficient form<br/>pick a map, throw the point<br/>array holds maps and the point"]
    RULE -->|"block of canvas cell numbers"| STEP["Step: fade and plot the canvas<br/>ease the array toward the target"]
    WALK["Walk over four systems"] -->|"on_enter: target numbers"| STEP
    STEP -->|"set_coefficients"| RULE
    STEP --> CANVAS["canvas<br/>shared floats"]
    CANVAS --> TEX["ProceduralTextureNode<br/>| Graphics"]
```

```cpp
void fractal_conductor()
{
    constexpr size_t side = 256;
    constexpr size_t maps = 4;
    constexpr size_t first_map = 8;
    constexpr size_t first_odds = first_map + 6 * maps;

    const auto system = [](std::array<double, 4> window, std::vector<std::array<double, 7>> rules) {
        std::vector<double> numbers(first_odds + maps, 1.0);
        numbers[2] = window[0];
        numbers[3] = window[1];
        numbers[4] = window[2];
        numbers[5] = window[3];
        numbers[6] = static_cast<double>(side);
        numbers[7] = static_cast<double>(side);
        double total = 0.0;
        for (const auto& rule : rules) {
            total += rule[6];
        }
        double running = 0.0;
        for (size_t k = 0; k < maps; ++k) {
            const bool used = k < rules.size();
            for (size_t j = 0; j < 6; ++j) {
                numbers[first_map + 6 * k + j] = used ? rules[k][j] : 0.0;
            }
            running += used ? rules[k][6] : 0.0;
            numbers[first_odds + k] = used ? running / total : 1.0;
        }
        return numbers;
    };

    const std::array<std::vector<double>, 4> systems {
        system({ 0.0, 1.0, 0.0, 1.0 }, { { 0.5, 0, 0, 0.5, 0, 0, 1 }, { 0.5, 0, 0, 0.5, 0.5, 0, 1 }, { 0.5, 0, 0, 0.5, 0.25, 0.433, 1 } }),
        system({ -5.2, 5.2, -0.2, 10.2 }, { { 0, 0, 0, 0.16, 0, 0, 0.01 }, { 0.85, 0.04, -0.04, 0.85, 0, 1.6, 0.85 }, { 0.2, -0.26, 0.23, 0.22, 0, 1.6, 0.07 }, { -0.15, 0.28, 0.26, 0.24, 0, 0.44, 0.07 } }),
        system({ -0.7, 1.3, -0.5, 1.5 }, { { 0.5, -0.5, 0.5, 0.5, 0, 0, 1 }, { -0.5, -0.5, 0.5, -0.5, 1, 0, 1 } }),
        system({ -0.6, 1.6, -0.6, 1.6 }, { { 0.5, -0.5, 0.5, 0.5, 0, 0, 1 }, { 0.5, 0.5, -0.5, 0.5, 0.5, 0.5, 1 } }),
    };

    auto opening = systems[2];
    for (size_t i = 2; i < opening.size(); ++i) {
        opening[i] = 0.5 * (systems[2][i] + systems[3][i]);
    }

    const auto throw_point = [](std::span<const double> in, std::span<double> c) {
        size_t k = 0;
        while (k + 1 < maps && in[0] > c[first_odds + k]) {
            ++k;
        }
        const double* m = &c[first_map + 6 * k];
        const double x = m[0] * c[0] + m[1] * c[1] + m[4];
        const double y = m[2] * c[0] + m[3] * c[1] + m[5];
        c[0] = x;
        c[1] = y;

        const double u = (x - c[2]) / (c[3] - c[2]);
        const double v = (y - c[4]) / (c[5] - c[4]);
        if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) {
            return -1.0;
        }
        return std::floor((1.0 - v) * c[7]) * c[6] + std::floor(u * c[6]);
    };

    auto dice = vega.Random(Kinesis::Stochastic::Algorithm::UNIFORM);
    dice->set_range(0.0, 1.0);

    auto canvas = std::make_shared<std::vector<float>>(side * side, 0.0F);
    auto target = std::make_shared<std::vector<double>>(systems[2]);

    auto n = std::make_shared<RelationNetwork>() | Audio[0];
    const auto roll = n->add_slot({ .name = "roll", .node = dice });
    const auto cell = n->add_slot({ .name = "cell" });
    n->add<AdvanceOperator>();

    auto rule = n->add<DeriveOperator>(cell, std::vector<size_t> { roll }, throw_point, opening);

    n->add<StepOperator>([rule, target, canvas, cell](const std::shared_ptr<StepOperator>&, std::span<RelationSlot> slots, uint32_t) {
        auto numbers = rule->get_coefficients();
        for (size_t i = 2; i < numbers.size(); ++i) {
            numbers[i] += 0.003 * ((*target)[i] - numbers[i]);
        }
        rule->set_coefficients(std::move(numbers));

        for (float& pixel : *canvas) {
            pixel *= 0.992F;
        }
        for (const double index : slots[cell].block) {
            if (index >= 0.0) {
                float& pixel = (*canvas)[static_cast<size_t>(index)];
                pixel = std::min(1.0F, pixel + 0.06F);
            }
        }
    });

    auto director = std::make_shared<RelationNetwork>() | Audio[0];
    auto table = std::make_shared<Kinesis::Stochastic::Weights>(systems.size(), systems.size());
    table->uniform_excluding_self();
    for (size_t i = 0; i < systems.size(); ++i) {
        director->add_slot({ .name = "system" + std::to_string(i) });
        director->get_slot(i).on_enter.push_back([target, systems, i] { *target = systems[i]; });
    }
    director->add<WalkOperator>(table, WalkOperator::Pick {}, 1100, 2);

    auto texture = vega.ProceduralTextureNode(side, side,
                       [canvas](uint32_t x, uint32_t y, uint32_t w, uint32_t) -> glm::vec4 {
                           const float v = (*canvas)[static_cast<size_t>(y) * w + x];
                           const float s = std::sqrt(v);
                           return glm::vec4(s, s * s, 0.1F + 0.5F * v, 1.0F);
                       })
        | Graphics;

    auto window = create_window({ "Fractals from coefficient arrays", 1024, 1024 });
    auto buffer = vega.NodeTextureBuffer(texture, "fractal") | Graphics;
    buffer->setup_rendering({ .target_window = window });
    window->show();
}
```

What the relation decides: which fractal, and every number of it, for every frame. The rule's array holds the maps, the odds of each, the window onto the plane and the point itself, so retuning the array while it runs changes the picture with no change to the rule. Easing the array toward a target is the whole morph.

The contrast: a coefficient rule was built to hold a filter's numbers or a sequence, and here it holds a fractal. `Derive` was never told it was drawing anything.

The array layout: `[x, y, window left, right, bottom, top, canvas width, height, six numbers for each of four maps, four cumulative odds]`. The window and canvas size are part of the array on purpose, so they morph too. The windows and the fade and increment on the canvas (0.992 and 0.06) are set by eye and are the first things to tune. The canvas is plain floats written on the audio thread and read on the graphics side, so a pixel can be seen half updated, and it is not visible.

</details>

## 2.8 Which interaction points each piece uses

| Piece | Decision | Interaction points |
|---|---|---|
| 2.1 noise climb | where a written climb goes next, with wear | `Walk` on a table built from edge lists, `on_enter` reconfiguring a noise source, a key and two `LogicProcessor`s, moving both buffers with `route_buffer`, and wearing the shared table |
| 2.2 life as resonance | state per cell from its neighbours | `Step` writing activity, `on_enter` and `on_leave` both used, a body reconfigured by its slot |
| 2.3 cloud | flow and overlap | gates driving `excite` and `route_network`, one-input truth table as a sign detector |
| 2.4 written drone | spectrum of a sustained sound | one slot per mode, `Step` calling `excite_mode`, ONE_TO_ONE detune, three relations talking through `Source`, `route_network` with a `TimeMap` per channel |
| 2.5 plant | what the plant is, symbol by symbol | `Rewrite` with weighted text replacements and a context replacement, `submit` to the block boundary, a `Step` turtle with a fork stack over three bodies |
| 2.6 ink in a tank | where gravity points, and what the room does about it | `Walk` over six faces, `on_enter` steering a GPU flow stage and two lamps and striking a resonant box, a `Step` timing an arrival and sparse drops from state the callbacks set, the flow and its mesh left entirely to the GPU |
| 2.7 fractals (folded, CPU side) | which fractal, and its every number | per-frame coefficient rule with state in the array, `Walk` choosing a target, `set_coefficients` easing as a morph, canvas into a `ProceduralTextureNode` |

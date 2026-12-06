# sta-engine

A static timing analysis engine in C++17, written from scratch: Liberty, gate-level
Verilog and SDC readers, a levelized timing graph, NLDM delay calculation, and
setup / hold / recovery / removal / output checks. It is checked pin by pin against
Synopsys PrimeTime and Cadence Tempus on two ASAP7 (7 nm) AES designs.

**Result:** on the routed AES core (19,604 cells, 75,957 pins) every arrival, slew
and slack matches PrimeTime within 0.001 ps, which is the rounding of the 3-decimal
output. On a laptop CPU (i7-9750H) a full run takes about 1 s and 105 MB peak memory:
0.6–0.7 s to read 15 Liberty libraries, 0.13 s for the netlist and SDC, 0.13–0.16 s for timing.

## Build and run

```sh
make            # build/sta and build/unit_tests (clang++ or g++, zlib)
make test       # unit tests + end-to-end check on a hand-computed design
make sanitize   # the same tests under AddressSanitizer + UBSan
make lint       # clang-tidy (clang-analyzer, bugprone, performance) + cppcheck: no findings
./scripts/fetch_asap7.sh   # public ASAP7 SS-corner libraries into lib/
```

```sh
./build/sta $(for f in lib/*.lib.gz; do echo -lib $f; done) \
    -verilog design.v.gz -top aes -sdc bench/aes.sdc -paths 3 \
    -dump_pins pins.tsv -dump_endpoints ends.tsv -dump_clock_pins clk.txt
```

The tool prints design statistics, runtime, a per-check summary (endpoints, WNS, TNS,
violating endpoints) and the worst paths with slew, load and delay per stage.
`-dump_pins` writes the early/late, rise/fall arrival and slew and the setup/hold
slack of every pin. Inputs may be gzip-compressed.

## What it does

| Stage | Implementation |
|---|---|
| Liberty | Recursive-descent parser. Reads only the cells the netlist uses; converts units to ps / fF. Handles rise/fall and range capacitance, `when` conditions, and attributes without a trailing `;` (present in ASAP7). |
| Verilog | Structural Verilog: ANSI and non-ANSI ports, buses, part selects, concatenation, replication, `assign`, escaped identifiers, named and positional connections. Flattens the hierarchy with union-find over bit nets. |
| SDC | A small Tcl interpreter (`set`, `$var`, `[cmd]`, braces) with collections. Supports `create_clock`, clock transition/uncertainty, input/output delay (`-max/-min/-clock/-clock_fall`), input transition, load, max transition, `set_false_path -from/-to` on ports, `set_ideal_network`, `all_inputs`, `remove_from_collection`. Unknown commands are an error, so no constraint is silently dropped. |
| Graph | One vertex per pin; net edges and library arcs. Levelized with Kahn's algorithm (combinational loops are broken and counted). The clock network is traced from clock ports through buffers and inverters. |
| Delay | NLDM bilinear interpolation, linear extrapolation outside the table. Late and early analysis with separate rise/fall arrivals; graph-based worst-slew merging; unate, non-unate and edge-triggered arcs. |
| Checks | Setup, hold, recovery, removal from library check arcs, and output-port setup/hold. Conditional check arcs are merged by keeping the most pessimistic. A backward pass gives required times and slack on every pin. |

## Correlation

References: PrimeTime U-2022.12 and Tempus 21.16, same libraries, netlist and SDC,
ideal clocks, no parasitics. `scripts/pt_ref.tcl` and `scripts/tempus_ref.tcl` dump
every pin; `scripts/compare.py` compares the dumps column by column. Clock-network
pins are excluded (`--exclude`, from `-dump_clock_pins`), because the references
report propagated values there while their checks use the ideal clock.

### PrimeTime: routed AES core

19,604 cells after CTS, hold fixing and routing; 3,019 setup and 3,019 hold
endpoints. "Exact" means within 0.0006 ps (PrimeTime dumped with 4 decimals,
the engine with 3).

| Column | Pins compared | Exact | Max \|diff\| (ps) |
|---|---:|---:|---:|
| arrival max rise / fall | 67,882 | 99.8% / 99.7% | 0.001 |
| arrival min rise / fall | 67,882 | 100% / 100% | 0.001 |
| slew max / min (rise and fall) | 67,957 | 100% | 0.001 |
| setup slack | 64,795 | 99.2% | 0.001 |
| hold slack | 64,795 | 99.99% | 0.001 |

All "not exact" pins differ by 0.001 ps, the last printed digit. Setup WNS
182.659 ps, hold WNS 19.684 ps, identical to PrimeTime at endpoint level (3,019
setup and 3,019 hold endpoints, max difference 0.0007 ps).

What made the hold slacks match: PrimeTime looks the setup/hold tables up at both
the early and the late slew of the data pin and keeps the larger margin. Using
only the early slew for hold left 441 endpoints up to 6.16 ps optimistic.

The remaining "timed on one side" counts in the dump are reporting conventions:
PrimeTime gives tie-cell outputs (and the reset pins they drive) a slew of 0,
leaves port pins without arrival attributes, and prints unconstrained slack as
`inf` (the engine prints `NC`; `compare.py` treats them as equal).

### PrimeTime: synthesized AES + DMA system

18,972 cells straight from synthesis, with unbuffered high-fanout nets (the reset
net drives 3,079 pins, 3,354 fF) that push slews to 33,000 ps against a 320 ps table
limit.

| | Engine | PrimeTime |
|---|---:|---:|
| Recovery / setup WNS (ps) | −20,752.63 | −20,752.19 |
| Hold WNS (ps) | −33.705 | −33.71 |
| Hold violating endpoints | 320 | 320 |

91–95% of pins match within 0.0006 ps. The rest differ by at most 2×10⁻⁵ of the
value (largest: 0.9 ps on a 33,000 ps slew), and only downstream of nets driven
far outside the table range.

### Tempus: routed AES core

| | Engine | Tempus |
|---|---:|---:|
| Setup WNS (ps) | 182.66 | 178.97 |
| Hold WNS (ps) | 19.68 | 23.09 |
| Mean \|diff\| late / early arrival (ps) | | 1.8 / 0.5 |

Tempus and PrimeTime disagree with each other on this design too. Probing single
cells showed where Tempus differs:
it rounds delays and slews to 0.1 ps; its default "linear" library interpolation
is curved between grid points (not bilinear) and its output slews sit 0.2–0.4%
above the table at grid points; it clamps input slew to at least 4 ps;
and extrapolation differs at large loads. Its hold WNS is close to what the
engine gives when hold margins use the early data slew only (23.01 ps), so it
does not appear to apply PrimeTime's max-margin rule. The engine keeps standard bilinear interpolation, which
PrimeTime confirms.

## Tests

`tests/data/tiny.lib` is a hand-made library whose tables are linear, so bilinear
interpolation and extrapolation are exact and every expected value can be
derived on paper. `tests/unit_tests.cpp` (58 checks) covers table lookup and
extrapolation, unit conversion, the missing-`;` case, Verilog flattening with
escaped names and concatenation, SDC parsing, hand-computed arrivals, slews and
slacks, early loads from capacitance ranges, the max-margin check rule, and false
paths. `tests/run_small.sh` runs the command-line tool end to end.

## Limitations

- Ideal clocks only (no propagated clock tree delay, no CRPR); one clock domain,
  single-cycle paths.
- No SPEF reading. The command-line tool uses pin capacitance plus `set_load`
  with zero wire delay; the library API takes a lumped wire cap per net
  (`Timer::set_wire_cap`) and a delay and slew degradation per net edge
  (`Timer::set_wire_delay`), which the placer uses for placement-based estimates.
  `Timer::set_net_pi` gives each net a π load (near cap, resistance); a driver
  then sees an effective capacitance computed from its output slew instead of
  the lumped load. Both are estimates, not extracted parasitics.
- NLDM only (no CCS/ECSM), no 3-D tables, no `bus` pins in Liberty.
- No constant propagation, case analysis, multicycle paths or exceptions beyond
  port-based false paths.
- Preset/clear-to-Q arcs are off by default (as in the reference tools);
  `-preset_clear` turns them on.

The benchmark netlists come from a course project and are not included; the
constraint files are in `bench/`.

## Layout

```
src/util.*      file reading (gzip), number parsing
src/liberty.*   Liberty reader, NLDM tables
src/verilog.*   Verilog reader and flattener
src/sdc.*       SDC reader
src/sta.*       timing graph, propagation, checks, required times
src/main.cpp    command-line driver
scripts/        reference dumps (PrimeTime, Tempus), compare.py, fetch_asap7.sh
tests/          unit tests, tiny hand-computed design
bench/          SDC files for the benchmarks
```

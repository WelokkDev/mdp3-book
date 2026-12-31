# bookreplay

CME MDP 3.0 limit order book reconstruction from Databento DBN.

Over five NQ trading days the rebuilt book holds every invariant, and its top
ten levels match the venue's own `mbp-10` at every event boundary. A second
book, built for speed, applies a day in just over a quarter of the time and
never differs from the first. Two fill engines run on top: one sees only the
trade prints, and one holds each order at its place in the rebuilt queue,
which [predicts the venue's real fills](#against-the-venue) lot for lot in 99.6%
of 3,064,251 comparisons and leaves none of the rest unexplained.

## Why

Backtesting on bars cannot answer whether a resting limit order filled at a price
the market touched but did not trade through. That depends on queue position, and
a bar has no queue.

Rebuilding a book from market-by-order is easy to do approximately and hard to
know you got right. Matching the venue's own `mbp-10` at every event boundary
across a real day settles the aggregate. It says nothing about the queue inside.

## Decoder

`DbnReader` reads DBN v3, zstd-framed or raw, for `mbo`, `trades`, `mbp-10`,
`status` and `definition`. It is written from the published spec and reads
records in place. zstd is the library's only third-party dependency.

v1 and v2 files are refused: v3 rewrote `InstrumentDefMsg`, so reading a v2 file
with the v3 struct gives plausible garbage instead of an error.

Every record decodes field-for-field identically to Databento's own decoder on
real CME data: a full `mbo` day (2026-08-05, NQ parent, 28,562,350 records, from
an earlier pull), and 103,318,862 `mbp-10`, 638 `status` and 160 `definition`
records from 2026-08-24 to 28. Two pinned decoders serve as oracles, neither
linked into the library: `databento-dbn`, run in CI on Databento's fixtures and
locally on the corpus, and `databento-cpp`, run in CI. A test-only encoder covers
`ts_out` records, records straddling buffer refills and multi-frame zstd.

`trades` is checked only against a two-record fixture, since `mbo` carries the
prints used here.

## Fills

`Replay` fills orders against trade prints alone. `QueueReplay` takes the same
orders and fills them from their place in the queue; see
[Queue fills](#queue-fills).

| Order type | Fills when |
|---|---|
| Market | first print at or after it goes live, at that price, one tick worse if the other side aggressed it |
| Resting limit | a print goes strictly through its price, filled at its own price |
| Stop | a print at or through the trigger, filled the same way |
| Stop-limit | elected the same way, then rests at its cap |

Four rules the naive version gets wrong:

- Databento's trade `Side` is the aggressor's, so a print aggressed by the other
  side is the touch we are not crossing. The one tick charged for that is a floor
  on the cost of crossing; `ReplayStats::tick_charged_qty` counts the lots that
  paid it.
- Stops are trade-elected, as CME's are. A quote resting at the trigger does not
  fire one.
- CME refuses a stop whose trigger is not strictly beyond the last trade price at
  order entry, and so does this, judged at arrival. The position then shows as
  unprotected.
- OCO is quantity-linked, not cancel-on-first-fill. A fill of *q* on any member
  reduces every sibling by *q*, and a member reaching zero cancels its siblings.
  The two rules agree at one lot, which is how the wrong one survives review.

Latency is three explicit parameters with no defaults: decision to live, fill to
protection armed, cancel to removed. The CLI sweeps a curve across the first.
`NakedWindowScan` measures the gap between an entry filling and its stop reaching
the exchange: whether a print reached the stop first, when, and the worst
excursion in ticks.

## Book

`Book` rebuilds every instrument order by order: a FIFO queue per price level,
the resting order behind every id, and `queue_ahead`, the quantity a fill has to
consume before it reaches a given order. FIFO is what NQ outrights use
(`match_algorithm` 'F'). A pro-rata product has no single queue position, and the
book does not check which it was handed.

The hard part is what a modify does to priority. A price change or a size
increase queues at the tail, and a size that shrinks or holds keeps its place.
An iceberg refreshing its displayed tranche looks like a shrink in aggregate and
still queues at the tail. The fill in front of the M separates the two: after an
F, the M keeps priority only if its size is exactly what the fill left behind.
Level totals are the same either way, so only the order of the
[venue's fills](#against-the-venue) can test the rule.

Each order is stamped from a counter as it is queued or re-queued, so a level's
queue ascends by stamp. That lets something outside the book hold a place in it
with one number: every order stamped at or below it is ahead.

The crossed-book invariant is checked only while the status schema says the
instrument is trading. The venue reports a mid-session halt as a pre-open with a
market-event reason, so `is_trading` decides and not the action. Gating takes
2026-08-26 from 504 crossed boundaries to 0, and all five days pass with every
counter reconciling.

## Depth

`book_diff` replays a day of `mbo` into `Book` and compares its top ten levels
per side with the venue's own `mbp-10` at every event boundary: price, size and
order count.

Across 2026-08-24 to 28, outrights and calendar spreads, inside and outside
trading hours, all 101,474,627 comparisons agree, as do 1,844,195 trade records
and the 40 opening snapshots: every one of the 103,318,862 `mbp-10` records in
the pull. The other 14,769,811 boundaries are checked too, and a book whose top
ten moves while the venue is quiet fails.

The trap is alignment. One packet can carry two events for one instrument with
identical timestamps, and matching on those alone invents divergences. A record's
action, price and size say whose it is: they are those of the last add, cancel or
modify in the event it closes.

What this cannot see is queue order. Force `Book::modify` to always re-queue and
the output is byte-identical on all five days.

## Queue order

`FastBook` is a second order-by-order book, built for replay speed, with `Book`
as its oracle. `book_oracle` replays a day through both and compares:

- every order a record names, its stamp and the quantity ahead of it included;
- every fill's attribution;
- the touch and the top ten at every event boundary;
- every queue in full, every million records and at the end.

Over 2026-08-24 to 28 that is 117,790,822 order checks, 2,387,610 fill checks,
116,244,478 boundary checks and 127 full audits, and the books never differ.

Put the same always-re-queue fault in the fast book and `book_diff --book fast`
is still byte-identical on all five days, while `book_oracle` fails at record
3,480 of 2026-08-26. Both books apply one modify rule, so this checks the fast
book against the reference, not the rule against the venue.

## Queue fills

`QueueReplay` holds each order beside the book, at the place it would have taken
in its queue. A resting order's fills are decided once an event is complete:

| | Fills when | For |
|---|---|---|
| Queue reached | quantity trades at its price beyond what was queued ahead | the excess |
| Traded through | quantity trades at a worse price | that print's size |
| Aggressor rested | an order that traded its way to the price rests there | what it has left, once |
| Crossed, off by default | an order rests at or through the price without trading | that order's size, once |

An order that crosses the touch on arrival walks the displayed depth and rests
the remainder. Market orders and elected stops go no further than a protection
band, which is the product's and so has no default.

- Orders never enter the book, so they have no market impact.
- Crossings are off because no record can say whether a seller would have posted
  at our price into a book that showed our bid.
- Arrivals and cancels are judged on the venue's clock. The capture clock would
  let an order join events that ran before it arrived.
- Orders rest only in continuous trading, so the opening auction is not modelled.
  An order working when trading stops or the book clears is voided and counted.
  Databento's 00:00 UTC weekday snapshot is a clear, so replay a day at a time.
- Hidden and implied liquidity are not in the feed. What an iceberg fills beyond
  its display counts as behind every displayed order.

### Against the venue

`fill_shadow` gives every order added in continuous trading a twin at its own
place in the queue, blind to that order's own records. What the engine's
accounting brings the twin is the prediction; the order's real fills are the
truth. On NQU6 over the five days, per order and event:

| | |
|---|---:|
| Compared | 3,064,251 |
| Agree lot for lot | 3,051,104 |
| Reached, but withdrawn by the venue instead of filled | 11,169 |
| Withdrawn where no print had reached | 1,973 |
| Two icebergs refreshed in one event | 5 |
| Unexplained | 0 |

The withdrawals look like CME's self-match prevention. The test is lopsided: a
filled order's own print always reaches its twin, so counting too much as ahead
shows only on the 11,169, and how much a trade-through brings is not tested.

The tool fails on anything unexplained. Faults planted by hand on 2026-08-26:

| Fault | Unexplained |
|---|---:|
| Fast book re-queues every modify | 2,326 |
| Any reach fills the whole order | 10,133 |
| Trade-throughs are never seen | 259 |
| Every other fill counts as ahead | 1,452 |
| A trade-through is sized as one lot, or as everything | 0, not caught |

`fill_oracle` runs one seeded program of orders over each book. All 310,338
orders, 612,084 fills and every counter agree.

## Throughput

On 2026-08-26, 20,131,692 records, one core of an Apple M5 Pro, AppleClang 21,
the `release` preset (`RelWithDebInfo`), median of five repetitions. The book
rows replay records already decoded into memory, so they time the book and not
zstd:

| | ns per record | allocations |
|---|---:|---:|
| decode, zstd-framed file | 42.6 | |
| decode, raw file | 12.2 | |
| `Book::apply` | 83.6 | 24,094,584 |
| `FastBook::apply` | 22.9 | 141 |
| `Book`, with `top_ten` at every event boundary | 128.5 | 24,094,584 |
| `FastBook`, with `top_ten` at every event boundary | 50.7 | 141 |

End to end, `book_check --status --definition` takes 2.77 s and peaks at 17.4 MB
resident with the reference book, 1.50 s and 9.2 MB with `--book fast`.
`book_diff` gains less, 6.5 s to 4.9 s, because most of its time goes to the
day's 16.5 million `mbp-10` records.

The reference spends its time allocating: each level is a `std::deque`, and
opening one costs a tree node and, on libc++, a 4 KB block. The fast book keeps
its orders in a slab, each level an intrusive list threaded through it, and
addresses levels by tick in pages with a bitmap each, so the touch and the top
ten are bit scans. It allocates only when its storage grows: 29 of the day's 141
allocations come after the opening snapshot. A unit test fails on any allocation
past warm-up.

## Instruments

`InstrumentCatalog` reads each instrument's tick from the `definition` schema. NQ
outrights tick at 0.25 and calendar spreads at 0.05, so 20 ticks is 5.00 on NQU6
and 1.00 on NQU6-NQZ6, and no tick typed by hand serves both. A spread arrives as
one record per leg under its own id; the catalog collapses them into one
instrument and takes outright or spread from the venue's `instrument_class`.

`book_check --definition` checks every priced record against its own instrument's
increment. All five days hold 22 instruments, 12 outrights and 10 spreads, none
off grid. On 2026-08-26 that is 19,804,343 records; re-encode the definition file
with 0.25 as the spread tick and the run fails on 37,327. An increment that
divides the true one goes unseen, since it leaves every price on grid.

## Build

Needs a C++20 compiler, CMake ≥ 3.25 and Ninja. GoogleTest and zstd are fetched
at configure time; `-DBOOKREPLAY_USE_SYSTEM_ZSTD=ON` links an installed zstd.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

`book_check` and `book_diff` take `--book fast`, which needs `--definition` for
its ticks and stops at the first off-grid price, where the reference counts them.
`book_oracle DAY.mbo.dbn.zst --definition DAY.definition.dbn.zst` compares the
two books. `replay_demo --engine queue` runs a script of orders.

```sh
build/release/tools/fill_shadow DAY.mbo.dbn.zst --status DAY.status.dbn.zst \
    --definition DAY.definition.dbn.zst --instrument N
```

`fill_oracle` also takes `--protection-ticks`. The figures above use 48, a
second-hand number for NQ; check the current one.

The corpus is not in the tree, so the test suite runs the tools on a synthetic
day.

The benchmarks are off by default, since they fetch Google Benchmark. Given no
file they replay a synthetic stream, and those numbers describe the generator,
not a trading day.

```sh
cmake --preset release -DBOOKREPLAY_BUILD_BENCHMARKS=ON
cmake --build --preset release
build/release/benchmarks/bookreplay_benchmarks \
    --mbo DAY.mbo.dbn.zst --definition DAY.definition.dbn.zst \
    --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

The Python extension is off by default, since it needs a Python development
environment. It binds order entry and cancellation, `advance_to` and its fills,
the order and statistics views, `load_ticks` and `naked_window_scan`, but not
`QueueReplay` or `InstrumentCatalog`.

```sh
pip install pytest
cmake -S . -B build -G Ninja -DBOOKREPLAY_BUILD_PYTHON=ON
cmake --build build
ctest --test-dir build -L python
```

CI builds GCC and Clang on Linux, AppleClang on macOS and MSVC on Windows with
warnings as errors, runs the suite under ASan and UBSan, builds the Python module
on Linux and Windows, and runs both decoder oracles and every benchmark once.

## Corpus

Every number here but the decoder's 2026-08-05 day comes from one pull, which a
Databento account reproduces:

| | |
|---|---|
| Dataset | `GLBX.MDP3` |
| Schemas | `mbo`, `mbp-10`, `definition`, `status` |
| Symbology | parent, `NQ.FUT`: every outright and every calendar spread in one pull |
| Window | 2026-08-24 to 28, from `00:00 UTC`; a book can only be rebuilt from a snapshot boundary |
| Delivery | batch download |

Databento renormalized GLBX.MDP3 on 2026-08-08, retroactively across all
history, so files pulled before and after that date must not be mixed.

## Licence

MIT; see `LICENSE`. The `.dbn` files under `tests/data` are Databento's own test
vectors, vendored unmodified under Apache-2.0; see `tests/data/NOTICE`.

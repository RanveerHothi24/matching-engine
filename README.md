# Matching Engine

A single-instrument limit order book and matching engine in C++20, built to measure per-order latency and then reduce it. There are two implementations behind the same interface: a simple reference book, and an optimised book that is checked against it on millions of random messages.

> Status: reference and optimised engines done; profiling and write-up (M4) next.

## What it does

- **Price-time priority matching.** Incoming orders trade against the best opposite price first, and within a price level the oldest order fills first.
- **Order types.** Limit orders (good-till-cancel or immediate-or-cancel) and market orders.
- **Cancel and modify.** Reducing an order's quantity keeps its place in the queue; changing its price or increasing its quantity sends it to the back, and a modify that crosses the spread trades immediately.
- **Trades at the maker's price,** reported through an `EventHandler` callback in execution order.
- **Book queries.** Best bid and ask, volume at a price, open quantity per order, and a depth snapshot.

The full rules are documented in [`include/lob/order_book.hpp`](include/lob/order_book.hpp) and pinned down by the tests in [`tests/order_book_test.cpp`](tests/order_book_test.cpp).

## Build and test

Requires CMake 3.20+ and a C++20 compiler (GCC 13+ or Clang 17+). GoogleTest is used if installed, otherwise downloaded at configure time.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Debug build with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DLOB_SANITIZE=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

CI builds and tests every push with GCC and Clang, in Debug (with sanitizers) and Release.

There are three kinds of test:

- **Behaviour tests** (`tests/order_book_test.cpp`): 30 hand-written cases covering matching, priority, market and IOC orders, cancel, modify and rejections. They're typed, so every book implementation runs all of them.
- **Differential test** (`tests/differential_test.cpp`): 1,000,000 random messages (4 seeds of 250,000) through the reference book and the optimised book, comparing results, trades and book state after every message and failing on the first difference. The messages include duplicate and unknown ids, zero quantities, far-away prices, and phases where the book drains to empty and fills back up to around 500 orders. A second differential test places orders at every price within 4,200 ticks of the first one, then cancels, sweeps and moves them, so any range of prices a book treats specially gets both of its edges tested.
- **Unit tests for the id index** (`tests/id_index_test.cpp`): the optimised book's hash table checked against `std::unordered_map` on random inserts, erases and lookups, including keys chosen so they all pile into one corner of the table.

## Design

- **Prices are integer ticks.** Floating point prices make equality checks and level lookups unreliable, so prices are stored as `int64_t` ticks and converted only at the edges.
- **Events go through a callback.** Matching reports trades to an `EventHandler` instead of returning a container, so the hot path does not need to allocate a result per order.
- **One interface, several implementations.** The tests are typed, so every implementation of the book must pass exactly the same suite. This allows a simple reference book and an optimised book to be checked against each other.

### Reference book (`OrderBook`)

- **Price levels are a `std::map` per side** (bids use `std::greater`), so the best price is always `begin()` and adding or removing a level is O(log n).
- **Orders at one price sit in a `std::list`**, which keeps them in arrival order and lets a cancelled order be removed from the middle in O(1).
- **An `unordered_map` from order id to list iterator** finds any order in O(1) for cancel and modify. This works because list iterators stay valid when other orders are added or removed.
- This is deliberately the simple version. Every order and level is its own heap allocation, and following pointers between scattered nodes is bad for the cache.

### Optimised book (`FastOrderBook`)

Same interface and rules, built in three steps, each one tested against the reference and benchmarked on its own:

1. **Pooled orders, queues linked by index.** Orders live in one `std::vector`, and freed slots go on a free list to be reused, so adding an order doesn't allocate. Each level is just the head and tail of its queue, linked through 32-bit indices into the pool. Indices rather than pointers, because an index stays valid when the vector grows.
2. **Flat price levels.** Each side has an array of 4,096 levels covering the prices around the market, so finding a level is one subtraction instead of a tree search. A 64-bit-word bitmap marks which levels have orders, and the next best price is found with `std::countl_zero` / `std::countr_zero`, 64 levels per step. Prices outside the window go to a small `std::map` per side, so any price still works. The window re-centres when the book is empty, which is free because every slot is empty then.
3. **Flat id index and level totals.** The `unordered_map` is replaced by an open-addressing hash table (`include/lob/id_index.hpp`): linear probing in one array, Fibonacci hashing, kept at most half full, and erase shifts later entries back instead of leaving tombstones. Each level also keeps its order count and total quantity, so depth and volume queries don't walk the queue.

After step 3 the optimised book makes no heap allocations per message once it has warmed up (the benchmark counts them).

Trade-offs:

- **A pool hides use-after-free from AddressSanitizer**, since a released slot is still valid memory. The differential tests are the safety net here: they check behaviour, not memory.
- **The window assumes prices cluster.** Orders far from the market fall back to the `std::map`, which is correct but slower.
- **More memory up front.** About 200 KB of level arrays plus pre-sized pools and tables per book, instead of growing from nothing.

## Benchmarks

`./build/lob_bench` replays the same 1,000,000 seeded messages through both books and prints a table for each plus the speed-up (`--book reference` or `--book fast` runs just one). The flow is 50% limit, 35% cancel, 10% modify and 5% market, with the book held at a few thousand resting orders. Latency is per message after a 10% warm-up and includes about 21 ns of timer overhead. The harness repeats the latency run three times per book and reports the middle value of each percentile, since a single run can catch a noisy moment on the machine.

Machine: Intel Core i7-12700H, WSL2 Ubuntu 26.04, GCC 15.2, Release (-O3)

Middle value of three runs, both books measured in the same runs:

| Implementation | Throughput | p50 | p99 | p99.9 | Allocations per message |
| --- | --- | --- | --- | --- | --- |
| Reference (`std::map` + `std::list`) | 11.1 M msgs/sec | 109 ns | 301 ns | 475 ns | 1.08 |
| Optimised | 27.9 M msgs/sec | 66 ns | 174 ns | 317 ns | 0 |

How much each step bought. Each step's commit was rebuilt and run three times on the same day, and each cell is the middle of the three optimised ÷ reference ratios (so the last row can differ slightly from dividing the table above):

| Step | Throughput | p50 | p99 | p99.9 | Allocations per message |
| --- | --- | --- | --- | --- | --- |
| Starting point: straight copy of the reference | 0.99x | 1.00x | 1.00x | 0.98x | 1.08 |
| 1. Pooled orders, index-linked queues | 1.13x | 1.08x | 1.07x | 1.11x | 0.55 |
| 2. Flat price levels | 1.59x | 1.34x | 1.12x | 1.13x | 0.54 |
| 3. Flat id index, level totals | 2.56x | 1.65x | 1.65x | 1.41x | 0 |

The copy row shows the noise: identical code measured within a few percent of itself. Step 1 halved the allocations, but most of the cost was elsewhere. Step 2 sped up the typical operation a lot more than the tail, and made market orders about 15% slower at p50. Step 3 removed the last per-order allocation, and that's when p99 and p99.9 moved properly; market orders ended up faster than the reference too (103 to 88 ns at p50). The p99.9 figures vary the most between runs (from 1.38x to 1.74x across the step 3 runs), which is why each one is repeated.

## Roadmap

- [x] **M0. Spec and scaffold.** Interface, behaviour tests, CMake, CI with sanitizers.
- [x] **M1. Reference book.** A straightforward implementation that passes every test. This becomes the correctness baseline.
- [x] **M2. Benchmark harness.** Deterministic order flow from a fixed seed (adds, cancels, modifies, marketable orders), per-operation latency percentiles and throughput.
- [x] **M3. Optimised book.** No allocation on the hot path, cache-friendly price levels, and differential tests that check it against the reference book on millions of operations.
- [ ] **M4. Profile and write up.** `perf` and a flamegraph before and after, with the results and trade-offs in this README.
- [ ] **Stretch.** Replay real exchange market data; move feed handling to its own thread behind a lock-free single-producer single-consumer queue.

## License

MIT

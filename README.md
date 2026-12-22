# Matching Engine

A single-instrument limit order book and matching engine in C++20, built to measure per-order latency and then reduce it.

> Status: reference engine and benchmark done; optimised engine (M3) in progress.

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

There are two kinds of test:

- **Behaviour tests** (`tests/order_book_test.cpp`): 30 hand-written cases covering matching, priority, market and IOC orders, cancel, modify and rejections. They're typed, so every book implementation runs all of them.
- **Differential test** (`tests/differential_test.cpp`): 1,000,000 random messages (4 seeds of 250,000) through the reference book and the optimised book, comparing results, trades and book state after every message and failing on the first difference. The messages include duplicate and unknown ids, zero quantities, far-away prices, and phases where the book drains to empty and fills back up to around 500 orders. A second differential test places orders at every price within 4,200 ticks of the first one, then cancels, sweeps and moves them, so any range of prices a book treats specially gets both of its edges tested.

## Design

- **Prices are integer ticks.** Floating point prices make equality checks and level lookups unreliable, so prices are stored as `int64_t` ticks and converted only at the edges.
- **Events go through a callback.** Matching reports trades to an `EventHandler` instead of returning a container, so the hot path does not need to allocate a result per order.
- **One interface, several implementations.** The tests are typed, so every implementation of the book must pass exactly the same suite. This allows a simple reference book and an optimised book to be checked against each other.

- **Price levels are a `std::map` per side** (bids use `std::greater`), so the best price is always `begin()` and adding or removing a level is O(log n).
- **Orders at one price sit in a `std::list`**, which keeps them in arrival order and lets a cancelled order be removed from the middle in O(1).
- **An `unordered_map` from order id to list iterator** finds any order in O(1) for cancel and modify. This works because list iterators stay valid when other orders are added or removed.
- This is deliberately the simple version. Every order and level is its own heap allocation, which is bad for the cache. That's what M3 is for.

## Benchmarks

`./build/lob_bench` replays the same 1,000,000 seeded messages through both books and prints a table for each plus the speed-up (`--book reference` or `--book fast` runs just one). The flow is 50% limit, 35% cancel, 10% modify and 5% market, with the book held at a few thousand resting orders. Latency is per message after a 10% warm-up and includes about 26 ns of timer overhead. The harness repeats the latency run three times per book and reports the middle value of each percentile, since a single run can catch a noisy moment on the machine.

Machine: Intel Core i7-12700H, WSL2 Ubuntu 26.04, GCC 15.2, Release (-O3)

| Implementation | Throughput | p50 | p99 | p99.9 |
| --- | --- | --- | --- | --- |
| Reference (`std::map` + `std::list`) | 8.7 M msgs/sec | 138 ns | 379 ns | 658 ns |
| Optimised | | | | |

## Roadmap

- [x] **M0. Spec and scaffold.** Interface, behaviour tests, CMake, CI with sanitizers.
- [x] **M1. Reference book.** A straightforward implementation that passes every test. This becomes the correctness baseline.
- [x] **M2. Benchmark harness.** Deterministic order flow from a fixed seed (adds, cancels, modifies, marketable orders), per-operation latency percentiles and throughput.
- [ ] **M3. Optimised book.** No allocation on the hot path, cache-friendly price levels, and a randomised differential test that checks it against the reference book on millions of operations.
- [ ] **M4. Profile and write up.** `perf` and a flamegraph before and after, with the results and trade-offs in this README.
- [ ] **Stretch.** Replay real exchange market data; move feed handling to its own thread behind a lock-free single-producer single-consumer queue.

## License

MIT

# Matching Engine

A single-instrument limit order book and matching engine in C++20, built to measure per-order latency and then reduce it.

> Status: in development. The behaviour spec and test suite are in place; the engine is being implemented.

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

## Design

- **Prices are integer ticks.** Floating point prices make equality checks and level lookups unreliable, so prices are stored as `int64_t` ticks and converted only at the edges.
- **Events go through a callback.** Matching reports trades to an `EventHandler` instead of returning a container, so the hot path does not need to allocate a result per order.
- **One interface, several implementations.** The tests are typed, so every implementation of the book must pass exactly the same suite. This allows a simple reference book and an optimised book to be checked against each other.

<!-- TODO: containers for price levels and the order index, and why. What I'd change for a real exchange. -->

## Benchmarks

<!-- TODO (M2/M3): fill in, with machine, compiler and flags. -->

| Implementation | p50 latency | p99 latency | p99.9 latency | Throughput (msgs/sec) |
| --- | --- | --- | --- | --- |
| Reference | | | | |
| Optimised | | | | |

## Roadmap

- [x] **M0. Spec and scaffold.** Interface, behaviour tests, CMake, CI with sanitizers.
- [ ] **M1. Reference book.** A straightforward implementation that passes every test. This becomes the correctness baseline.
- [ ] **M2. Benchmark harness.** Deterministic order flow from a fixed seed (adds, cancels, modifies, marketable orders), per-operation latency percentiles and throughput.
- [ ] **M3. Optimised book.** No allocation on the hot path, cache-friendly price levels, and a randomised differential test that checks it against the reference book on millions of operations.
- [ ] **M4. Profile and write up.** `perf` and a flamegraph before and after, with the results and trade-offs in this README.
- [ ] **Stretch.** Replay real exchange market data; move feed handling to its own thread behind a lock-free single-producer single-consumer queue.

## License

MIT

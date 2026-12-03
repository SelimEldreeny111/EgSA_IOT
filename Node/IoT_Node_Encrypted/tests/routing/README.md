# Routing core tests

Host tests for `src/routing` (the LoRa routing core shared by the Arduino firmware and the STM32CubeIDE port). Design: `Documentation/Routing/WIOT_ROUTING_DESIGN.md` in the project root.

```powershell
powershell -ExecutionPolicy Bypass -File tests\routing\run_tests.ps1               # codec + scenarios (50 seeds)
powershell -ExecutionPolicy Bypass -File tests\routing\run_tests.ps1 -Seeds 300 -Scale
```

| File | What it checks |
|---|---|
| `frame_test.cpp` | Routed frame codec: field layout, CRC-8, the 240-byte limit, every rejection rule, the UART stream parser. Writes and checks `golden_vectors.json` (`frame_test --write golden_vectors.json`). |
| `golden_vectors.json` | 12 encoded frames shared with the server; `Server/.../tests/test_routing_protocol.py` must produce the same bytes. Regenerate only when the wire format changes on purpose. |
| `bench_filter_test.cpp` | Bench neighbour filter (`src/routing/BenchFilter.h`, `APP_ROUTING_BENCH_TOOLS`): the `ignore` console commands, the saved EEPROM record (blank, corrupt, too long), frame matching, and a simulated one-table bench where the filter turns a 1-hop sensor into a 2-hop one. |
| `RoutingSim.h` | Discrete-event network simulator around the real `Routing::Engine`: shared channel with airtime, half duplex, collisions (including hidden routers), late listen-before-talk, link loss, sleeping radios, fault injection. |
| `scenario_test.cpp` | The ten scenarios of the seniors' `wiot-v5-flow.html` ("V5 + review fixes") on the flow's own map. `scenario_test 4 -v` runs one scenario with its event trace; `--seed=K` changes the random draws. |
| `scale_report.cpp` | Delivery ratio, latency, retries and channel use on random networks sized like design decision D13. `--quick` for one topology, `--only=<text>` for some profiles, `--markdown` for the design document's table. |

The scenarios pass for every seed; the run script stops on the first seed that fails and prints its FAIL lines. The scale report's numbers use the planning airtime model of the design (section 6.2) until bench measurements replace it.

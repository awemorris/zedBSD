# mp1-rtl: Verilator RTL Driver Verification Harness

Runs zedBSD's mp1 peripheral drivers (`ns16550.c`, `mp1-mmc.c` + `sd-card.c`)
directly against Verilator-compiled peripheral RTL (`mp_uart16550`, `mp_sdio`).

## Usage

```sh
sh tests/mp1-rtl/run.sh RTL_DIR OUTDIR [uart|sdio]...
```

- `RTL_DIR`: path to the SoC RTL repository (supports both `rtl/soc/mp1/<block>`
  and pre-rename `rtl/periph/<block>` layouts; override via `MP1_RTL_UART` or
  `MP1_RTL_SDIO`).
- `OUTDIR`: build and simulation output directory.
- Optional block list: `uart`, `sdio` (defaults to both).
- `JOBS`: Verilator parallel build jobs (default `1`).

## Exit Codes

- `0`: all requested blocks built and passed.
- `1`: a build or functional test failed.
- `77`: not run (`NOT RUN: <reason>` — missing `verilator`, `RTL_DIR`, or RTL module).

## Scope (What This Proves and Does Not Prove)

- **Proves**: the driver's register sequences, bitfields, FIFO handling, clock
  stretching, and error recovery match the actual peripheral RTL at 100 MHz
  under Verilator simulation.
- **Does NOT prove**: board-level electrical timing, physical SD card / UART
  signal integrity, DMA/cache coherence, or full-SoC interrupt routing (this is
  RTL simulation, not hardware proof).

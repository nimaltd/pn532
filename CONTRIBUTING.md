# Contributing

Thanks for wanting to help. Bug reports, fixes and new features are all welcome.
There is no contributor agreement to sign: under section 5 of the Apache Licence
2.0, anything you submit for inclusion is covered by the project's own licence.

## Reporting a bug

Open an issue and include the STM32 you are using, the SPI's settings in CubeMX,
the kind of card, `data.sak` of the card, the error
value you got back, and the smallest piece of code that shows the problem. A picture
from a logic analyser on SCK, MOSI, MISO and the chip select says more than anything
else.

## Making a change

1. Add or update a test in `test/test_pn532.c` that fails before your change
   and passes after it. The tests have a reader of their own on the SPI, which
   sleeps, frames and checks as the user manual has it, and cards that sleep, and
   keep to the times of their datasheets, so they see an answer that was not read
   to its end, wrong check bytes, and a card that was found twice. If a change
   cannot be covered by a test, say why in the pull request.
2. Run the tests:

   ```bash
   python test/run_tests.py
   ```

   There is one build, since pn532 has no settings.

3. Match the existing code style. The short version: 4 spaces and no tabs, Allman
   braces, `snake_case`, every file scope name prefixed with `pn532_`, a Doxygen
   block on every public function, section banners at 103 columns, and comments
   in plain 7-bit ASCII with no em dashes. A `.clang-format` in the project root
   handles the mechanical parts:

   ```bash
   clang-format -i src/pn532.c src/pn532.h
   ```

4. Keep the layers apart. `src/pn532.h` includes only the standard headers and
   `main.h`, for the HAL's SPI, GPIO and `HAL_GetTick()`, and `src/pn532.c` adds
   `osal.h` for its waits. That is what lets the tests replace all of them on a PC.

## What CI checks

Every pull request runs two jobs, and both must be green:

- the full test suite on Ubuntu, with `-Wall -Wextra -Wpedantic -Werror -Wundef`
- a cross compile of `src/pn532.c` for Cortex-M0, M0+, M4, M7 and M33, and for
  every RTOS osal knows, with the same warning settings

Warnings are errors, so a build that warns will not merge.

## Questions

Open an issue, or reach me at nima.askari@gmail.com.

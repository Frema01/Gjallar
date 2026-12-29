# Contributing

Reports from other adapters are the most useful thing right now. Tell what works too, not only what fails. Include the line from `lsusb` and the kernel log.

## Changes to the code

- Run `make`, `make test` and `make sparse` first. All three must be free of warnings.
- Run `make vmtest` if you change anything that talks to the adapter or to mac80211. It uses throwaway virtual machines, and never loads the driver on your own machine.
- Add a check that fails without your change. Code that reads data from the adapter, or from programs, belongs in one of the files without kernel calls, so that it can be fuzzed.
- Follow the kernel coding style.
- Say where new knowledge about the chip comes from. Code or tables from another project need a licence that fits GPL-2.0, and the original copyright notice.
- Do not add firmware, or anything found by taking firmware apart.
- Do not add ways around the channel and power limits of a country.

By contributing, you agree that your work is licensed under GPL-2.0-only.

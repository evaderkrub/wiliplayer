# pico_pdm — vendored ST OpenPDM decimation filter

`OpenPDMFilter.c/.h` decode a 1-bit PDM microphone stream to 16-bit PCM.

- Origin: STMicroelectronics OpenPDM (Apache-2.0), as ported by Arm's
  `microphone-library-for-pico` (https://github.com/ArmDeveloperEcosystem/microphone-library-for-pico).
- Vendored UNMODIFIED at commit a837f633a6ad2bac268349df35d57e46e551f416
  (upstream file path: `src/OpenPDM2PCM/OpenPDMFilter.c`).
- The header matches `experiments/fw2ref/rmpLib/OpenPDMFilter.h` (the FreeWili
  vendor app uses the same filter), so the FW2 mic setup is known-compatible.
- Built with `-DPICO_BUILD` so the runtime `Gain` field is honored.

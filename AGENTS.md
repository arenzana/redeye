# Working on Redeye

Redeye is a Blood package (`package.blood` plus `.blood` files in `src/`) with one small C or
Objective-C host file per operating system in `platform/`.

- Read `blood guide` for syntax and `blood guide std` for the standard library before writing Blood.
  Blood is pre-alpha: check the compiler's answer, do not trust memory of the syntax.
- After every edit run `blood check` and `blood test`. Build with `blood build`.
- Logic that can be tested without a screen (geometry, naming, argument parsing, stitching) lives in
  Blood with tests beside it. The host files only translate system calls; keep them thin.
- Every host function is declared once in `src/host.blood` and implemented once per system. Add a
  function to all three systems or say in `docs/ROADMAP.md` which ones lack it.
- Never view, keep or upload a capture taken while testing. Check its size, then delete it.
- Packaging rules are in `docs/PACKAGING.md`. macOS signing is left to whoever compiles;
  keep the bundle identifier and signer the same between builds, the screen recording grant is tied to them.
- English copy is American. No em dashes.

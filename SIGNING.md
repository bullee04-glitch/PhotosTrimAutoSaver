# Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

This project is signed through SignPath.io using the SignPath Foundation open source certificate.
The signed artifact is built from this repository by the GitHub Actions workflow in
`.github/workflows/build-and-sign.yml` and submitted for signing with origin verification.

## Team roles

- Committers and reviewers: [bullee04-glitch](https://github.com/bullee04-glitch)
- Approvers: [bullee04-glitch](https://github.com/bullee04-glitch)

## Privacy policy

PhotosTrimAutoSaver is a local Windows helper:

- It does not collect, send, or sell any personal data.
- It has no telemetry and makes no network requests of its own.
- Everything it stores stays on the computer: a log at `%LOCALAPPDATA%\PhotosTrimAutoSaver\log.txt`
  and the program itself in `%LOCALAPPDATA%\PhotosTrimAutoSaver\`.
- It runs `winget` only when you start it manually and Microsoft Photos is missing,
  so that Windows can install the Photos app.

Contact: open an issue at https://github.com/bullee04-glitch/PhotosTrimAutoSaver/issues

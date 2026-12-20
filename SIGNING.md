# Code signing policy

PhotosTrimAutoSaver releases are currently **not code-signed**. Windows may show
"The publisher could not be verified" the first time you run the exe; click **Run**,
or unblock the file first:

```powershell
Unblock-File .\PhotosTrimAutoSaver.exe
```

The repository contains a signing workflow (`.github/workflows/build-and-sign.yml`)
that can submit builds to [SignPath.io](https://about.signpath.io/) once a signing
account is configured. It stays inactive until then, and releases are built from
source with the command documented in the README.

## Team roles

- Maintainer and approver: [bullee04-glitch](https://github.com/bullee04-glitch)

## Privacy policy

PhotosTrimAutoSaver is a local Windows helper:

- It does not collect, send, or sell any personal data.
- It has no telemetry and makes no network requests of its own.
- Everything it stores stays on the computer: a log at `%LOCALAPPDATA%\PhotosTrimAutoSaver\log.txt`
  and the program itself in `%LOCALAPPDATA%\PhotosTrimAutoSaver\`.
- It runs `winget` only when you start it manually and Microsoft Photos is missing,
  so that Windows can install the Photos app.

Contact: open an issue at https://github.com/bullee04-glitch/PhotosTrimAutoSaver/issues

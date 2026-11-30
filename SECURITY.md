# Security

## What this software does, in security terms

SidStation ASID is an audio plugin that sends MIDI to a device attached to your machine. It opens a MIDI output port, writes SysEx and note messages to it, reads and writes preset files in your user application data folder, and, if you allow it, checks the project's site for a newer release. That is the whole surface.

The update check is opt-in. The first time the plugin window opens, it asks whether to check for new versions. The answer is kept machine-wide in a settings file beside the presets, and the menu on the version tag changes it later. With the check allowed, opening the window starts a download of one public file, `https://benjamindehli.github.io/sidstation-asid/latest.json`, over HTTPS on a background thread. The plugin reads at most 4 KB of it and compares the version there with its own. A newer version lights the version tag, and clicking it opens the release page in your browser. A link in the file that points outside the project's GitHub pages is replaced by the project's latest release page. That download is the plugin's only network traffic, and the plugin runs only the code it was installed with.

Untrusted input reaches two parsers. One is that small JSON file, read with JUCE's JSON parser. The other is SysEx and .syx patch bank files, if you point the plugin at one. The SysEx parsers live in `core/` and are the part of the codebase where a malformed input is worth thinking about.

## Reporting a vulnerability

Please report privately, away from the public issues.

Use GitHub's private reporting on the [Security tab](https://github.com/benjamindehli/sidstation-asid/security) of the repository, which goes straight to the maintainer and stays hidden until it is resolved. If that is unavailable to you, get in touch through [dehlimusikk.no](https://www.dehlimusikk.no/#contact) instead and say that it is a security report, and keep the details for a later message.

What to expect: an acknowledgement within a week, and an honest answer about whether and when it will be fixed. This is a small project maintained by one person around other work, so the useful thing to promise is a reply, with the timing left open.

If you would like credit in the release notes, say so and it will be there. If you prefer to stay anonymous, that is fine too.

## Supported versions

The most recent release is the supported one. Fixes go into a new release, and older releases stay as they are, and releases are listed in [CHANGELOG.md](CHANGELOG.md).

## Build and dependency notes

The macOS build is signed and notarized. The Windows and Linux builds are unsigned, so your system will warn about them, and you should verify you got them from the [releases page](https://github.com/benjamindehli/sidstation-asid/releases).

The plugin's only build dependency is JUCE, pinned by tag in `CMakeLists.txt`. Dependabot skips CMake files, so that pin is checked by hand.

Everything in `requirements-dev.txt` and `package.json` is development tooling: formatters, linters and the scripts that generate the docs site. All of it stays with the source, outside the plugin and off users' machines. Those are covered by Dependabot alerts, and a vulnerability in one of them is a matter for contributors only.

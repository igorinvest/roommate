# Code style

This page lists the rules that the C++ code follows, for people who want to change it. For what each part does, see [Architecture](architecture.md).

## Format

`tools/format.sh` formats all C++ files with the settings in `.clang-format`. Run it before a commit. `tools/format.sh --check` changes nothing and fails if a file is not formatted.

Includes come in four groups with an empty line between them: the file's own header, the standard library, the system and other libraries, and the project.

## Files and classes

- A class has one job, and you can say it in one sentence. If the sentence needs "and", split the class.
- A class is in a file with its name: `PacketPath` is in `packet_path.hpp` and `packet_path.cpp`.
- Rules that only compute an answer, such as whether an address is allowed, are separate from code that sends, writes or waits.
- A rule is written once. If two places need it, move it to where both can call it.
- A function fits on one screen. When it handles several kinds of message or event, each kind has its own function.
- Private members end with `_`. The members of a plain `struct` do not.
- Plain functions that a C library calls are in a `callbacks` file, apart from the class with the state. Each one only passes the call on; the class decides what happens.

## Errors and logs

- A function that can fail returns `core::Result<T>` or `core::Status`. The code does not throw exceptions.
- A log line is an event and its fields, not a sentence: `log(Level::warn, Event::setup_failed, {{Field::code, error}})`. The programs turn it into text in `apps/common/messages.cpp`.

## Shared helpers

Use these instead of writing the same code again:

| For | Use |
|---|---|
| An IPv4 address and port for a socket | `core::Address::from(endpoint)` |
| A callback that may destroy the object, or that may run after the object is gone | `core::Lifetime` |
| Changes to the system that must be undone after a crash | `platform::StateFile` |
| Work after a delay | `core::Timer` |
| TCP streams, over whichever connection | `core::StreamCarrier` |

## Comments

A comment says why the code is the way it is, or what a caller must know. It does not repeat what the code says.

## Tests

- A unit test covers a case that goes wrong: bad input, a refused request, a lost connection. What works is covered end to end.
- Before you delete a test, break the code it covers. If no other test fails, keep the test.

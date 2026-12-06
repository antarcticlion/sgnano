# NOTICE

SG BASIC is a C port of **Microsoft BASIC for 6502 Microprocessor,
Version 1.1**.

The original assembly source is:

- Repository: https://github.com/microsoft/BASIC-M6502
- File: `reference/m6502.asm` (unmodified copy)
- Copyright (c) Microsoft Corporation
- License: MIT (see `LICENSE-MICROSOFT`)

The C source in `src/` is an independent implementation written against the
published assembly listing. It preserves the original program representation
(line-numbered, tokenized text), the reserved-word table order, variable-name
rules, operator priorities, error codes, and the nine-significant-digit FOUT
number format. It is not a line-for-line translation of the assembly.

This port is licensed under the MIT License; see `LICENSE`.

The names "SG BASIC" and "Microsoft BASIC" are used only to identify this
project and the software being ported. SG BASIC is not affiliated with or
endorsed by Microsoft Corporation.

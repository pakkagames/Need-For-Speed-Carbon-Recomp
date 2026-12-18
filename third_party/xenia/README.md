# Xenia GPU headers (vendored)

`xenia/gpu/{ucode.h, xenos.h, registers.h, register_table.inc}` are copied unchanged from
[Xenia](https://github.com/xenia-project/xenia) (BSD license, see `LICENSE`). They describe the Xenos GPU:
shader microcode layouts, register meanings, vertex and texture fetch constants.

`xenia/base/*.h` are small stand-ins written for this project, providing only what those headers use.

Also vendored: `shader.h/.cc`, `shader_translator.h/.cc`, `shader_translator_disasm.cc` (the shader microcode
front end: control-flow and instruction parsing), `texture_address.h` (tiled texture addressing), and
`base/string_buffer.h/.cc`. The only change to Xenia's code is in `base/string_buffer.h`, where
`AppendFormat` wraps its format string in `fmt::runtime(...)` for newer versions of fmt.

The software renderer in `runtime/render/` uses the parsed instructions; it is not Xenia code.

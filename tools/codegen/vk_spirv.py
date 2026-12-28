"""Embed a generated SPIR-V module, independent of compiler byte-array syntax."""
import argparse
import pathlib
import struct

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=pathlib.Path)
parser.add_argument("output", type=pathlib.Path)
parser.add_argument("--reserve-spec-id", type=int)
args = parser.parse_args()
data = args.source.read_bytes()
words = struct.unpack('<' + 'I' * (len(data)//4), data)
assert words[0] == 0x07230203
if args.reserve_spec_id is not None:
    # An unused specialization ID may carry a driver cache key. If a shader
    # starts using it, the key could silently alter the shader's behavior.
    i = 5  # Skip the SPIR-V header.
    while i < len(words):
        size, opcode = divmod(words[i], 1 << 16)
        if not size or i + size > len(words):
            parser.error(f"{args.source}: invalid SPIR-V instruction at word {i}")
        # OpDecorate <target> SpecId <literal>
        if opcode == 71 and size == 4 and words[i + 2] == 1 and words[i + 3] == args.reserve_spec_id:
            parser.error(f"{args.source}: specialization ID {args.reserve_spec_id} is reserved")
        i += size
args.output.write_text('static constexpr std::uint32_t decode_shader[] = {\n' +
    '\n'.join('  ' + ', '.join(hex(w) for w in words[i:i+8]) + ',' for i in range(0, len(words), 8)) + '\n};\n')

"""Narrow each ImGui SDL3 draw command to the vertices it actually uses.

The pinned backend converts packed colors for the entire remaining draw list
on every texture change. SDL's automatic texture addressing scans that same
range of UVs. A grid alternates covers and text, making both passes quadratic.
Keep the backend's normal submission path and give it command-local indices.
"""
from pathlib import Path
import sys


def adapt(source):
    def replace(old, new, count=1):
        nonlocal source
        if source.count(old) != count:
            raise ValueError(f"Review the ImGui SDL3 backend update at {old!r}")
        source = source.replace(old, new)

    replace("ImVector<SDL_FColor>    ColorBuffer;", """ImVector<SDL_FColor>    ColorBuffer;
    ImVector<ImDrawIdx>     LocalIndices;""")
    replace("vtx_buffer + pcmd->VtxOffset", "vtx_buffer + first_vertex", 3)
    replace("draw_list->VtxBuffer.Size - pcmd->VtxOffset", "last - first + 1")
    replace("idx_buffer + pcmd->IdxOffset", "indices")
    anchor = "                const float* xy ="
    replace(anchor, """\
                if (pcmd->ElemCount == 0)
                    continue;
                const ImDrawIdx* indices = idx_buffer + pcmd->IdxOffset;
                ImDrawIdx first = indices[0], last = indices[0];
                for (unsigned int i = 1; i < pcmd->ElemCount; ++i)
                {
                    if (indices[i] < first) first = indices[i];
                    if (indices[i] > last) last = indices[i];
                }
                const unsigned int first_vertex = pcmd->VtxOffset + first;
                if (first != 0)
                {
                    bd->LocalIndices.resize((int)pcmd->ElemCount);
                    for (unsigned int i = 0; i < pcmd->ElemCount; ++i)
                        bd->LocalIndices.Data[i] = (ImDrawIdx)(indices[i] - first);
                    indices = bd->LocalIndices.Data;
                }
""" + anchor)
    return source


if __name__ == "__main__":
    src, dst = map(Path, sys.argv[1:])
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(adapt(src.read_text(encoding="utf-8")), encoding="utf-8")

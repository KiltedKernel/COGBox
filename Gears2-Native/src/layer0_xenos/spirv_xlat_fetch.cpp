// Layer 0: the SPIR-V translator's vertex and texture fetches. Our own code (MIT).
// Pieces 2g (vertex fetch) and 2h (texture fetch) of the translator plan: until they land, a shader that fetches is
// refused and the renderer uses its other paths for it.
#include "spirv_xlat_internal.h"

namespace xenos::spirv_xlat {

void Translator::emit_vertex_fetch(const ucode::VertexFetch&) { throw Refuse{"vertex fetch (not yet)"}; }
void Translator::emit_texture_fetch(const ucode::TextureFetch&) { throw Refuse{"texture fetch (not yet)"}; }

}  // namespace xenos::spirv_xlat

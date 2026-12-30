#ifndef PASS_FACTS_GLSL
#define PASS_FACTS_GLSL
// What a whole pass has in common, asked of a uniform by every pixel, or known when the shader is compiled
// (SE_FIXED_PASS: SceneRenderer::PassIsUsual): what then never runs is no part of the program and holds no register.
#ifdef SE_FIXED_PASS
#define SE_PASS_FACT(type, name, usual) const type name = usual
#else
#define SE_PASS_FACT(type, name, usual) uniform type name
#endif
// The light of what moves (LocalGiPass) comes and goes with the torch: a variant of its own (SE_NO_LOCAL_GI).
#ifdef SE_NO_LOCAL_GI
#define SE_LOCAL_GI_FACT(type, name, usual) const type name = usual
#else
#define SE_LOCAL_GI_FACT(type, name, usual) uniform type name
#endif
#endif

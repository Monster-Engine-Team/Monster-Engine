// cluster_fetch.glsl - the vertices of cluster geometry (renderer/ClusterRenderer.h), read by the
// vertex shader itself. A material's clusters are drawn by one glDrawArraysIndirect: a copy
// (instance) for each cluster drawn, 128 x 3 vertices each; the triangles a cluster does not have
// are folded to a point and draw nothing. Which cluster of which copy a draw's instance is, the
// selection (cluster_select.comp) wrote in seClusterDraws.
#ifndef SE_CLUSTER_FETCH
#define SE_CLUSTER_FETCH

struct SeClusterVertex {
    vec4 posU;     // position, texture coordinate u
    vec4 normalV;  // normal, texture coordinate v
    vec4 tangent;  // tangent, and which side the bitangent is on (+1 or -1)
};
struct SeCluster {
    vec4 bounds;          // a sphere around its triangles, in its mesh's space
    vec4 lodBounds;       // the sphere its own error is judged from
    vec4 groupLodBounds;  // ... and its group's, for the error of what the group became
    vec2 errors;          // its own error, the group's simplified version's
    uint firstIndex;      // into seClusterIndices
    uint packed;          // triangles << 24 | its level << 20 | the material list (bucket) it is drawn in
};
struct SeClusterCopy {
    mat4  world;
    uvec4 mesh;    // its mesh's first cluster, how many, whether it casts shadows, its first material list
    vec4  sphere;  // around the whole copy, in the world
};

layout(std430, binding = 11) readonly buffer SeClusterVertices { SeClusterVertex seClusterVertices[]; };
layout(std430, binding = 12) readonly buffer SeClusterIndices { uint seClusterIndices[]; };
layout(std430, binding = 13) readonly buffer SeClusters { SeCluster seClusters[]; };
layout(std430, binding = 14) readonly buffer SeClusterCopies { SeClusterCopy seClusterCopies[]; };
// Each vertex's place in the lightmap (negative: none), as the mesh's a_LightUV.
layout(std430, binding = 3) readonly buffer SeClusterLightUVs { vec2 seClusterLightUVs[]; };

#ifndef SE_CLUSTER_SELECT
layout(std430, binding = 15) readonly buffer SeClusterDraws { uint seClusterDraws[]; };  // [bucket]: where its list starts; then (copy, cluster) pairs

uniform int uClusters;       // 1: this draw's vertices are read here, not from vertex buffers
uniform int uClusterBucket;  // the material list drawn

// What the debug view (ClusterRenderer::View) colours by, set by seClusterFetch: the cluster, the
// triangle in it, its group (a hash of the group's sphere: one sphere a group), its level.
uvec4 seClusterViz = uvec4(0xFFFFFFFFu);
// The vertex seClusterFetch read (seClusterLightUVs[seClusterVertex]: its place in the lightmap).
uint seClusterVertex = 0u;

// This vertex's: false for one of a triangle its cluster does not have (put it at gl_Position = seClusterNowhere()).
bool seClusterFetch(out mat4 world, out vec3 position, out vec3 normal, out vec2 uv, out vec3 tangent, out vec3 bitangent) {
    uint      at    = seClusterDraws[uClusterBucket] + 2u * uint(gl_InstanceID);
    uint      copy  = seClusterDraws[at];
    SeCluster c     = seClusters[seClusterDraws[at + 1u]];
    uint      tris  = c.packed >> 24u;
    uint      corner = uint(gl_VertexID);
    uvec4     g     = floatBitsToUint(c.groupLodBounds);
    seClusterViz    = uvec4(seClusterDraws[at + 1u], corner / 3u, g.x * 73856093u ^ g.y * 19349663u ^ g.z * 83492791u ^ g.w, (c.packed >> 20u) & 15u);
    world           = seClusterCopies[copy].world;
    seClusterVertex = seClusterIndices[c.firstIndex + min(corner, 3u * tris - 1u)];
    SeClusterVertex x = seClusterVertices[seClusterVertex];
    position        = x.posU.xyz;
    uv              = vec2(x.posU.w, x.normalV.w);
    normal          = x.normalV.xyz;
    tangent         = x.tangent.xyz;
    bitangent       = cross(normal, tangent) * x.tangent.w;
    return corner < 3u * tris;
}
vec4 seClusterNowhere() { return vec4(0.0, 0.0, 2.0, 1.0); }  // (beyond the far plane, and all three corners the same)
#endif

#endif

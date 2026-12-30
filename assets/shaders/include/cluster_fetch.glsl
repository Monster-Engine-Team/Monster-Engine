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
    vec2 errors;          // its own error, the group's simplified version's; negative: of voxels, the side of one
    uint firstIndex;      // into seClusterIndices: its corners' vertices, then 16 bits a corner (cluster_index.comp); of voxels: seVoxelAt
    uint bits;            // triangles << 24 | its level << 20 | the material list (bucket) it is drawn in
};
struct SeClusterCopy {
    mat4  world;
    uvec4 mesh;    // its mesh's first cluster, how many, z (below), its first material list
    vec4  sphere;  // around the whole copy, in the world
};
// mesh.z: how far its bones move it << 24 | (its first bone + 1) << 1 | whether it casts shadows.
uint  seBones(uint z) { return z >> 1u & 0x7FFFFFu; }
bool  seLoose(uint z) { return seBones(z) != 0u && z >> 24u == 0u; }  // its bones may take a cluster anywhere: only the whole copy is culled
float seReach(uint z) { return float(z >> 24u) / 32.0; }              // metres in the world a cluster is from its place, at most

layout(std430, binding = 11) readonly buffer SeClusterVertices { SeClusterVertex seClusterVertices[]; };
layout(std430, binding = 12) readonly buffer SeClusterIndices { uint seClusterIndices[]; };
layout(std430, binding = 13) readonly buffer SeClusters { SeCluster seClusters[]; };
layout(std430, binding = 14) readonly buffer SeClusterCopies { SeClusterCopy seClusterCopies[]; };
// Each vertex's place in the baked light's map (negative: none), as the mesh's a_LightUV; and, in a skinned
// mesh, its four bones (a byte each, the first lowest) and their weights (a byte each, out of 255).
struct SeClusterExtra {
    vec2  lightUV;
    uvec2 skin;
};
layout(std430, binding = 3) readonly buffer SeClusterExtras { SeClusterExtra seClusterExtras[]; };

// A normal of the leaves in a voxel as the eye sees them: each as likely as what it covers from there is large, so that
// a voxel far off is lit as its leaves are (Heitz, Dupuy, Crassin, Dachsbacher: The SGGX Microflake Distribution, 2015).
// `xx` to `yz`: what the leaves cover, as an ellipsoid; `ray`: from the eye. The voxel's place picks the one of them,
// which turns with the eye without a jump. `own`: where nothing is covered.
vec3 seSeenNormal(float xx, float yy, float zz, float xy, float xz, float yz, vec3 ray, vec3 place, vec3 own) {
    if (xx + yy + zz < 1e-8) return own;
    float least = 1e-6 * (xx + yy + zz);
    float a = sqrt(max(xx, least)), b = xy / a, c = xz / a;
    float d = sqrt(max(yy - b * b, least)), e = (yz - b * c) / d, f = sqrt(max(zz - c * c - e * e, least));
    mat3  root = mat3(vec3(a, b, c), vec3(0.0, d, e), vec3(0.0, 0.0, f));  // (times its transpose: the ellipsoid)
    uvec3 h = floatBitsToUint(place) * uvec3(0x9E3779B1u, 0x85EBCA77u, 0xC2B2AE3Du);
    uint  n = h.x ^ (h.y >> 7u) ^ (h.y << 9u) ^ h.z;
    n = (n ^ (n >> 16u)) * 0x7FEB352Du, n = (n ^ (n >> 15u)) * 0x846CA68Bu, n ^= n >> 16u;
    float z = 2.0 * (float(n & 0xFFFFu) + 0.5) / 65536.0 - 1.0, turn = 6.2831853 * float(n >> 16u) / 65536.0;
    vec3  any = vec3(sqrt(1.0 - z * z) * vec2(cos(turn), sin(turn)), z);
    // (A direction plus any point of the unit sphere: one round it by its cosine.)
    vec3  seen = root * (normalize(transpose(root) * -ray) + 0.9999 * any);
    return dot(seen, seen) > 0.0 ? normalize(seen) : own;
}

// A voxel (LeafVoxels.h), as its six words say it (VoxelRecord.cpp packs them).
const uint kSeVoxelBox = 1u, kSeVoxelCube = 2u;  // (else its leaves, as one triangle)
struct SeVoxel {
    vec3  position, normal, tangent;
    float side;      // which side the bitangent is on
    vec2  uv;
    uint  kind, bones;
    vec3  own, mixed;  // what its leaves cover: xx yy zz, xy xz yz; a box: half its size
    float together;    // the share of one leaf
    float cell;
    uint  corner;      // of the corner asked for, among the voxel's own
};

// The voxel corner `corner` of a cluster is of. First a word: how many of its voxels are of one triangle; those come
// first, then the ones of six.
SeVoxel seVoxelAt(SeCluster c, uint corner) {
    uint single = seClusterIndices[c.firstIndex], triangle = corner / 3u;
    uint k = triangle < single ? triangle : single + (triangle - single) / 6u;
    uint w = c.firstIndex + 1u + 6u * k;
    uint w0 = seClusterIndices[w], w1 = seClusterIndices[w + 1u], w3 = seClusterIndices[w + 3u], w4 = seClusterIndices[w + 4u], w5 = seClusterIndices[w + 5u];
    SeVoxel x;
    x.corner   = triangle < single ? corner % 3u : (corner - 3u * single) % 18u;
    x.kind     = w0 >> 30u;
    uvec3 place = uvec3(w0, w0 >> 10u, w0 >> 20u) & 1023u | (uvec3(w3 >> 23u, w3 >> 26u, w3 >> 29u) & 7u) << 10u;
    x.position  = c.bounds.xyz + c.bounds.w * (2.0 / 8191.0 * vec3(place) - 1.0);
    vec2  p     = 2.0 / 4095.0 * vec2(w1 & 4095u, w1 >> 12u & 4095u) - 1.0;
    vec3  n     = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    float under = max(-n.z, 0.0);
    n.xy       += vec2(n.x < 0.0 ? under : -under, n.y < 0.0 ? under : -under);
    x.normal    = normalize(n);
    vec3  from  = normalize(abs(x.normal.z) < 0.9 ? vec3(x.normal.y, -x.normal.x, 0.0) : vec3(0.0, x.normal.z, -x.normal.y));
    float turn  = 6.2831853 / 256.0 * float(w1 >> 24u);
    x.tangent   = cos(turn) * from + sin(turn) * cross(x.normal, from);
    x.uv        = unpackHalf2x16(seClusterIndices[w + 2u]);
    x.bones     = w3 & 0x3FFFFFu;
    x.side      = (w3 & 0x400000u) != 0u ? -1.0 : 1.0;
    x.cell      = -c.errors.x;
    x.mixed     = vec3(0.0), x.together = 0.0;
    if (x.kind == kSeVoxelBox) {
        x.own = x.cell / 65535.0 * vec3(w4 & 0xFFFFu, w4 >> 16u, w5 & 0xFFFFu);
        return x;
    }
    float scale = exp2((float(w4 >> 24u) - 160.0) / 8.0);
    x.own       = scale * unpackUnorm4x8(w4).xyz;
    x.mixed     = scale * unpackSnorm4x8(w5).xyz;
    x.together  = float(w5 >> 24u) / 255.0;
    return x;
}

// How a voxel stands to the eye of `m`, what the picture projects by.
struct SeVoxelView {
    vec3  right, up;  // the picture's, across the ray through the voxel; in the world
    vec3  v;          // that ray in the mesh's space
    float side;       // of the square that covers what its leaves do from there; LeafVoxels::Side does the same sum
};

SeVoxelView seVoxelView(mat4 m, mat4 world, SeVoxel x) {
    vec3 r0 = vec3(m[0][0], m[1][0], m[2][0]), r1 = vec3(m[0][1], m[1][1], m[2][1]), r2 = vec3(m[0][2], m[1][2], m[2][2]), r3 = vec3(m[0][3], m[1][3], m[2][3]);
    vec4 at = m * vec4((world * vec4(x.position, 1.0)).xyz, 1.0);
    // Along the ray through it nothing moves on the picture, with perspective or without.
    vec3 ray = normalize(cross(r0 * at.w - at.x * r3, r1 * at.w - at.y * r3));
    if (dot(ray, r3) + (dot(r3, r3) > 0.0 ? 0.0 : dot(ray, r2)) < 0.0) ray = -ray;
    SeVoxelView s;
    s.right = normalize(r0 - ray * dot(r0, ray));
    s.up    = r1 - ray * dot(r1, ray);
    s.up    = normalize(s.up - s.right * dot(s.up, s.right));
    s.v     = normalize(transpose(mat3(world)) * ray);  // (a copy may be turned and scaled, not skewed)
    s.side  = 0.0;
    if (x.kind != kSeVoxelBox) {
        vec3  v    = s.v;
        float all  = sqrt(max(dot(x.own, v * v) + 2.0 * dot(x.mixed, vec3(v.x * v.y, v.x * v.z, v.y * v.z)), 0.0));
        float full = 1.0 - (1.0 - min(x.together * all, 1.0)) * exp((x.together - 1.0) * all);
        s.side     = x.cell * sqrt(full * (1.0 + 0.1 * full));  // (0.1: kLaidOver in LeafVoxels.cpp)
    }
    return s;
}

// The corners of a voxel that is one triangle, along the picture's right and up: as large as a square of the view's side.
vec2 seVoxelLeaf(SeVoxelView s, uint corner) {
    const vec2 corners[3] = vec2[3](vec2(0.0, 1.0), vec2(-0.8660254, -0.5), vec2(0.8660254, -0.5));
    return 0.8773827 * s.side * corners[corner];
}

// How far corner `corner` of a voxel is from its place, in the mesh's space: one triangle turned to the
// eye, as large as what the leaves in it cover from there; a solid part's is a box.
vec3 seVoxelCorner(SeVoxel x, SeVoxelView s, mat4 world, uint corner) {
    if (x.kind != 0u) {  // the three faces turned to the eye, of a solid part's box or of a cube that covers `side` squared
        const vec2 square[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
        uint  face = corner / 6u;
        float near = s.v[face] > 0.0 ? -1.0 : 1.0;
        vec2  to   = near > 0.0 ? square[corner % 6u] : square[corner % 6u].yx;
        vec3  out3;
        out3[face] = near, out3[(face + 1u) % 3u] = to.x, out3[(face + 2u) % 3u] = to.y;
        return out3 * (x.kind == kSeVoxelCube ? vec3(0.5 * s.side / sqrt(abs(s.v.x) + abs(s.v.y) + abs(s.v.z))) : x.own);
    }
    vec2 k = seVoxelLeaf(s, corner);
    return transpose(mat3(world)) * (s.right * k.x + s.up * k.y) / length(world[0].xyz);  // (into the mesh's space: over its scale squared, times that scale)
}

#ifndef SE_CLUSTER_SELECT
layout(std430, binding = 15) readonly buffer SeClusterDraws { uint seClusterDraws[]; };  // [bucket]: where its list starts; then (copy, cluster) pairs
// This frame's skinned copies' bone matrices (a copy's from its mesh.z >> 1, less one), bind pose to pose.
layout(std430, binding = 0) readonly buffer SeClusterBones { mat4 seClusterBones[]; };

uniform int uClusters;       // 1: this draw's vertices are read here, not from vertex buffers; 2: and it is an indexed one (cluster_index.comp)
uniform int uClusterBucket;  // the material list drawn

// What the debug view (ClusterRenderer::View) colours by, set by seClusterFetch: the cluster, the
// triangle in it, its group (a hash of the group's sphere: one sphere a group), its level (+ 256: of voxels).
uvec4 seClusterViz = uvec4(0xFFFFFFFFu);
// The vertex seClusterFetch read (seClusterExtras[seClusterVertex].lightUV: its place in the baked light's map).
uint seClusterVertex = 0u;
// Where the vertex, or the voxel's corner, is in its mesh before its bones move it.
vec3 seClusterRest = vec3(0.0);
bool    seClusterVoxels = false;
SeVoxel seClusterVoxel;
// How many ways the leaves in the voxel read last are turned: 0 all one way, 1 evenly every way.
float seClusterSpread() {
    vec3  a = seClusterVoxel.own, b = seClusterVoxel.mixed;
    float sum = a.x + a.y + a.z, squares = dot(a, a) + 2.0 * dot(b, b);
    return seClusterVoxel.kind == kSeVoxelBox || squares <= 0.0 ? 0.0 : clamp(0.5 * (sum * sum / squares - 1.0), 0.0, 1.0);  // (a box: one way)
}
vec2 seClusterLightUV() { return seClusterVoxels ? vec2(-1.0) : seClusterExtras[seClusterVertex].lightUV; }
#ifdef SE_CLUSTER_TINT
// Each material list's tint (TextureMaterial::Tint): a draw may hold lists that differ in it alone.
layout(std430, binding = 10) readonly buffer SeClusterTints { vec4 seClusterTints[]; };
vec3 seClusterTint = vec3(1.0);
#endif

#ifdef SE_CLUSTER_SURFACE
// Each material list's surface as the G-buffer keeps it, read where one draw holds many lists.
struct SeClusterSurface {
    vec4 base;  // its colour, how much of a mirror it is
    vec4 glow;  // its light; how rough it is, and 2 more where its bounced light is baked
};
layout(std430, binding = 5) readonly buffer SeClusterSurfaces { SeClusterSurface seClusterSurfaces[]; };
uniform int uClusterSurface;  // 1: the surface is the table's, not the uniforms'
SeClusterSurface seClusterSurface;
#endif
// Which of its list's clusters this vertex is of.
uint seClusterPlace() { return uClusters == 2 ? uint(gl_VertexID) >> 9u : uint(gl_InstanceID); }

#ifdef SE_CLUSTER_BONES
// The bones the vertex just read follows, a byte each, and by how much each.
uint seClusterSkin(out vec4 weights) {
    if (seClusterVoxels) {  // (PlantBones::Pack)
        float w = float(seClusterVoxel.bones >> 16u) / 63.0;
        weights = vec4(w, 1.0 - w, 0.0, 0.0);
        return seClusterVoxel.bones & 0xFFFFu;
    }
    uvec2 skin = seClusterExtras[seClusterVertex].skin;
    weights    = unpackUnorm4x8(skin.y);
    return skin.x;
}
#endif

// This vertex's: false for one of a triangle its cluster does not have (put it at gl_Position = seClusterNowhere()).
bool seClusterFetch(out mat4 world, out vec3 position, out vec3 normal, out vec2 uv, out vec3 tangent, out vec3 bitangent) {
    uint      at    = seClusterDraws[uClusterBucket] + 2u * seClusterPlace();
    uint      copy  = seClusterDraws[at];
    SeCluster c     = seClusters[seClusterDraws[at + 1u]];
    uint      tris  = c.bits >> 24u;
    uint      corner = uClusters == 2 ? uint(gl_VertexID) & 511u : uint(gl_VertexID);
    uvec4     g     = floatBitsToUint(c.groupLodBounds);
    seClusterViz    = uvec4(seClusterDraws[at + 1u], corner / 3u, g.x * 73856093u ^ g.y * 19349663u ^ g.z * 83492791u ^ g.w, ((c.bits >> 20u) & 15u) | (c.errors.x < 0.0 ? 256u : 0u));
    world           = seClusterCopies[copy].world;
#ifdef SE_CLUSTER_SURFACE
    if (uClusterSurface == 1) seClusterSurface = seClusterSurfaces[seClusterCopies[copy].mesh.w + (c.bits & 0xFFFFFu)];
#endif
#ifdef SE_CLUSTER_TINT
    seClusterTint   = seClusterTints[seClusterCopies[copy].mesh.w + (c.bits & 0xFFFFFu)].rgb;
#endif
    float side;
    seClusterVoxels = c.errors.x < 0.0;
    if (seClusterVoxels) {
        seClusterVoxel = seVoxelAt(c, min(corner, 3u * tris - 1u));
        position = seClusterVoxel.position, normal = seClusterVoxel.normal, tangent = seClusterVoxel.tangent;
        uv = seClusterVoxel.uv, side = seClusterVoxel.side;
        SeVoxelView s = seVoxelView(SE_CLUSTER_VIEW_PROJ, world, seClusterVoxel);
        if (seClusterVoxel.kind == kSeVoxelBox) normal = dot(normal, s.v) > 0.0 ? -normal : normal;
        else normal = seSeenNormal(seClusterVoxel.own.x, seClusterVoxel.own.y, seClusterVoxel.own.z, seClusterVoxel.mixed.x, seClusterVoxel.mixed.y, seClusterVoxel.mixed.z, s.v, position, normal);
        position += seVoxelCorner(seClusterVoxel, s, world, seClusterVoxel.corner);
    } else {
        seClusterVertex   = seClusterIndices[c.firstIndex + min(corner, 3u * tris - 1u)];
        SeClusterVertex x = seClusterVertices[seClusterVertex];
        position = x.posU.xyz, normal = x.normalV.xyz, tangent = x.tangent.xyz;
        uv = vec2(x.posU.w, x.normalV.w), side = x.tangent.w;
    }
    seClusterRest = position;
#ifdef SE_CLUSTER_BONES
    // A skinned copy: the vertex moved by its bones, as the skinned shader moves it. (Compiled in
    // only while skinned copies are placed: SceneRenderer::ShaderFor. Its four matrices held the
    // registers of every cluster vertex.)
    uint bones = seBones(seClusterCopies[copy].mesh.z);
    vec4 w     = vec4(0.0);
    uint skin  = bones != 0u ? seClusterSkin(w) : 0u;
    if (w != vec4(0.0)) {
        uint b = bones - 1u;
        mat4 m = w.x * seClusterBones[b + (skin & 0xFFu)] + w.y * seClusterBones[b + ((skin >> 8u) & 0xFFu)] +
                 w.z * seClusterBones[b + ((skin >> 16u) & 0xFFu)] + w.w * seClusterBones[b + (skin >> 24u)];
        position = (m * vec4(position, 1.0)).xyz;
        normal   = normalize(mat3(m) * normal);
        tangent  = normalize(mat3(m) * tangent);
    }
#endif
    bitangent       = cross(normal, tangent) * side;
    return corner < 3u * tris;
}
#ifdef SE_CLUSTER_MOTION
// How far the vertex seClusterFetch read went since the last frame (the G-buffer's alone asks):
// the copies that moved are named by seClusterMovedAt (0: it did not; else which + 1).
struct SeClusterWas {
    mat4  world;
    uvec4 bones;  // x: its first bone in seClusterWasBones + 1 (0: none)
};
layout(std430, binding = 1) readonly buffer SeClusterMovedAt { uint seClusterMovedAt[]; };
layout(std430, binding = 2) readonly buffer SeClusterMoved { SeClusterWas seClusterWas[]; };
layout(std430, binding = 10) readonly buffer SeClusterWasBones { mat4 seClusterWasBones[]; };
uniform int uClusterMotion;  // 1: some copy moved
vec3 seClusterMoved(vec3 at) {
    if (uClusterMotion == 0) return vec3(0.0);
    uint copy = seClusterDraws[seClusterDraws[uClusterBucket] + 2u * seClusterPlace()];
    uint i    = seClusterMovedAt[copy];
    if (i == 0u) return vec3(0.0);
    vec4  p     = vec4(seClusterRest, 1.0);
#ifdef SE_CLUSTER_BONES
    uint  bones = seClusterWas[i - 1u].bones.x;
    vec4  w     = vec4(0.0);
    uint  skin  = bones != 0u ? seClusterSkin(w) : 0u;
    if (w != vec4(0.0)) {
        uint b = bones - 1u;
        p = (w.x * seClusterWasBones[b + (skin & 0xFFu)] + w.y * seClusterWasBones[b + ((skin >> 8u) & 0xFFu)] +
             w.z * seClusterWasBones[b + ((skin >> 16u) & 0xFFu)] + w.w * seClusterWasBones[b + (skin >> 24u)]) * p;
    }
#endif
    return at - (seClusterWas[i - 1u].world * vec4(p.xyz, 1.0)).xyz;
}
#endif
vec4 seClusterNowhere() { return vec4(0.0, 0.0, 2.0, 1.0); }  // (beyond the far plane, and all three corners the same)
#endif

#endif

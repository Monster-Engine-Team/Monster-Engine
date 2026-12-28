// How near a cluster's sphere counts as, for its error on the screen. ClusterError.h has the same in C++: keep them alike.
//
// A short piece of surface at p, seen at the angle a off the view's axis, shows at most |p| / depth^2 = 1 / (|p| cos^2 a) of
// its length (across the ray, outwards: a picture stretches towards its edge). Over a sphere |p| is at least the distance
// to its near side, and a at most its centre's plus the half angle it fills; both only grow tighter for a sphere inside it,
// so their product is in order for spheres in spheres, and no surface is drawn twice or left out.
// What is off the screen has no size there but casts shadows: from the picture's corner to right behind the camera cos^2
// goes back to 1, so its detail falls with distance, less and less of it the farther it is from the view.
#ifndef CLUSTER_ERROR_GLSL
#define CLUSTER_ERROR_GLSL

const float kErrorCorner2 = 1.0 / 7.0;     // cos^2 of the widest angle a picture shows: the corner of 100 degrees at 16:9
const float kErrorCorner  = 0.37796447;    // its root

// centre: in view space, the camera looking along -z. An error e anywhere in the sphere, where seen, covers at most
// e * S / result pixels (S: pixels a metre covers at one metre). (precise: the same bits in every shader that asks.)
float ErrorDistance(vec3 centre, float radius, float nearPlane) {
    precise float least = nearPlane * kErrorCorner;
    precise float ahead = -centre.z;
    precise float side2 = centre.x * centre.x + centre.y * centre.y;
    precise float dist2 = side2 + ahead * ahead;
    precise float dist  = sqrt(dist2);
    if (dist <= radius) return least;
    precise float along  = ahead * sqrt(max(dist2 - radius * radius, 0.0));
    precise float across = sqrt(side2) * radius;
    precise float widest = max((along - across) / dist2, kErrorCorner);
    precise float hidden = clamp((kErrorCorner - (along + across) / dist2) / (1.0 + kErrorCorner), 0.0, 1.0);
    precise float share  = max(widest * widest, kErrorCorner2 + (1.0 - kErrorCorner2) * hidden);
    precise float result = max((dist - radius) * share, least);
    return result;
}

#endif

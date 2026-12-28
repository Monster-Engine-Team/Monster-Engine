// How much of the light a probe has stored it gives up this frame: 0 keeps all of it, 1 drops all of it.
// rays: traced this frame; changing, switched: those that met light that is changing, or was switched on or off in this frame.
// fastShare: the share of such rays that calls for the fastest answer. most: what goes at the most for changing light. apart: switched
// light is told apart, and all that is stored may go for it.

// The least share the counts still speak for, with 95 % confidence: one stray ray in a few dozen is next to nothing (Wilson 1927,
// "Probable Inference, the Law of Succession, and Statistical Inference").
float sureShare(float met, float rays) {
    const float kZ = 1.645;  // the normal distribution's one-sided 95 %
    float p = met / rays, z = kZ * kZ / rays;
    return max((p + 0.5 * z - sqrt(z * (p * (1.0 - p) + 0.25 * z))) / (1.0 + z), 0.0);
}
float lightLetGo(float rays, float changing, float switched, float fastShare, float most, bool apart) {
    if (rays < 1.0) return 0.0;
    // (No ray meets switched light unless a lamp was switched: a single one is no stray, and there is only this frame to act in.)
    float fast = max(fastShare, 1e-3), slow = min(sureShare(min(changing, rays), rays) / fast, 1.0) * most;
    return apart ? max(slow, min(switched / (rays * fast), 1.0)) : slow;
}

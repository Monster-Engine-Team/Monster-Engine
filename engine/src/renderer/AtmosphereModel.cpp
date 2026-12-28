#include "engine/renderer/AtmosphereModel.h"
#include "engine/perf/FrameLog.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace se {

namespace {
constexpr float kPi = 3.14159265358979f;
constexpr int   kTransW = 256, kTransH = 64, kMulti = 32;

struct Medium {
    glm::vec3 rayleigh, mie, scatter, extinct;
};

Medium MediumAt(const AtmosphereSettings& a, float r) {
    const float h  = std::max(r - a.BottomKm, 0.0f);
    const float dm = std::exp(-h / a.MieHeightKm);
    Medium      m;
    m.rayleigh = a.Rayleigh * std::exp(-h / a.RayleighHeightKm);
    m.mie      = a.MieScatter * dm;
    m.scatter  = m.rayleigh + m.mie;
    m.extinct  = m.rayleigh + a.MieExtinct * dm + a.Ozone * std::max(0.0f, 1.0f - std::abs(h - 25.0f) / 15.0f);
    return m;
}

float RayleighPhase(float c) { return 3.0f / (16.0f * kPi) * (1.0f + c * c); }
float MiePhase(float c, float g) {
    const float k = 3.0f / (8.0f * kPi) * (1.0f - g * g) / (2.0f + g * g);
    return k * (1.0f + c * c) / std::pow(std::max(1.0f + g * g - 2.0f * g * c, 1e-4f), 1.5f);
}

float Hit(const glm::vec3& ro, const glm::vec3& rd, float R) {
    const float b = glm::dot(ro, rd), c = glm::dot(ro, ro) - R * R;
    const float d = b * b - c;
    if (d < 0.0f) return -1.0f;
    const float s = std::sqrt(d);
    if (-b - s >= 0.0f) return -b - s;
    if (-b + s >= 0.0f) return -b + s;
    return -1.0f;
}

float ToSub(float u, float size) { return (u * (size - 1.0f) + 0.5f) / size; }
float FromSub(float u, float size) { return (u * size - 0.5f) / (size - 1.0f); }

// A table read between its four nearest texels, as a texture with linear filtering and clamped
// edges reads it.
glm::vec3 Bilinear(const std::vector<glm::vec3>& t, int w, int h, float u, float v) {
    const float x = u * static_cast<float>(w) - 0.5f, y = v * static_cast<float>(h) - 0.5f;
    const int   x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    const auto  at = [&](int i, int j) { return t[static_cast<size_t>(std::clamp(j, 0, h - 1)) * w + std::clamp(i, 0, w - 1)]; };
    return glm::mix(glm::mix(at(x0, y0), at(x0 + 1, y0), fx), glm::mix(at(x0, y0 + 1), at(x0 + 1, y0 + 1), fx), fy);
}

// Rows 0..n-1 shared out over `threads` threads (this one among them).
template <class F>
void Rows(int n, int threads, const F& row) {
    std::atomic<int> next{0};
    const auto       work = [&] {
        for (int y = next++; y < n; y = next++) row(y);
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < std::clamp(threads, 1, n); ++t) {
        pool.emplace_back([&work] {
            SE_FRAME_JOB("sky rows");
            work();
        });
    }
    work();
    for (std::thread& t : pool) t.join();
}

glm::vec2 SkyViewUv(float r, float bottom, float viewMu, float lightViewCos, bool hitsGround) {
    const float vHorizon = std::sqrt(std::max(r * r - bottom * bottom, 0.0f));
    const float beta     = std::acos(std::clamp(vHorizon / r, -1.0f, 1.0f));
    const float zha      = kPi - beta;
    const float a        = std::acos(std::clamp(viewMu, -1.0f, 1.0f));
    glm::vec2   uv;
    if (!hitsGround) uv.y = (1.0f - std::sqrt(std::max(1.0f - a / zha, 0.0f))) * 0.5f;
    else uv.y = std::sqrt(std::max((a - zha) / beta, 0.0f)) * 0.5f + 0.5f;
    uv.x = std::sqrt(std::clamp(-lightViewCos * 0.5f + 0.5f, 0.0f, 1.0f));
    return {ToSub(uv.x, static_cast<float>(AtmosphereModel::Sky::kW)), ToSub(uv.y, static_cast<float>(AtmosphereModel::Sky::kH))};
}
}  // namespace

AtmosphereModel::AtmosphereModel(const AtmosphereSettings& air, int threads) : air_(air) {
    const AtmosphereSettings& a = air_;
    // Transmittance: from each height and way out, 40 even steps to the top of the air.
    transmittance_.assign(static_cast<size_t>(kTransW) * kTransH, glm::vec3(1.0f));
    const float H = std::sqrt(a.TopKm * a.TopKm - a.BottomKm * a.BottomKm);
    Rows(kTransH, threads, [&](int y) {
        for (int x = 0; x < kTransW; ++x) {
            const float xMu = FromSub((static_cast<float>(x) + 0.5f) / kTransW, kTransW), xR = FromSub((static_cast<float>(y) + 0.5f) / kTransH, kTransH);
            const float rho = H * xR, r = std::sqrt(rho * rho + a.BottomKm * a.BottomKm);
            const float dMin = a.TopKm - r, dMax = rho + H, d = dMin + xMu * (dMax - dMin);
            const float mu = d == 0.0f ? 1.0f : std::clamp((H * H - rho * rho - d * d) / (2.0f * r * d), -1.0f, 1.0f);
            const glm::vec3 ro(0.0f, r, 0.0f), rd(std::sqrt(std::max(1.0f - mu * mu, 0.0f)), mu, 0.0f);
            const float     t = std::max(Hit(ro, rd, a.TopKm), 0.0f);
            constexpr int   kN = 40;
            const float     dt = t / kN;
            glm::vec3       depth(0.0f);
            for (int i = 0; i < kN; ++i) depth += MediumAt(a, glm::length(ro + rd * ((static_cast<float>(i) + 0.5f) * dt))).extinct * dt;
            transmittance_[static_cast<size_t>(y) * kTransW + x] = glm::exp(-depth);
        }
    });
    // Multiple scattering (Hillaire): from 64 ways round each point, the light scattered once
    // towards it (L2) and the share the air round it sends back (f); all orders L2 / (1 - f).
    multi_.assign(static_cast<size_t>(kMulti) * kMulti, glm::vec3(0.0f));
    Rows(kMulti, threads, [&](int y) {
        for (int x = 0; x < kMulti; ++x) {
            const float     muS = FromSub((static_cast<float>(x) + 0.5f) / kMulti, kMulti) * 2.0f - 1.0f;
            const float     r = std::clamp(a.BottomKm + FromSub((static_cast<float>(y) + 0.5f) / kMulti, kMulti) * (a.TopKm - a.BottomKm), a.BottomKm + 0.01f, a.TopKm - 0.01f);
            const glm::vec3 ro(0.0f, r, 0.0f), toSun(std::sqrt(std::max(1.0f - muS * muS, 0.0f)), muS, 0.0f);
            constexpr float kIsotropic = 1.0f / (4.0f * kPi);
            constexpr int   kSide = 8, kSteps = 20;
            glm::vec3       L2(0.0f), f(0.0f);
            for (int i = 0; i < kSide; ++i) {
                for (int j = 0; j < kSide; ++j) {
                    const float     cosT = 1.0f - 2.0f * (static_cast<float>(j) + 0.5f) / kSide, sinT = std::sqrt(std::max(1.0f - cosT * cosT, 0.0f));
                    const float     phi = 2.0f * kPi * (static_cast<float>(i) + 0.5f) / kSide;
                    const glm::vec3 rd(std::cos(phi) * sinT, cosT, std::sin(phi) * sinT);
                    const float     tTop = Hit(ro, rd, a.TopKm), tBot = Hit(ro, rd, a.BottomKm);
                    const float     tEnd = tBot >= 0.0f ? tBot : std::max(tTop, 0.0f), dt = tEnd / kSteps;
                    glm::vec3       T(1.0f);
                    for (int k = 0; k < kSteps; ++k) {
                        const glm::vec3 p     = ro + rd * ((static_cast<float>(k) + 0.5f) * dt);
                        const Medium    m     = MediumAt(a, glm::length(p));
                        const glm::vec3 stepT = glm::exp(-m.extinct * dt), ext = glm::max(m.extinct, glm::vec3(1e-7f));
                        const glm::vec3 S     = SunAt(p, toSun) * m.scatter * kIsotropic;
                        L2 += T * (S - S * stepT) / ext;
                        f += T * (m.scatter - m.scatter * stepT) / ext;
                        T *= stepT;
                    }
                    if (tBot >= 0.0f) {
                        const glm::vec3 p   = ro + rd * tBot;
                        const float     muG = glm::dot(glm::normalize(p), toSun);
                        L2 += T * Transmittance(a.BottomKm, muG) * std::max(muG, 0.0f) * a.GroundAlbedo / kPi;
                    }
                }
            }
            L2 /= static_cast<float>(kSide * kSide);
            f /= static_cast<float>(kSide * kSide);
            multi_[static_cast<size_t>(y) * kMulti + x] = L2 / glm::max(glm::vec3(1.0f) - f, glm::vec3(1e-3f));
        }
    });
}

glm::vec3 AtmosphereModel::Transmittance(float r, float mu) const {
    const AtmosphereSettings& a = air_;
    const float H = std::sqrt(a.TopKm * a.TopKm - a.BottomKm * a.BottomKm), rho = std::sqrt(std::max(r * r - a.BottomKm * a.BottomKm, 0.0f));
    const float disc = r * r * (mu * mu - 1.0f) + a.TopKm * a.TopKm;
    const float d = std::max(-r * mu + std::sqrt(std::max(disc, 0.0f)), 0.0f), dMin = a.TopKm - r, dMax = rho + H;
    return Bilinear(transmittance_, kTransW, kTransH, ToSub((d - dMin) / std::max(dMax - dMin, 1e-6f), kTransW), ToSub(rho / H, kTransH));
}

glm::vec3 AtmosphereModel::MultiScatter(float r, float muS) const {
    const AtmosphereSettings& a = air_;
    return Bilinear(multi_, kMulti, kMulti, ToSub(muS * 0.5f + 0.5f, kMulti), ToSub(std::clamp((r - a.BottomKm) / (a.TopKm - a.BottomKm), 0.0f, 1.0f), kMulti));
}

glm::vec3 AtmosphereModel::SunAt(const glm::vec3& p, const glm::vec3& toSun) const {
    const float r = glm::length(p), muS = glm::dot(p / r, toSun);
    const float sinH = air_.BottomKm / r, cosH = -std::sqrt(std::max(1.0f - sinH * sinH, 0.0f));
    const float t    = std::clamp((muS - (cosH - 0.0045f)) / 0.009f, 0.0f, 1.0f);
    return Transmittance(r, muS) * (t * t * (3.0f - 2.0f * t));
}

AtmosphereModel::Integral AtmosphereModel::Integrate(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& toSun, int steps) const {
    const AtmosphereSettings& a = air_;
    Integral                  res;
    const float               tTop = Hit(ro, rd, a.TopKm), tBot = Hit(ro, rd, a.BottomKm);
    if (tTop < 0.0f && glm::length(ro) > a.TopKm) return res;
    const float tEnd = tBot >= 0.0f ? tBot : tTop;
    if (tEnd <= 0.0f) return res;
    const float c = glm::dot(rd, toSun), pR = RayleighPhase(c), pM = MiePhase(c, a.MieG);
    float       tA = 0.0f;
    for (int i = 0; i < steps; ++i) {
        const float f = static_cast<float>(i + 1) / static_cast<float>(steps), tB = tEnd * f * f;
        const float t = tA + 0.3f * (tB - tA), dt = tB - tA;
        tA            = tB;
        const glm::vec3 p = ro + rd * t;
        const float     r = glm::length(p);
        const Medium    m = MediumAt(a, r);
        const glm::vec3 stepT = glm::exp(-m.extinct * dt);
        const glm::vec3 S     = SunAt(p, toSun) * (m.rayleigh * pR + m.mie * pM) + MultiScatter(r, glm::dot(p / r, toSun)) * m.scatter;
        res.L += res.T * (S - S * stepT) / glm::max(m.extinct, glm::vec3(1e-7f));
        res.T *= stepT;
    }
    if (tBot >= 0.0f) {
        const glm::vec3 up  = glm::normalize(ro + rd * tBot);
        const float     muS = glm::dot(up, toSun);
        res.L += res.T * Transmittance(a.BottomKm, muS) * std::max(muS, 0.0f) * a.GroundAlbedo / kPi;
    }
    return res;
}

AtmosphereModel::Sky AtmosphereModel::MakeSky(float altitudeKm, const glm::vec3& toSunIn, const glm::vec3& sunLight, const glm::vec3& toMoonIn,
                                              const glm::vec3& moonLight, int threads) const {
    const AtmosphereSettings& a = air_;
    Sky                       sky;
    sky.r      = a.BottomKm + std::max(altitudeKm, 0.0015f);
    sky.bottom = a.BottomKm;
    sky.toSun  = glm::length(toSunIn) > 1e-6f ? glm::normalize(toSunIn) : glm::vec3(0.0f, 1.0f, 0.0f);
    sky.rgb.assign(static_cast<size_t>(Sky::kW) * Sky::kH, glm::vec3(0.0f));
    const glm::vec3 toMoon = glm::length(toMoonIn) > 1e-6f ? glm::normalize(toMoonIn) : glm::vec3(0.0f, -1.0f, 0.0f);
    const float     r = sky.r, vHorizon = std::sqrt(std::max(r * r - a.BottomKm * a.BottomKm, 0.0f));
    const float     beta = std::acos(std::clamp(vHorizon / r, -1.0f, 1.0f)), zha = kPi - beta;
    // The sun along +x at its height; the moon on its own bearing turned into that frame.
    const float     sunMu = std::clamp(sky.toSun.y, -1.0f, 1.0f);
    const glm::vec3 sunHere(std::sqrt(std::max(1.0f - sunMu * sunMu, 0.0f)), sunMu, 0.0f);
    const bool      moon = glm::dot(moonLight, moonLight) > 0.0f;
    glm::vec3       moonHere(0.0f, -1.0f, 0.0f);
    if (moon) {
        const glm::vec2 s = glm::normalize(glm::vec2(sky.toSun.x, sky.toSun.z) + glm::vec2(1e-6f, 0.0f));
        const glm::vec2 m = glm::normalize(glm::vec2(toMoon.x, toMoon.z) + glm::vec2(1e-6f, 0.0f));
        const float     cb = glm::dot(s, m), sb = s.x * m.y - s.y * m.x;
        const float     mu = std::clamp(toMoon.y, -1.0f, 1.0f), h = std::sqrt(std::max(1.0f - mu * mu, 0.0f));
        moonHere           = {h * cb, mu, h * sb};
    }
    const glm::vec3 ro(0.0f, r, 0.0f);
    Rows(Sky::kH, threads, [&](int y) {
        const float v = FromSub((static_cast<float>(y) + 0.5f) / Sky::kH, Sky::kH);
        float       ang;
        if (v < 0.5f) {
            const float k = 1.0f - 2.0f * v;
            ang           = zha * (1.0f - k * k);
        } else {
            const float k = 2.0f * v - 1.0f;
            ang           = zha + beta * k * k;
        }
        const float sa = std::sin(ang);
        for (int x = 0; x < Sky::kW; ++x) {
            const float     u = FromSub((static_cast<float>(x) + 0.5f) / Sky::kW, Sky::kW);
            const float     c = 1.0f - 2.0f * u * u;
            const glm::vec3 rd(sa * c, std::cos(ang), sa * std::sqrt(std::max(1.0f - c * c, 0.0f)));
            glm::vec3       L = Integrate(ro, rd, sunHere, 30).L * sunLight;
            if (moon) L += Integrate(ro, rd, moonHere, 30).L * moonLight;
            sky.rgb[static_cast<size_t>(y) * Sky::kW + x] = L;
        }
    });
    return sky;
}

glm::vec3 AtmosphereModel::Sky::Radiance(const glm::vec3& dirIn) const {
    const glm::vec3 d  = glm::normalize(dirIn);
    const glm::vec2 dh(d.x, d.z), sh(toSun.x, toSun.z);
    const float     lightViewCos = glm::dot(dh, dh) > 1e-10f && glm::dot(sh, sh) > 1e-10f ? glm::dot(glm::normalize(dh), glm::normalize(sh)) : 1.0f;
    const bool      ground       = Hit(glm::vec3(0.0f, r, 0.0f), d, bottom) >= 0.0f;
    const glm::vec2 uv           = SkyViewUv(r, bottom, d.y, lightViewCos, ground);
    return Bilinear(rgb, kW, kH, uv.x, uv.y);
}

float AtmosphereModel::SkyLight(const Sky& sky) {
    const float   r = sky.r, rb = sky.bottom;
    const float   zha = kPi - std::acos(std::clamp(std::sqrt(std::max(r * r - rb * rb, 0.0f)) / r, -1.0f, 1.0f));
    constexpr int kA = 64, kP = 64;
    double        sum = 0.0;
    for (int i = 0; i < kA; ++i) {
        const float a = (static_cast<float>(i) + 0.5f) / kA * 1.5707963f;
        const float v = (1.0f - std::sqrt(std::max(1.0f - a / zha, 0.0f))) * 0.5f;
        for (int j = 0; j < kP; ++j) {
            const float     c = std::cos((static_cast<float>(j) + 0.5f) / kP * kPi);
            const float     u = std::sqrt(std::clamp(-c * 0.5f + 0.5f, 0.0f, 1.0f));
            const glm::vec3 L = Bilinear(sky.rgb, Sky::kW, Sky::kH, ToSub(u, Sky::kW), ToSub(v, Sky::kH));
            sum += static_cast<double>(0.2126f * L.r + 0.7152f * L.g + 0.0722f * L.b) * std::cos(a) * std::sin(a);
        }
    }
    return static_cast<float>(sum * (1.5707963 / kA) * (3.14159265 / kP) * 2.0);
}

float AtmosphereModel::SkyGain(float altitudeKm, int threads) const {
    if (air_.MatchSkyLight <= 0.0f) return 1.0f;
    const float measured = SkyLight(MakeSky(altitudeKm, air_.MatchToSun, air_.SunLight, glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f), threads));
    return measured > 1e-9f ? air_.MatchSkyLight / measured : 1.0f;
}

}  // namespace se
